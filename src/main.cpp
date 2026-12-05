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
#include "BleLink.h"
#include "mbedtls/base64.h"
#include "esp_task_wdt.h"
#include "esp_system.h"

#define FW_VERSION "0.8.2"

#define DEFAULT_ILIM_A      3.0f    // software trip, |I|
#define ILIM_MAX_A          3.5f    // ILIM must be below this: the INA240 output saturates near +3.6 A,
                                    // so a higher limit could never trip for positive current
#define DEFAULT_VIN_MAX_V   16.0f   // ADC tops out near 17 V
#define ILIM_TRIP_SAMPLES   2       // consecutive samples over ILIM before tripping
#define VMAX_TRIP_SAMPLES   2       // consecutive 2 ms VIN samples over VMAX before tripping
#define TEL_MIN_MS          20      // shortest telemetry period (TEL 0 / OFF = none)
#define LOOP_WDT_MS         1000    // loop() stalled this long: reset (the bridge boots OFF)
#define SD_DL_TIMEOUT_MS    10000   // a download that makes no progress this long is aborted
#define DEFAULT_TEL_MS      100     // one line per PowerSense window
#define SETTINGS_SAVE_MS    1500    // settle time before settings go to NVS
#define SERIAL_TX_BUF       4096    // USB console output buffer, bytes

HBridge bridge;
PowerSense sense;
StatusLed led;
StatusDisplay display;
SdLogger rec;
BleLink ble;
static bool bleOk = false;

// Everything main.cpp prints goes to the USB serial console and, line by
// line, to the BLE GUI, so both see the same replies and telemetry.
class DualOut : public Print {
public:
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t* b, size_t n) override {
        Serial.write(b, n);
        for (size_t i = 0; i < n; i++) {
            _buf[_len++] = (char)b[i];
            if (b[i] == '\n' || _len == sizeof(_buf)) {
                if (bleOk) ble.send(_buf, _len);
                _len = 0;
            }
        }
        return n;
    }
private:
    char _buf[256];
    size_t _len = 0;
};
static DualOut out;
static bool displayOk = false;

enum class Fault : uint8_t { None, OverCurrent, OverVoltage, StartFailed, LinkLost };
static Fault fault = Fault::None;
static float ilimA = DEFAULT_ILIM_A;
static float vinMaxV = DEFAULT_VIN_MAX_V;
static uint8_t ilimCount = 0;
static uint8_t vmaxCount = 0;
static bool startedFromBle = false;   // the output was last turned on over BLE
static uint32_t telMs = DEFAULT_TEL_MS;
static uint32_t lastTelMs = 0;
static char lineBuf[96];
static size_t lineLen = 0;
static bool lineTooLong = false;

static char lastMsg[32] = "";       // last error, shown on the LCD for a while
static uint32_t lastMsgMs = 0;

static bool settingsDirty = false;
static uint32_t senseWindows = 0;   // count of 100 ms PowerSense windows (LCD graph samples)
static bool cmdChanged = false;      // last command changed the output or a setting (logged as an event)
static uint32_t settingsChangedMs = 0;

