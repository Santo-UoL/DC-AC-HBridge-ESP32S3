// DC-AC H-bridge controller
// Waveshare ESP32-S3-Touch-LCD-1.47 on the "DC-AC HBridge ESP32S3" PCB.
// Control from the touchscreen or the serial console (USB CDC, 115200, HELP).
// The bridge always boots OFF; nothing switches until ON / START is given.

#include <Arduino.h>
#include <Preferences.h>
#include "HBridge.h"
#include "PowerSense.h"
#include "StatusLed.h"
#include "StatusDisplay.h"
#include "SdLogger.h"

#define FW_VERSION "0.6.0"

#define DEFAULT_ILIM_A      3.0f    // software trip, |I| (INA240 range is about +-4 A)
#define DEFAULT_VIN_MAX_V   16.0f   // ADC tops out near 17 V
#define ILIM_TRIP_SAMPLES   2       // consecutive samples over ILIM before tripping
#define DEFAULT_TEL_MS      200
#define SETTINGS_SAVE_MS    1500    // settle time before settings go to NVS

HBridge bridge;
PowerSense sense;
StatusLed led;
StatusDisplay display;
SdLogger rec;
static bool displayOk = false;

enum class Fault : uint8_t { None, OverCurrent, OverVoltage, StartFailed };
static Fault fault = Fault::None;
static float ilimA = DEFAULT_ILIM_A;
static float vinMaxV = DEFAULT_VIN_MAX_V;
static uint8_t ilimCount = 0;
static uint32_t telMs = DEFAULT_TEL_MS;
static uint32_t lastTelMs = 0;
static char lineBuf[96];
static size_t lineLen = 0;

static char lastMsg[32] = "";       // last error, shown on the LCD for a while
static uint32_t lastMsgMs = 0;

static bool settingsDirty = false;
static uint32_t senseWindows = 0;   // count of 200 ms PowerSense windows (LCD graph samples)
static bool cmdChanged = false;      // last command changed the output or a setting (logged as an event)
static uint32_t settingsChangedMs = 0;

static const char* faultName(Fault f) {
    switch (f) {
        case Fault::OverCurrent: return "OVERCURRENT";
        case Fault::OverVoltage: return "OVERVOLTAGE";
        case Fault::StartFailed: return "START FAILED";
        default: return "NONE";
    }
}

// ---------------------------------------------------------------- settings

static void loadSettings() {
    Preferences p;
    if (!p.begin("cfg", true)) return;
    bridge.setDeadTimeNs(p.getULong("dt", HB_DEFAULT_DEADTIME_NS));
    bridge.setSquare(p.getFloat("sqf", HB_DEFAULT_SQ_FREQ_HZ), p.getFloat("sqd", HB_DEFAULT_SQ_DUTY));
    bridge.setCarrier(p.getULong("fc", HB_DEFAULT_SPWM_FC_HZ));
    bridge.setMode(HBMode::Spwm);
    bridge.setFrequency(p.getFloat("spf", HB_DEFAULT_SPWM_FOUT_HZ));
    bridge.setModulation(p.getFloat("m", HB_DEFAULT_MOD));
    bridge.setRampPerSec(p.getFloat("ramp", HB_DEFAULT_RAMP_PER_S));
    bridge.setMode(p.getUChar("mode", 0) == 1 ? HBMode::Spwm : HBMode::Square);
    const float il = p.getFloat("ilim", DEFAULT_ILIM_A);
    if (il > 0.1f && il < 4.0f) ilimA = il;
    const float vm = p.getFloat("vmax", DEFAULT_VIN_MAX_V);
    if (vm > 1.0f && vm < 17.0f) vinMaxV = vm;
    p.end();
}

