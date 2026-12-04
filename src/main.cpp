// DC-AC H-bridge controller
// Waveshare ESP32-S3-Touch-LCD-1.47 on the "DC-AC HBridge ESP32S3" PCB.
// Serial console (USB CDC, 115200): type HELP for the commands.
// The bridge always boots OFF; nothing switches until ON is sent.

#include <Arduino.h>
#include "HBridge.h"
#include "PowerSense.h"
#include "StatusLed.h"
#include "StatusDisplay.h"

#define FW_VERSION "0.3.0"

#define DEFAULT_ILIM_A      3.0f    // software trip, |I| (INA240 range is about +-4 A)
#define DEFAULT_VIN_MAX_V   16.0f   // ADC tops out near 17 V
#define ILIM_TRIP_SAMPLES   2       // consecutive samples over ILIM before tripping
#define DEFAULT_TEL_MS      200

HBridge bridge;
PowerSense sense;
StatusLed led;
StatusDisplay display;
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

static const char* faultName(Fault f) {
    switch (f) {
        case Fault::OverCurrent: return "OVERCURRENT";
        case Fault::OverVoltage: return "OVERVOLTAGE";
        case Fault::StartFailed: return "START_FAILED";
        default: return "NONE";
    }
}

static void publishStatus() {
    if (!displayOk) return;
    StatusSnapshot s;
    s.running = bridge.isRunning();
    s.spwm = bridge.getMode() == HBMode::Spwm;
    s.freqHz = bridge.getFrequency();
    s.carrierHz = bridge.getCarrier();
    s.modActual = bridge.getModActual();
    s.modTarget = bridge.getModTarget();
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
    display.publish(s);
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
    publishStatus();
}

static void printTelemetry() {
    Serial.printf("RUN:%d MODE:%s F:%.2f FC:%lu M:%.3f/%.3f DT:%lu VIN:%.2f VA:%.2f VB:%.2f "
                  "I:%.3f IRMS:%.3f IPK:%.3f FLT:%s\n",
                  bridge.isRunning(), bridge.getModeName(), bridge.getFrequency(),
                  (unsigned long)bridge.getCarrier(), bridge.getModActual(), bridge.getModTarget(),
                  (unsigned long)bridge.getDeadTimeNs(), sense.getVin(), sense.getVa(), sense.getVb(),
                  sense.getIavg(), sense.getIrms(), sense.getIpeak(), faultName(fault));
}