static const char* faultName(Fault f) {
    switch (f) {
        case Fault::OverCurrent: return "OVERCURRENT";
        case Fault::OverVoltage: return "OVERVOLTAGE";
        case Fault::StartFailed: return "START FAILED";
        case Fault::LinkLost:    return "BLE LINK LOST";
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
    if (il > 0.1f && il < ILIM_MAX_A) ilimA = il;
    const float vm = p.getFloat("vmax", DEFAULT_VIN_MAX_V);
    if (vm > 1.0f && vm < 17.0f) vinMaxV = vm;
    p.end();
}

// Flash writes stall the cache for a moment. The square wave is pure MCPWM
// hardware and does not care, so settings are saved while it runs too. The
// SPWM sine is stepped by an interrupt that is not IRAM-safe and would
// freeze, so in SPWM the write waits until the bridge is off.
static void saveSettingsIfDue() {
    if (bridge.isRunning() && bridge.getMode() == HBMode::Spwm) return;
    if (displayOk && display.takeRotationSave()) display.saveRotation();
    if (!settingsDirty || millis() - settingsChangedMs < SETTINGS_SAVE_MS) return;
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
    s.bleConnected = bleOk && ble.isConnected();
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
    out.printf("FAULT:%s VIN:%.2f I:%.3f\n", faultName(f), sense.getVin(), sense.getLastCurrent());
    char ev[40];
    snprintf(ev, sizeof(ev), "FAULT %s", faultName(f));
    logRow(ev);
    publishStatus();
}

static void printTelemetry() {
    out.printf("RUN:%d MODE:%s F:%.3f D:%.1f TON:%.2f TOFF:%.2f FC:%lu M:%.3f/%.3f DT:%lu "
                  "VIN:%.2f VA:%.2f VB:%.2f I:%.3f IRMS:%.3f IPK:%.3f FLT:%s REC:%d\n",
                  bridge.isRunning(), bridge.getModeName(), bridge.getFrequency(),
                  bridge.getDuty() * 100.0f, bridge.getTonUs(), bridge.getToffUs(),
                  (unsigned long)bridge.getCarrier(), bridge.getModActual(), bridge.getModTarget(),
                  (unsigned long)bridge.getDeadTimeNs(), sense.getVin(), sense.getVa(), sense.getVb(),
                  sense.getIavg(), sense.getIrms(), sense.getIpeak(), faultName(fault),
                  rec.isRecording());
}

static void printHelp() {
    out.println(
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
        "  ILIM <A>            software overcurrent trip, 0.1..3.5\n"
        "  VMAX <V>            software VIN overvoltage trip\n"
        "  CAL                 measure the 0 A current offset (bridge off, no load current)\n"
        "  CLR                 clear a fault\n"
        "  TEL <ms> | TEL OFF  telemetry period, >= 20 ms\n"
        "  REC ON [ms] | REC OFF | REC   record to the SD card (/LOG_nnnn.CSV, every 100 ms)\n"
        "  ROT <0..3>          LCD orientation (or swipe on the screen)\n"
        "  SD LS               list the files on the SD card\n"
        "  SD GET <file> [ofs] download a file (base64 SDD: lines) | SD STOP\n"
        "  SD DEL <file>       delete a file (not the one being recorded)\n"
        "  ISCOPE [us]         scope: raw I, VA, VB, VIN samples (250 points, default\n"
        "                      2 output periods, us 0..1000, 0 = fastest), USB/BLE only\n"
        "  TDBG ON | OFF       log every touch press/release\n"
        "  BLE                 BLE link status. Every command also works over BLE\n"
        "                      (Nordic UART Service, name DCAC-HBridge). Output turned\n"
        "                      on over BLE stops if that link drops (fault BLE LINK LOST)\n"
        "  STAT | VER | HELP   settings are saved automatically (SPWM: once the bridge is off)");
}

static const char* resetReasonName() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:  return "POWERON";
        case ESP_RST_SW:       return "SOFTWARE";
        case ESP_RST_PANIC:    return "PANIC";
        case ESP_RST_INT_WDT:  return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT:      return "WDT";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_USB:      return "USB";
        case ESP_RST_EXT:      return "EXTERNAL";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        default:               return "OTHER";
    }
}

static void printVersion() {
    out.printf("VER:%s BUILD:%s %s PINS HA:%d LA:%d HB:%d LB:%d VIN:%d I:%d VA:%d VB:%d LED:%d\n",
                  FW_VERSION, __DATE__, __TIME__, HB_PIN_HA, HB_PIN_LA, HB_PIN_HB, HB_PIN_LB,
                  PS_PIN_VIN, PS_PIN_I, PS_PIN_VA, PS_PIN_VB, LED_STAT_PIN);
    out.printf("MCPWM RES:%lu Hz PERIOD:%lu ticks DT:%lu ticks I0:%.1f mV\n",
                  (unsigned long)bridge.getResolutionHz(), (unsigned long)bridge.getPeriodTicks(),
                  (unsigned long)bridge.getDeadTimeTicks(), sense.getZeroMv());
    out.printf("LCD:%s ROT:%u TOUCH:%s\n", displayOk ? "OK" : "FAIL",
                  display.getRotation(), display.hasTouch() ? "OK" : "NONE");
    out.printf("BLE:%s NAME:%s ADDR:%s\n", bleOk ? "OK" : "FAIL", BLE_DEVICE_NAME, ble.address());
    out.printf("RESET:%s UPTIME:%lu s\n", resetReasonName(), (unsigned long)(millis() / 1000));
}