// Flash writes stall the cache for a moment. The square wave is pure MCPWM
// hardware and does not care, so settings are saved while it runs too. The
// SPWM sine is stepped by an interrupt that is not IRAM-safe and would
// freeze, so in SPWM the write waits until the bridge is off.
static void saveSettingsIfDue() {
    if (!settingsDirty || millis() - settingsChangedMs < SETTINGS_SAVE_MS) return;
    if (bridge.isRunning() && bridge.getMode() == HBMode::Spwm) return;
    Preferences p;
    if (p.begin("cfg", false)) {
        p.putUChar("mode", bridge.getMode() == HBMode::Spwm ? 1 : 0);
        p.putFloat("sqf", bridge.getSquareHz());
        p.putFloat("sqd", bridge.getDuty());
        p.putFloat("spf", bridge.getSpwmHz());
        p.putULong("fc", bridge.getCarrier());
        p.putFloat("m", bridge.getModTarget());
        p.putFloat("ramp", bridge.getRampPerSec());
        p.putULong("dt", bridge.getDeadTimeNs());
        p.putFloat("ilim", ilimA);
        p.putFloat("vmax", vinMaxV);
        p.end();
    }
    settingsDirty = false;
}

// ---------------------------------------------------------------- status

static void publishStatus() {
    if (!displayOk) return;
    StatusSnapshot s = {};
    s.running = bridge.isRunning();
    s.spwm = bridge.getMode() == HBMode::Spwm;
    s.sqHz = bridge.getSquareHz();
    s.duty = bridge.getDuty();
    s.tonUs = bridge.getTonUs();
    s.toffUs = bridge.getToffUs();
    s.spwmHz = bridge.getSpwmHz();
    s.carrierHz = bridge.getCarrier();
    s.modActual = bridge.getModActual();
    s.modTarget = bridge.getModTarget();
    s.rampPerS = bridge.getRampPerSec();
    s.deadTimeNs = bridge.getDeadTimeNs();
    s.vin = sense.getVin();
    s.va = sense.getVa();
    s.vb = sense.getVb();
    s.iAvg = sense.getIavg();
    s.iRms = sense.getIrms();
    s.iPk = sense.getIpeak();
    s.ilimA = ilimA;
    s.vmaxV = vinMaxV;
    s.fault = faultName(fault);
    s.seq = senseWindows;
    s.recording = rec.isRecording();
    s.recBusy = rec.isBusy();
    s.recSec = s.recording ? (millis() - rec.startMs()) / 1000 : 0;
    strncpy(s.msg, lastMsg, sizeof(s.msg) - 1);
    s.msgMs = lastMsgMs;
    display.publish(s);
}

// ---------------------------------------------------------------- recording

static void logRow(const char* event) {
    if (!rec.isRecording()) return;
    LogRow r = {};
    r.ms = millis();
    r.running = bridge.isRunning();
    r.spwm = bridge.getMode() == HBMode::Spwm;
    r.freqHz = bridge.getFrequency();
    r.dutyPct = bridge.getDuty() * 100.0f;
    r.tonUs = bridge.getTonUs();
    r.toffUs = bridge.getToffUs();
    r.mod = bridge.getModActual();
    r.deadTimeNs = bridge.getDeadTimeNs();
    r.vin = sense.getVin();
    r.va = sense.getVa();
    r.vb = sense.getVb();
    r.iAvg = sense.getIavg();
    r.iRms = sense.getIrms();
    r.iPk = sense.getIpeak();
    r.fault = faultName(fault);
    if (event) {
        strncpy(r.event, event, sizeof(r.event) - 1);
        for (char* p = r.event; *p; p++) if (*p == ',') *p = ' ';   // keep the CSV columns
    }
    rec.log(r);
}

static void refreshLed() {
    if (fault != Fault::None) led.set(LedPattern::Fault);
    else if (bridge.isRunning()) led.set(LedPattern::Running);
    else led.set(LedPattern::Idle);
}

static void trip(Fault f) {
    bridge.stop();
    fault = f;
    refreshLed();
    Serial.printf("FAULT:%s VIN:%.2f I:%.3f\n", faultName(f), sense.getVin(), sense.getLastCurrent());
    char ev[40];
    snprintf(ev, sizeof(ev), "FAULT %s", faultName(f));
    logRow(ev);
    publishStatus();
}