static void printHelp() {
    Serial.println(
        "Commands (case-insensitive):\n"
        "  ON | OFF            start / stop the bridge (ON clears nothing: CLR a fault first)\n"
        "  MODE SQ | SPWM      square wave or sine PWM\n"
        "  F <Hz>              SQ: output freq 5..100000. SPWM: fundamental 0.1..1000 (<= FC/10)\n"
        "  FC <Hz>             SPWM carrier 2000..50000\n"
        "  M <0..0.95>         SPWM modulation index (ramped)\n"
        "  RAMP <1/s>          SPWM ramp rate of M\n"
        "  DT <ns>             dead time 50..5000\n"
        "  ILIM <A>            software overcurrent trip\n"
        "  VMAX <V>            software VIN overvoltage trip\n"
        "  CAL                 measure the 0 A current offset (bridge off, no load current)\n"
        "  CLR                 clear a fault\n"
        "  TEL <ms> | TEL OFF  telemetry period\n"
        "  ROT <0..3>          LCD orientation (or swipe left/right on the screen)\n"
        "  STAT | VER | HELP");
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

static void reply(bool ok, const char* what) {
    Serial.printf("%s %s\n", ok ? "OK" : "ERR", what);
}

static void handleCommand(char* line) {
    for (char* p = line; *p; p++) *p = toupper((unsigned char)*p);
    char* cmd = strtok(line, " \t");
    char* arg = strtok(nullptr, " \t");
    if (!cmd) return;

    if (!strcmp(cmd, "ON") || !strcmp(cmd, "START")) {
        if (fault != Fault::None) { reply(false, "fault active, send CLR"); return; }
        if (sense.getVin() > vinMaxV) { reply(false, "VIN above VMAX"); return; }
        ilimCount = 0;
        if (bridge.start()) {
            reply(true, "ON");
        } else {
            fault = Fault::StartFailed;
            Serial.printf("ERR start: %s\n", bridge.lastError());
        }
    } else if (!strcmp(cmd, "OFF") || !strcmp(cmd, "STOP")) {
        bridge.stop();
        reply(true, "OFF");
    } else if (!strcmp(cmd, "MODE") && arg) {
        if (!strcmp(arg, "SQ")) reply(bridge.setMode(HBMode::Square), "MODE SQ");
        else if (!strcmp(arg, "SPWM")) reply(bridge.setMode(HBMode::Spwm), "MODE SPWM");
        else reply(false, "MODE SQ|SPWM");
    } else if (!strcmp(cmd, "F") && arg) {
        reply(bridge.setFrequency(atof(arg)), "F");
    } else if (!strcmp(cmd, "FC") && arg) {
        reply(bridge.setCarrier((uint32_t)atol(arg)), "FC");
    } else if (!strcmp(cmd, "M") && arg) {
        reply(bridge.setModulation(atof(arg)), "M");
    } else if (!strcmp(cmd, "RAMP") && arg) {
        reply(bridge.setRampPerSec(atof(arg)), "RAMP");
    } else if (!strcmp(cmd, "DT") && arg) {
        reply(bridge.setDeadTimeNs((uint32_t)atol(arg)), "DT");
    } else if (!strcmp(cmd, "ILIM") && arg) {
        const float v = atof(arg);
        const bool ok = v > 0.1f && v < 4.0f;
        if (ok) ilimA = v;
        reply(ok, "ILIM");
    } else if (!strcmp(cmd, "VMAX") && arg) {
        const float v = atof(arg);
        const bool ok = v > 1.0f && v < 17.0f;
        if (ok) vinMaxV = v;
        reply(ok, "VMAX");
    } else if (!strcmp(cmd, "CAL")) {
        if (bridge.isRunning()) { reply(false, "turn the bridge OFF first"); return; }
        Serial.printf("OK CAL I0:%.1f mV\n", sense.calibrateZero());
    } else if (!strcmp(cmd, "CLR")) {
        fault = Fault::None;
        reply(true, "CLR");
    } else if (!strcmp(cmd, "TEL")) {
        if (arg && !strcmp(arg, "OFF")) telMs = 0;
        else if (arg) telMs = (uint32_t)atol(arg);
        reply(true, "TEL");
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
        reply(false, "unknown command, try HELP");
    }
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

    Serial.begin(115200);
    const uint32_t t0 = millis();
    while (!Serial && millis() - t0 < 1500) delay(10);

    sense.calibrateZero();
    displayOk = display.begin();
    Serial.println("\nDC-AC H-bridge controller, bridge OFF. Type HELP.");
    printVersion();
    if (!displayOk) Serial.println("WARN: LCD init failed, running without it");
    refreshLed();
    publishStatus();
}

void loop() {
    pollSerial();
    const bool window = sense.update();
    if (window) publishStatus();
    checkProtection();
    if (window && bridge.isRunning() && sense.getVin() > vinMaxV) trip(Fault::OverVoltage);
    bridge.update();
    led.update();

    if (displayOk) {
        const SwipeEvent sw = display.takeSwipe();
        if (sw != SwipeEvent::None) {
            Serial.printf("SWIPE:%s ROT:%u\n", sw == SwipeEvent::Right ? "RIGHT" : "LEFT", display.getRotation());
        }
    }

    if (telMs && millis() - lastTelMs >= telMs) {
        lastTelMs = millis();
        printTelemetry();
    }
}