// ---------------------------------------------------------------- SD files
//
// SD LS lists the card; SD DEL deletes; SD GET streams a file to the link that
// asked for it (BLE or USB, not both) as
//   SDGET:BEGIN <file> SIZE:<bytes> OFFSET:<start>
//   SDD:<offset> <base64 of up to 168 bytes>      (one line fits one BLE notify)
//   SDGET:END <file> SIZE:<bytes>   |   SDGET:ERR <file> <why>   |   SDGET:ABORT <file>
// The card is read in the recorder task, a chunk at a time; lines go out only
// while the link has room, so telemetry keeps flowing and nothing is dropped.
// A file that is being recorded is sent up to the size it had at the start.

enum class CmdSrc : uint8_t { Serial, Ble, Touch };
static CmdSrc cmdSrc = CmdSrc::Serial;   // where the command being handled came from

#define SD_DL_BYTES_PER_LINE 168   // 224 base64 chars: "SDD:<ofs> ..." stays under MTU-3 (244)
#define SD_DL_LINES_PER_LOOP 4

static struct {
    bool active, begun, haveChunk;
    CmdSrc to;
    char name[SD_NAME_LEN];
    uint32_t size;   // bytes to send in total (file size when it started)
    uint32_t next;   // file offset of the next chunk to request
    uint32_t pos;    // bytes of the current chunk already sent
    uint32_t lastMs; // last progress (a line sent or a chunk read)
    uint32_t conn;   // BLE connection it belongs to
} dl;

static void sdSend(CmdSrc to, const char* s, size_t n) {
    if (to == CmdSrc::Ble) {
        if (bleOk) ble.send(s, n);
    } else {
        Serial.write((const uint8_t*)s, n);
    }
}

// Room for one more data line without crowding out telemetry and replies.
static bool sdRoom(CmdSrc to) {
    if (to == CmdSrc::Ble) return bleOk && ble.queued() + 640 < BLE_TX_RING;
    return Serial.availableForWrite() > 320;
}

static void sdEnd(const char* kind, const char* why) {
    char l[96];
    int n;
    if (why) n = snprintf(l, sizeof(l), "SDGET:%s %s %s\n", kind, dl.name, why);
    else     n = snprintf(l, sizeof(l), "SDGET:%s %s SIZE:%lu\n", kind, dl.name, (unsigned long)dl.size);
    sdSend(dl.to, l, (size_t)n);
    if (dl.haveChunk) rec.jobAck();
    dl.active = dl.haveChunk = false;
}

static void sdCommand(char* arg) {
    char* name = strtok(nullptr, " \t");
    if (!arg || !strcmp(arg, "LS") || !strcmp(arg, "LIST")) {
        if (!rec.requestList()) out.println("ERR SD busy");
    } else if (!strcmp(arg, "GET")) {
        char* ofs = strtok(nullptr, " \t");
        if (cmdSrc == CmdSrc::Touch) out.println("ERR SD GET needs a PC link");
        else if (dl.active) out.println("ERR SD download running (SD STOP)");
        else if (!name || !SdLogger::validName(name)) out.println("ERR SD GET <file> [offset]");
        else if (!rec.requestRead(name, ofs ? (uint32_t)strtoul(ofs, nullptr, 10) : 0)) out.println("ERR SD busy");
        else {
            dl = {};
            dl.active = true;
            dl.to = cmdSrc;
            strncpy(dl.name, name, sizeof(dl.name) - 1);
            dl.next = ofs ? (uint32_t)strtoul(ofs, nullptr, 10) : 0;
            dl.lastMs = millis();
            dl.conn = ble.connCount();
        }
    } else if (!strcmp(arg, "STOP")) {
        if (dl.active) sdEnd("ABORT", "stopped");
        out.println("OK SD STOP");
    } else if (!strcmp(arg, "DEL")) {
        if (!name || !SdLogger::validName(name)) out.println("ERR SD DEL <file>");
        else if (!rec.requestDelete(name)) out.println("ERR SD busy");
    } else {
        out.println("ERR SD LS | GET <file> [offset] | STOP | DEL <file>");
    }
}