static void printTelemetry() {
    Serial.printf("RUN:%d MODE:%s F:%.3f D:%.1f TON:%.2f TOFF:%.2f FC:%lu M:%.3f/%.3f DT:%lu "
                  "VIN:%.2f VA:%.2f VB:%.2f I:%.3f IRMS:%.3f IPK:%.3f FLT:%s REC:%d\n",
                  bridge.isRunning(), bridge.getModeName(), bridge.getFrequency(),
                  bridge.getDuty() * 100.0f, bridge.getTonUs(), bridge.getToffUs(),
                  (unsigned long)bridge.getCarrier(), bridge.getModActual(), bridge.getModTarget(),
                  (unsigned long)bridge.getDeadTimeNs(), sense.getVin(), sense.getVa(), sense.getVb(),
                  sense.getIavg(), sense.getIrms(), sense.getIpeak(), faultName(fault),
                  rec.isRecording());
}

static void printHelp() {
    Serial.println(
        "Commands (case-insensitive):\n"
        "  ON | OFF            start / stop the bridge (CLR a fault first)\n"
        "  MODE SQ | SPWM      AC square (+V Ton / -V Toff) or sine PWM\n"
        "  F <Hz>              SQ: 5..100000, keeps duty. SPWM: fundamental 0.1..1000 (<= FC/10)\n"
        "  TON <us>            SQ: +V time, keeps Toff (F follows)\n"
        "  TOFF <us>           SQ: -V time, keeps Ton (F follows)\n"
        "  DUTY <%>            SQ: Ton share of the period, 1..99, keeps F\n"
        "  FC <Hz>             SPWM carrier 2000..50000\n"
        "  M <0..0.95>         SPWM modulation index (ramped)\n"
        "  RAMP <1/s>          SPWM ramp rate of M\n"
        "  DT <ns>             dead time 50..5000 (Ton and Toff must stay > 2 x DT)\n"
        "  ILIM <A>            software overcurrent trip\n"
        "  VMAX <V>            software VIN overvoltage trip\n"
        "  CAL                 measure the 0 A current offset (bridge off, no load current)\n"
        "  CLR                 clear a fault\n"
        "  TEL <ms> | TEL OFF  telemetry period\n"
        "  REC ON [ms] | REC OFF | REC   record to the SD card (/LOG_nnnn.CSV, every 200 ms)\n"
        "  ROT <0..3>          LCD orientation (or swipe on the screen)\n"
        "  TDBG ON | OFF       log every touch press/release\n"
        "  STAT | VER | HELP   settings are saved automatically (SPWM: once the bridge is off)");
}

static void printVersion() {
    Serial.printf("VER:%s BUILD:%s %s PINS HA:%d LA:%d HB:%d LB:%d VIN:%d I:%d VA:%d VB:%d LED:%d\n",
                  FW_VERSION, __DATE__, __TIME__, HB_PIN_HA, HB_PIN_LA, HB_PIN_HB, HB_PIN_LB,
                  PS_PIN_VIN, PS_PIN_I, PS_PIN_VA, PS_PIN_VB, LED_STAT_PIN);
    Serial.printf("MCPWM RES:%lu Hz PERIOD:%lu ticks DT:%lu ticks I0:%.1f mV\n",
                  (unsigned long)bridge.getResolutionHz(), (unsigned long)bridge.getPeriodTicks(),
                  (unsigned long)bridge.getDeadTimeTicks(), sense.getZeroMv());
    Serial.printf("LCD:%s ROT:%u TOUCH:%s\n", displayOk ? "OK" : "FAIL",
                  display.getRotation(), display.hasTouch() ? "OK" : "NONE");
}

static void setMsg(const char* m) {
    strncpy(lastMsg, m, sizeof(lastMsg) - 1);
    lastMsg[sizeof(lastMsg) - 1] = '\0';
    lastMsgMs = millis();
}

// OK/ERR reply on serial; an error also shows on the LCD. A change to a
// setting marks the settings for saving.
static void reply(bool ok, const char* what, bool isSetting = false) {
    Serial.printf("%s %s\n", ok ? "OK" : "ERR", what);
    if (!ok) {
        char m[32];
        snprintf(m, sizeof(m), "%s: out of range", what);
        setMsg(m);
    } else if (isSetting) {
        settingsDirty = true;
        settingsChangedMs = millis();
        cmdChanged = true;
    }
}

static void handleCommand(char* line) {
    for (char* p = line; *p; p++) *p = toupper((unsigned char)*p);
    char orig[40];
    strncpy(orig, line, sizeof(orig) - 1);
    orig[sizeof(orig) - 1] = '\0';
    cmdChanged = false;
    char* cmd = strtok(line, " \t");
    char* arg = strtok(nullptr, " \t");
    if (!cmd) return;
    const bool sq = bridge.getMode() == HBMode::Square;

    if (!strcmp(cmd, "ON") || !strcmp(cmd, "START")) {
        if (fault != Fault::None) {
            Serial.println("ERR fault active, send CLR");
            setMsg("Clear the fault first");
        } else if (sense.getVin() > vinMaxV) {
            Serial.println("ERR VIN above VMAX");
            setMsg("VIN above VMAX");
        } else {
            ilimCount = 0;
            if (bridge.start()) {
                Serial.println("OK ON");
                cmdChanged = true;
            } else {
                fault = Fault::StartFailed;
                Serial.printf("ERR start: %s\n", bridge.lastError());
                setMsg(bridge.lastError());
            }
        }
    } else if (!strcmp(cmd, "OFF") || !strcmp(cmd, "STOP")) {
        const bool wasOn = bridge.isRunning();
        bridge.stop();
        reply(true, "OFF");
        cmdChanged = wasOn;
    } else if (!strcmp(cmd, "MODE") && arg) {
        if (!strcmp(arg, "SQ")) reply(bridge.setMode(HBMode::Square), "MODE", true);
        else if (!strcmp(arg, "SPWM")) reply(bridge.setMode(HBMode::Spwm), "MODE", true);
        else reply(false, "MODE");
    } else if (!strcmp(cmd, "F") && arg) {
        reply(bridge.setFrequency(atof(arg)), "F", true);
    } else if (!strcmp(cmd, "TON") && arg) {
        reply(sq && bridge.setSquareTiming(atof(arg), bridge.getToffUs()), "TON", true);
    } else if (!strcmp(cmd, "TOFF") && arg) {
        reply(sq && bridge.setSquareTiming(bridge.getTonUs(), atof(arg)), "TOFF", true);
    } else if (!strcmp(cmd, "DUTY") && arg) {
        reply(sq && bridge.setDuty(atof(arg) / 100.0f), "DUTY", true);
    } else if (!strcmp(cmd, "FC") && arg) {
        reply(bridge.setCarrier((uint32_t)atol(arg)), "FC", true);
    } else if (!strcmp(cmd, "M") && arg) {
        reply(bridge.setModulation(atof(arg)), "M", true);
    } else if (!strcmp(cmd, "RAMP") && arg) {
        reply(bridge.setRampPerSec(atof(arg)), "RAMP", true);
    } else if (!strcmp(cmd, "DT") && arg) {
        reply(bridge.setDeadTimeNs((uint32_t)atol(arg)), "DT", true);
    } else if (!strcmp(cmd, "ILIM") && arg) {
        const float v = atof(arg);
        const bool ok = v > 0.1f && v < 4.0f;
        if (ok) ilimA = v;
        reply(ok, "ILIM", true);
    } else if (!strcmp(cmd, "VMAX") && arg) {
        const float v = atof(arg);
        const bool ok = v > 1.0f && v < 17.0f;
        if (ok) vinMaxV = v;
        reply(ok, "VMAX", true);
    } else if (!strcmp(cmd, "CAL")) {
        if (bridge.isRunning()) { reply(false, "CAL needs bridge OFF"); }
        else Serial.printf("OK CAL I0:%.1f mV\n", sense.calibrateZero());
    } else if (!strcmp(cmd, "CLR")) {
        const bool hadFault = fault != Fault::None;
        fault = Fault::None;
        lastMsg[0] = '\0';
        reply(true, "CLR");
        cmdChanged = hadFault;
    } else if (!strcmp(cmd, "REC")) {
        if (arg && !strcmp(arg, "ON")) {
            char* ms = strtok(nullptr, " \t");
            rec.start(ms ? (uint32_t)atol(ms) : REC_DEFAULT_MS);
            Serial.println("OK REC starting");
        } else if (arg && !strcmp(arg, "OFF")) {
            logRow("REC OFF");
            rec.stop();
        } else {
            Serial.printf("REC:%d FILE:%s ROWS:%lu DROPPED:%lu PERIOD:%lu ms\n", rec.isRecording(),
                          rec.isRecording() ? rec.fileName() : "-", (unsigned long)rec.rows(),
                          (unsigned long)rec.dropped(), (unsigned long)rec.periodMs());
        }
    } else if (!strcmp(cmd, "TEL")) {
        if (arg && !strcmp(arg, "OFF")) telMs = 0;
        else if (arg) telMs = (uint32_t)atol(arg);
        reply(true, "TEL");
    } else if (!strcmp(cmd, "TDBG") && arg) {
        display.setTouchDebug(!strcmp(arg, "ON") || !strcmp(arg, "1"));
        reply(true, "TDBG");
    } else if (!strcmp(cmd, "ROT") && arg) {
        const int r = atoi(arg);
        const bool ok = displayOk && r >= 0 && r <= 3 && isdigit((unsigned char)arg[0]);
        if (ok) display.setRotation((uint8_t)r);
        reply(ok, "ROT");
    } else if (!strcmp(cmd, "STAT")) {
        printTelemetry();
    } else if (!strcmp(cmd, "VER")) {
        printVersion();
    } else if (!strcmp(cmd, "HELP") || !strcmp(cmd, "?")) {
        printHelp();
    } else {
        Serial.println("ERR unknown command, try HELP");
    }
    if (cmdChanged) logRow(orig);
    refreshLed();
    publishStatus();
}