static void pollSdFiles() {
    // The reader went away: a GUI that disconnected (even one that came back
    // at once: the lines queued for the old link were thrown away), or a
    // USB port nobody reads any more. Without this the download would hold
    // the card's job slot and every SD command would answer "busy".
    if (dl.active) {
        const bool bleGone = dl.to == CmdSrc::Ble && (!ble.isSubscribed() || ble.connCount() != dl.conn);
        if (bleGone || millis() - dl.lastMs > SD_DL_TIMEOUT_MS) {
            if (bleGone) {
                if (dl.haveChunk) rec.jobAck();
                dl.active = dl.haveChunk = false;
                out.printf("SDGET:ABORT %s link lost\n", dl.name);
            } else {
                sdEnd("ABORT", "timeout");
            }
            return;
        }
    }
    // Send the chunk that is in hand, a few lines per pass.
    if (dl.active && dl.haveChunk) {
        const uint32_t base = rec.chunkOffset();
        uint32_t len = rec.chunkLen();
        if (base + len > dl.size) len = dl.size > base ? dl.size - base : 0;
        for (int k = 0; k < SD_DL_LINES_PER_LOOP && dl.pos < len && sdRoom(dl.to); k++) {
            const size_t n = len - dl.pos < SD_DL_BYTES_PER_LINE ? len - dl.pos : SD_DL_BYTES_PER_LINE;
            char l[256];
            int h = snprintf(l, sizeof(l), "SDD:%lu ", (unsigned long)(base + dl.pos));
            size_t olen = 0;
            mbedtls_base64_encode((unsigned char*)l + h, sizeof(l) - h - 2, &olen, rec.chunk() + dl.pos, n);
            l[h + olen] = '\n';
            sdSend(dl.to, l, h + olen + 1);
            dl.pos += n;
            dl.lastMs = millis();
        }
        if (dl.pos < len) return;
        dl.next = base + len;
        dl.haveChunk = false;
        rec.jobAck();
        if (dl.next >= dl.size) sdEnd("END", nullptr);
        else if (!rec.requestRead(dl.name, dl.next)) sdEnd("ERR", "busy");
        return;
    }

    if (!rec.jobDone()) return;
    char l[96];
    switch (rec.jobKind()) {
        case SdJob::Read:
            if (!dl.active) break;   // stopped while the chunk was read
            if (!rec.jobOk()) {
                rec.jobAck();
                sdEnd("ERR", rec.jobError());
                return;
            }
            if (!dl.begun) {
                dl.begun = true;
                dl.size = rec.fileSize();
                const int n = snprintf(l, sizeof(l), "SDGET:BEGIN %s SIZE:%lu OFFSET:%lu\n", dl.name,
                                       (unsigned long)dl.size, (unsigned long)dl.next);
                sdSend(dl.to, l, (size_t)n);
            }
            if (rec.chunkLen() == 0 || dl.next >= dl.size) {
                rec.jobAck();
                sdEnd("END", nullptr);
                return;
            }
            dl.haveChunk = true;   // acknowledged once it is sent
            dl.pos = 0;
            dl.lastMs = millis();
            return;
        case SdJob::List:
            if (!rec.jobOk()) {
                out.printf("ERR SD %s\n", rec.jobError());
                break;
            }
            out.printf("SDLS:BEGIN N:%u TOTAL:%u CARD:%luMB FREE:%luMB REC:%s\n", rec.listCount(),
                       rec.listTotal(), (unsigned long)rec.cardMB(), (unsigned long)rec.freeMB(),
                       rec.isRecording() ? rec.fileName() + 1 : "-");
            for (uint8_t i = 0; i < rec.listCount(); i++)
                out.printf("SDFILE:%s SIZE:%lu\n", rec.listEntry(i).name, (unsigned long)rec.listEntry(i).size);
            out.println("SDLS:END");
            break;
        case SdJob::Delete:
            if (rec.jobOk()) out.printf("OK SD DEL %s FREE:%luMB\n", rec.jobName(), (unsigned long)rec.freeMB());
            else out.printf("ERR SD DEL %s\n", rec.jobError());
            break;
        default:
            break;
    }
    rec.jobAck();
}

// ---------------------------------------------------------------- ISCOPE
//
// ISCOPE captures I, VA, VB and VIN back to back (blocking, at most 250 ms;
// the capture itself trips on overcurrent / overvoltage), then streams it to
// the link that asked, paced like SD GET:
//   SCOPE:BEGIN N:<n> DT:<us> SPAN:<us> MODE:<m> F:<hz> RUN:<0|1> I0:<mV>
//   SCOPE:STAT I:<min>/<avg>/<max> VA:... VB:... VIN:...   (A and V)
//   SCOPE:COLS t_us,i_a,va_v,vb_v,vin_v
//   SC:<t_us>,<i_a>,<va_v>,<vb_v>,<vin_v>                  (n lines)
//   SCOPE:END N:<n>   |   SCOPE:ABORT link lost|timeout