static void pollSerial() {
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c == '\r' || c == '\n') {
            if (lineLen) {
                lineBuf[lineLen] = '\0';
                handleCommand(lineBuf);
                lineLen = 0;
            }
        } else if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = c;
        }
    }
}

// The touchscreen sends the same text commands, so both paths share the
// validation and the bridge is only ever touched from loop() (core 1).
static void pollTouchCommands() {
    if (!displayOk) return;
    char cmd[UI_CMD_LEN];
    while (display.popCommand(cmd, sizeof(cmd))) {
        Serial.printf("> %s (touch)\n", cmd);
        handleCommand(cmd);
    }
    const SwipeEvent sw = display.takeSwipe();
    if (sw != SwipeEvent::None) {
        static const char* const kSwipe[] = {"NONE", "LEFT", "RIGHT", "UP", "DOWN"};
        Serial.printf("SWIPE:%s ROT:%u\n", kSwipe[(uint8_t)sw], display.getRotation());
    }
}

static void pollRecorder() {
    char m[64];
    bool err = false;
    if (!rec.takeMessage(m, sizeof(m), err)) return;
    Serial.println(m);
    if (err) setMsg(m + 4);   // without "ERR "
    else if (rec.isRecording()) {
        char ev[40];
        snprintf(ev, sizeof(ev), "REC ON FW %s", FW_VERSION);
        logRow(ev);
    }
    publishStatus();
}

static void checkProtection() {
    if (!bridge.isRunning()) return;
    if (sense.hasNewCurrent()) {
        if (fabsf(sense.getLastCurrent()) > ilimA) {
            if (++ilimCount >= ILIM_TRIP_SAMPLES) trip(Fault::OverCurrent);
        } else {
            ilimCount = 0;
        }
    }
}

void setup() {
    bridge.begin();   // gates low first, before anything else
    led.begin();
    sense.begin();
    loadSettings();

    Serial.begin(115200);
    const uint32_t t0 = millis();
    while (!Serial && millis() - t0 < 1500) delay(10);

    sense.calibrateZero();
    displayOk = display.begin();
    if (!rec.begin()) Serial.println("WARN: recorder task failed");
    Serial.println("\nDC-AC H-bridge controller, bridge OFF. Type HELP.");
    printVersion();
    if (!displayOk) Serial.println("WARN: LCD init failed, running without it");
    refreshLed();
    publishStatus();
}

void loop() {
    pollSerial();
    pollTouchCommands();
    const bool window = sense.update();
    if (window) {
        senseWindows++;
        if (rec.due(millis())) logRow(nullptr);
        publishStatus();
    }
    pollRecorder();
    checkProtection();
    if (window && bridge.isRunning() && sense.getVin() > vinMaxV) trip(Fault::OverVoltage);
    bridge.update();
    led.update();
    saveSettingsIfDue();

    if (telMs && millis() - lastTelMs >= telMs) {
        lastTelMs = millis();
        printTelemetry();
    }
}