#define SCOPE_LINES_PER_LOOP 8

static PsScopeSample scopeBuf[PS_SCOPE_MAX_N];
static struct {
    bool active;
    CmdSrc to;
    uint16_t n, next;
    uint32_t conn, lastMs;
} sc;

static void scopeLine(const char* fmt, ...) {
    char l[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(l, sizeof(l), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(l) - 1) n = sizeof(l) - 1;
    sdSend(sc.to, l, (size_t)n);
}

static void scopeCommand(char* arg) {
    if (cmdSrc == CmdSrc::Touch) { out.println("ERR ISCOPE needs a PC link"); return; }
    if (sc.active) { out.println("ERR ISCOPE still sending"); return; }
    uint32_t us;
    if (arg) {
        char* end;
        const long v = strtol(arg, &end, 10);
        if (*end || v < 0 || v > 1000) { out.println("ERR ISCOPE [us 0..1000]"); return; }
        us = (uint32_t)v;
    } else {
        // two output periods over the 250 points (50 Hz: 160 us)
        const float f = bridge.getFrequency();
        us = f > 0.0f ? (uint32_t)(2.0e6f / f / PS_SCOPE_MAX_N) : 100;
        if (us > 1000) us = 1000;
    }
    const bool on = bridge.isRunning();
    int tripped = 0;
    const int n = sense.captureScope(scopeBuf, PS_SCOPE_MAX_N, us, on ? ilimA : 0.0f,
                                     on ? vinMaxV : 0.0f, &tripped);
    if (tripped && bridge.isRunning()) trip(tripped == 1 ? Fault::OverCurrent : Fault::OverVoltage);

    float mn[4] = {1e9f, 1e9f, 1e9f, 1e9f}, mx[4] = {-1e9f, -1e9f, -1e9f, -1e9f}, sum[4] = {0, 0, 0, 0};
    for (int k = 0; k < n; k++) {
        const float v[4] = {sense.mvToAmps(scopeBuf[k].iMv), PowerSense::mvToVolts(scopeBuf[k].vaMv),
                            PowerSense::mvToVolts(scopeBuf[k].vbMv), PowerSense::mvToVolts(scopeBuf[k].vinMv)};
        for (int c = 0; c < 4; c++) {
            if (v[c] < mn[c]) mn[c] = v[c];
            if (v[c] > mx[c]) mx[c] = v[c];
            sum[c] += v[c];
        }
    }
    const uint32_t span = n > 1 ? scopeBuf[n - 1].tUs : 0;
    sc = {};
    sc.active = true;
    sc.to = cmdSrc;
    sc.n = (uint16_t)n;
    sc.conn = ble.connCount();
    sc.lastMs = millis();
    scopeLine("SCOPE:BEGIN N:%d DT:%.1f SPAN:%lu MODE:%s F:%.3f RUN:%d I0:%.1f%s\n", n,
              n > 1 ? (float)span / (n - 1) : 0.0f, (unsigned long)span, bridge.getModeName(),
              bridge.getFrequency(), on, sense.getZeroMv(),
              tripped == 1 ? " TRIP:OVERCURRENT" : tripped == 2 ? " TRIP:OVERVOLTAGE" : "");
    scopeLine("SCOPE:STAT I:%.3f/%.3f/%.3f VA:%.2f/%.2f/%.2f VB:%.2f/%.2f/%.2f VIN:%.2f/%.2f/%.2f\n",
              mn[0], sum[0] / n, mx[0], mn[1], sum[1] / n, mx[1], mn[2], sum[2] / n, mx[2],
              mn[3], sum[3] / n, mx[3]);
    scopeLine("SCOPE:COLS t_us,i_a,va_v,vb_v,vin_v\n");
}

static void pollScope() {
    if (!sc.active) return;
    const bool bleGone = sc.to == CmdSrc::Ble && (!ble.isSubscribed() || ble.connCount() != sc.conn);
    if (bleGone || millis() - sc.lastMs > SD_DL_TIMEOUT_MS) {
        sc.active = false;
        if (bleGone) out.println("SCOPE:ABORT link lost");
        else scopeLine("SCOPE:ABORT timeout\n");
        return;
    }
    for (int k = 0; k < SCOPE_LINES_PER_LOOP && sc.next < sc.n && sdRoom(sc.to); k++) {
        const PsScopeSample& s = scopeBuf[sc.next++];
        scopeLine("SC:%lu,%.3f,%.2f,%.2f,%.2f\n", (unsigned long)s.tUs, sense.mvToAmps(s.iMv),
                  PowerSense::mvToVolts(s.vaMv), PowerSense::mvToVolts(s.vbMv),
                  PowerSense::mvToVolts(s.vinMv));
        sc.lastMs = millis();
    }
    if (sc.next >= sc.n) {
        scopeLine("SCOPE:END N:%u\n", sc.n);
        sc.active = false;
    }
}

static void setMsg(const char* m) {
    strncpy(lastMsg, m, sizeof(lastMsg) - 1);
    lastMsg[sizeof(lastMsg) - 1] = '\0';
    lastMsgMs = millis();
}

// OK/ERR reply on serial; an error also shows on the LCD. A change to a
// setting marks the settings for saving.
static void reply(bool ok, const char* what, bool isSetting = false) {
    out.printf("%s %s\n", ok ? "OK" : "ERR", what);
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
    const bool wasRunning = bridge.isRunning();

    if (!strcmp(cmd, "ON") || !strcmp(cmd, "START")) {
        if (fault != Fault::None) {
            out.println("ERR fault active, send CLR");
            setMsg("Clear the fault first");
        } else if (sense.getVin() > vinMaxV) {
            out.println("ERR VIN above VMAX");
            setMsg("VIN above VMAX");
        } else {
            ilimCount = 0;
            vmaxCount = 0;
            if (bridge.start()) {
                out.println("OK ON");
                cmdChanged = true;
                startedFromBle = cmdSrc == CmdSrc::Ble;
            } else {
                fault = Fault::StartFailed;
                out.printf("ERR start: %s\n", bridge.lastError());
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
        const bool ok = v > 0.1f && v < ILIM_MAX_A;
        if (ok) ilimA = v;
        reply(ok, "ILIM", true);
    } else if (!strcmp(cmd, "VMAX") && arg) {
        const float v = atof(arg);
        const bool ok = v > 1.0f && v < 17.0f;
        if (ok) vinMaxV = v;
        reply(ok, "VMAX", true);
    } else if (!strcmp(cmd, "CAL")) {
        float mv = 0.0f;
        if (bridge.isRunning()) {
            out.println("ERR CAL needs the bridge OFF");
            setMsg("CAL: turn the output off");
        } else if (sense.calibrateZero(&mv)) {
            out.printf("OK CAL I0:%.1f mV\n", mv);
        } else {
            // a dead INA240 or current flowing would leave ILIM blind
            out.printf("ERR CAL read %.1f mV, expected %.0f +- %.0f, kept I0:%.1f mV\n", mv, PS_I_ZERO_MV,
                       PS_I_ZERO_TOL_MV, sense.getZeroMv());
            setMsg("CAL: offset out of range");
        }
    } else if (!strcmp(cmd, "CLR")) {
        const bool hadFault = fault != Fault::None;
        fault = Fault::None;
        lastMsg[0] = '\0';
        reply(true, "CLR");
        cmdChanged = hadFault;
    } else if (!strcmp(cmd, "REC")) {
        if (arg && !strcmp(arg, "ON")) {
            char* ms = strtok(nullptr, " \t");
            // A repeated REC ON must not close the file and open a new one
            // (a bouncing touch press used to make several files). Only an
            // explicit period restarts a running recording.
            if (rec.isBusy()) {
                out.println("OK REC busy");
            } else if (rec.isRecording() && !ms) {
                out.printf("OK REC already on FILE:%s\n", rec.fileName());
            } else {
                rec.start(ms ? (uint32_t)atol(ms) : REC_DEFAULT_MS);
                out.println("OK REC starting");
            }
        } else if (arg && !strcmp(arg, "OFF")) {
            logRow("REC OFF");
            rec.stop();
        } else {
            out.printf("REC:%d FILE:%s ROWS:%lu DROPPED:%lu PERIOD:%lu ms\n", rec.isRecording(),
                          rec.isRecording() ? rec.fileName() : "-", (unsigned long)rec.rows(),
                          (unsigned long)rec.dropped(), (unsigned long)rec.periodMs());
        }
    } else if (!strcmp(cmd, "SD")) {
        sdCommand(arg);
    } else if (!strcmp(cmd, "ISCOPE")) {
        scopeCommand(arg);
    } else if (!strcmp(cmd, "TEL")) {
        bool ok = true;
        if (arg && (!strcmp(arg, "OFF") || !strcmp(arg, "0"))) telMs = 0;
        else if (arg) {
            const long v = atol(arg);
            ok = v >= TEL_MIN_MS && v <= 60000;   // a few ms would flood the BLE link
            if (ok) telMs = (uint32_t)v;
        }
        reply(ok, "TEL");
    } else if (!strcmp(cmd, "BLE")) {
        out.printf("BLE:%s NAME:%s ADDR:%s CONN:%d SUB:%d MTU:%u ITV:%.2f ms LAT:%u TO:%u ms\n",
                   bleOk ? "OK" : "FAIL", BLE_DEVICE_NAME, ble.address(), ble.isConnected(),
                   ble.isSubscribed(), ble.mtu(), ble.intervalMs(), ble.latency(), ble.timeoutMs());
        out.printf("BLETX SENT:%lu BUSY:%lu ERR:%lu RC:%d DROP:%lu Q:%u CMDDROP:%lu\n",
                   (unsigned long)ble.sent(), (unsigned long)ble.busy(), (unsigned long)ble.fails(),
                   ble.lastError(), (unsigned long)ble.dropped(), (unsigned)ble.queued(),
                   (unsigned long)ble.cmdDropped());
        out.printf("BLELINK PHY:%u/%u DLE_RC:%d PHY_RC:%d\n", ble.phyTx(), ble.phyRx(),
                   ble.dleResult(), ble.phyResult());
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
        out.println("ERR unknown command, try HELP");
    }
    // MODE / F / DT / FC restart a running bridge. If that restart failed the
    // bridge is off now: make it a fault, not just "out of range".
    if (wasRunning && !bridge.isRunning() && fault == Fault::None && strcmp(cmd, "OFF") && strcmp(cmd, "STOP")) {
        fault = Fault::StartFailed;
        out.printf("FAULT:%s %s\n", faultName(fault), bridge.lastError());
        setMsg("Restart failed, output off");
        cmdChanged = true;
    }
    if (cmdChanged) logRow(orig);
    refreshLed();
    publishStatus();
}

static void pollSerial() {
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c == '\r' || c == '\n') {
            if (lineTooLong) {
                // never run a cut-off command: a long number could become another setpoint
                out.printf("ERR line too long (max %u)\n", (unsigned)(sizeof(lineBuf) - 1));
            } else if (lineLen) {
                lineBuf[lineLen] = '\0';
                cmdSrc = CmdSrc::Serial;
                handleCommand(lineBuf);
            }
            lineLen = 0;
            lineTooLong = false;
        } else if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = c;
        } else {
            lineTooLong = true;
        }
    }
}

// The touchscreen sends the same text commands, so both paths share the
// validation and the bridge is only ever touched from loop() (core 1).
static void pollTouchCommands() {
    if (!displayOk) return;
    char cmd[UI_CMD_LEN];
    while (display.popCommand(cmd, sizeof(cmd))) {
        out.printf("> %s (touch)\n", cmd);
        cmdSrc = CmdSrc::Touch;
        handleCommand(cmd);
    }
    const SwipeEvent sw = display.takeSwipe();
    if (sw != SwipeEvent::None) {
        static const char* const kSwipe[] = {"NONE", "LEFT", "RIGHT", "UP", "DOWN"};
        out.printf("SWIPE:%s ROT:%u\n", kSwipe[(uint8_t)sw], display.getRotation());
    }
}

static void pollRecorder() {
    char m[64];
    bool err = false;
    if (!rec.takeMessage(m, sizeof(m), err)) return;
    out.println(m);
    if (err) setMsg(m + 4);   // without "ERR "
    else if (rec.isRecording()) {
        char ev[40];
        snprintf(ev, sizeof(ev), "REC ON FW %s", FW_VERSION);
        logRow(ev);
    }
    publishStatus();
}

// Commands from the BLE GUI run through the same handler as serial and touch.
static void pollBle() {
    if (!bleOk) return;
    ble.pump();   // queued output to the GUI
    char cmd[BLE_CMD_LEN];
    while (ble.popCommand(cmd, sizeof(cmd))) {
        if (!strcmp(cmd, BLE_CMD_TOO_LONG)) {
            out.printf("ERR line too long (max %u)\n", (unsigned)(BLE_CMD_LEN - 1));
            continue;
        }
        out.printf("> %s (ble)\n", cmd);
        cmdSrc = CmdSrc::Ble;
        handleCommand(cmd);
    }
    static uint32_t cmdDropSeen = 0;
    if (ble.cmdDropped() != cmdDropSeen) {
        out.printf("ERR BLE command queue full, %lu command(s) lost\n",
                   (unsigned long)(ble.cmdDropped() - cmdDropSeen));
        cmdDropSeen = ble.cmdDropped();
    }
    static bool wasConnected = false;
    if (ble.isConnected() != wasConnected) {
        wasConnected = ble.isConnected();
        out.printf("BLE:%s\n", wasConnected ? "CONNECTED" : "DISCONNECTED");
        // Failsafe: output started from the GUI must not keep running once the
        // GUI (and its STOP button) is gone. Started from the screen or USB: kept.
        if (!wasConnected && bridge.isRunning() && startedFromBle) trip(Fault::LinkLost);
        publishStatus();
    }
    if (ble.takeParamsChanged() && ble.isConnected())
        out.printf("BLE:PARAMS ITV:%.2f ms LAT:%u TO:%u ms PHY:%u/%u\n", ble.intervalMs(), ble.latency(),
                   ble.timeoutMs(), ble.phyTx(), ble.phyRx());
}

static void checkProtection() {
    const bool newVin = sense.hasNewVin();
    if (!bridge.isRunning()) return;
    if (newVin) {   // every 2 ms sample, not the 100 ms average
        if (sense.getLastVin() > vinMaxV) {
            if (++vmaxCount >= VMAX_TRIP_SAMPLES) { trip(Fault::OverVoltage); return; }
        } else {
            vmaxCount = 0;
        }
    }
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

    // USB plugged in but the PC port not open: nobody reads, and by default
    // every Serial.write waits up to 20 x 100 ms for room. loop() then stalled
    // ~2 s per line (telemetry and BLE came in bursts, the current sampling
    // and the protection checks stopped meanwhile). Never wait: output with
    // no reader is dropped, and a 4 KB buffer holds a burst (HELP) for a
    // reader that is there.
    Serial.setTxBufferSize(SERIAL_TX_BUF);
    Serial.setTxTimeoutMs(0);
    Serial.begin(115200);
    const uint32_t t0 = millis();
    while (!Serial && millis() - t0 < 1500) delay(10);

    float i0 = 0.0f;
    const bool calOk = sense.calibrateZero(&i0);
    displayOk = display.begin(FW_VERSION);
    if (!rec.begin()) out.println("WARN: recorder task failed");
    bleOk = ble.begin(BLE_DEVICE_NAME);
    out.println("\nDC-AC H-bridge controller, bridge OFF. Type HELP.");
    printVersion();
    if (!displayOk) out.println("WARN: LCD init failed, running without it");
    if (!calOk) out.printf("WARN: current offset %.1f mV is off (INA240?), using %.1f mV\n", i0, sense.getZeroMv());
    if (esp_reset_reason() == ESP_RST_TASK_WDT || esp_reset_reason() == ESP_RST_INT_WDT ||
        esp_reset_reason() == ESP_RST_PANIC) {
        out.printf("WARN: the last reset was a %s; the bridge was turned off by it\n", resetReasonName());
    }

    // loop() runs the protection: if it stalls, reset (the gates are parked
    // low at boot and the bridge stays OFF). Only loop() is watched here; the
    // idle tasks are not, so a slow SD card init on core 0 can't reset it.
    esp_task_wdt_config_t wdt = {};
    wdt.timeout_ms = LOOP_WDT_MS;
    wdt.idle_core_mask = 0;
    wdt.trigger_panic = true;
    if (esp_task_wdt_reconfigure(&wdt) != ESP_OK) esp_task_wdt_init(&wdt);
    esp_task_wdt_add(nullptr);
    refreshLed();
    publishStatus();
}

void loop() {
    esp_task_wdt_reset();
    pollSerial();
    pollTouchCommands();
    pollBle();
    const bool window = sense.update();
    if (window) {
        senseWindows++;
        if (rec.due(millis())) logRow(nullptr);
        publishStatus();
    }
    pollRecorder();
    pollSdFiles();
    pollScope();
    checkProtection();
    bridge.update();
    led.update();
    saveSettingsIfDue();

    if (telMs && millis() - lastTelMs >= telMs) {
        lastTelMs = millis();
        printTelemetry();
    }
}
