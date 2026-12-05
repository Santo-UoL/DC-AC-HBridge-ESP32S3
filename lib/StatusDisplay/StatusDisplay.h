#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

// On-board 1.47" LCD and touch of the Waveshare ESP32-S3-Touch-LCD-1.47.
// Pins from Waveshare's own Arduino examples; none of them are used by the
// DC-AC PCB (GPIO 1-9). J4.5/J4.6 carry GPIO41/42 but are not connected.
#define LCD_PIN_SCK   38
#define LCD_PIN_MOSI  39
#define LCD_PIN_CS    21
#define LCD_PIN_DC    45
#define LCD_PIN_RST   40
#define LCD_PIN_BL    46

#define TP_PIN_SDA    42      // AXS5106L touch, I2C address 0x63
#define TP_PIN_SCL    41
#define TP_PIN_RST    47
#define TP_PIN_INT    48
#define TP_I2C_ADDR   0x63

#define LCD_PANEL_W   172     // native (portrait) size of the JD9853 panel
#define LCD_PANEL_H   320
#define LCD_COL_OFS   34      // the 172-px panel sits at column 34 of 240

// 0..3, quarter turns. 1 and 3 are landscape, 0 and 2 portrait. Changed by a
// left/right swipe on the screen or the ROT command, and kept in NVS.
#define LCD_DEFAULT_ROTATION 1

#define LCD_SPLASH_MS      1800    // boot logo (University of Leeds | LIRMM) shown this long
#define LCD_REFRESH_MS     200
#define LCD_TICK_MS        20      // touch polling period
#define LCD_TASK_CORE      0       // loop(), the MCPWM ISR and the ADC stay on core 1

#define SWIPE_MIN_PX       50      // horizontal travel needed for a swipe
#define SWIPE_MAX_MS       1500
#define TAP_SLOP_PX        18      // more travel than this is not a tap
#define TOUCH_RELEASE_MS   150     // no touch report for this long = finger lifted
#define TOUCH_MAX_HOLD_MS  8000    // safety: a hold never lasts longer than this
#define HOLD_DELAY_MS      450     // -/+ held this long starts repeating
#define HOLD_REPEAT_MS     110
#define HOLD_FAST_MS       2000    // after this the step grows x10 (x5 for some)
#define START_ARM_MS       3000    // START must be tapped twice within this time
#define TAP_GUARD_MS       300     // START / REC: taps on the same button closer than this are one press,
                                   // and a press that starts this soon after a lift continues it
#define REC_TAP_LOCK_MS    1500    // REC: no new REC command this long after one was sent
#define MSG_SHOW_MS        3500

#define GRAPH_PER_S        10      // trend samples per second: one per 100 ms PowerSense window
#define GRAPH_LEN          600     // trend history = 60 s
#define UI_CMD_LEN         32      // commands from the touchscreen, same text as serial
#define UI_CMD_QUEUE       8
#define UI_ILIM_MAX        3.4f    // -/+ stops here; main.cpp accepts ILIM below 3.5 A

// Everything the screen shows. main.cpp fills it; the display task copies it.
struct StatusSnapshot {
    bool     running;
    bool     spwm;
    float    sqHz, duty, tonUs, toffUs;          // square: f, Ton/(Ton+Toff), times
    float    spwmHz;                             // SPWM fundamental
    uint32_t carrierHz;
    float    modActual, modTarget, rampPerS;
    uint32_t deadTimeNs;
    float    vin, va, vb;
    float    iAvg, iRms, iPk;
    float    ilimA, vmaxV;
    const char* fault;   // "NONE" when healthy; must point to a string literal
    bool     recording;  // SD card recording
    bool     bleConnected;
    bool     recBusy;    // REC start/stop in progress
    uint32_t recSec;     // seconds since recording started
    uint32_t seq;        // PowerSense window counter; a new value = a new graph sample
    char     msg[32];    // last error from the command handler
    uint32_t msgMs;      // millis() when msg was set
};

enum class SwipeEvent : uint8_t { None, Left, Right, Up, Down };

class StatusDisplay {
public:
    // Initialises panel and touch, then starts a low-priority task on
    // LCD_TASK_CORE that polls the touch and redraws. Returns false if the
    // panel or frame buffer could not be set up (firmware keeps running).
    bool begin(const char* version = nullptr);   // version goes on the boot logo screen

    // Cheap: copies the snapshot under a spinlock. Call as often as you like.
    void publish(const StatusSnapshot& s);

    // Commands entered on the touchscreen ("F 1000", "ON", ...). loop() pops
    // them and runs them through the serial command handler.
    bool popCommand(char* out, size_t n);

    void    setRotation(uint8_t r);          // 0..3, applied by the task
    uint8_t getRotation() const { return _rotation; }
    bool    hasTouch() const    { return _touchOk; }
    void    setTouchDebug(bool on) { _debug = on; }   // log every press/release on Serial

    // Last swipe seen by the task, for logging from loop(). Clears it.
    SwipeEvent takeSwipe();

    // The orientation changed and should go to NVS. loop() asks, and writes it
    // with saveRotation() only when a flash write can't upset the bridge
    // (an NVS write from the display task could land just after an SPWM start).
    bool takeRotationSave();
    void saveRotation();

    void setBacklight(bool on);

    // Editable settings, in the order of the SET page rows.
    enum Param : uint8_t { P_MODE, P_FREQ, P_TON, P_TOFF, P_DUTY, P_M, P_FC, P_RAMP, P_DT, P_ILIM };

private:
    void _drawSplash();
    const char* _version = nullptr;
    // Touch targets, registered while drawing and hit-tested on touch.
    enum Zone : uint8_t { Z_NONE, Z_TAB_STATUS, Z_TAB_SET, Z_TAB_GRAPH, Z_GRAPH, Z_PILL, Z_RUN, Z_REC, Z_MINUS, Z_PLUS, Z_ROW0 };
    struct Rect { int16_t x, y, w, h; uint8_t id; };
    static const uint8_t SET_ROWS = 7;

    static void _taskEntry(void* arg);
    static void IRAM_ATTR _onTouchInt();

    bool _pollTouch(uint32_t now, const StatusSnapshot& s);
    bool _readTouch(int16_t& px, int16_t& py, uint8_t& count);
    void _toScreen(int16_t px, int16_t py, int16_t& x, int16_t& y) const;
    void _release(uint32_t now, const StatusSnapshot& s, bool forced = false);
    void _onTap(uint8_t zone, const StatusSnapshot& s, uint32_t now);
    void _step(const StatusSnapshot& s, int dir, bool fast);
    void _post(const char* cmd);
    void _note(const char* msg);
    void _applyRotation(uint8_t r);

    void _addZone(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t id);
    uint8_t _hit(int16_t x, int16_t y) const;
    bool _isPressed(uint8_t id) const;
    bool _armed(uint32_t now) const { return _armMs && now - _armMs < START_ARM_MS; }
    Param _rowParam(bool spwm, uint8_t row) const;

    void _draw(const StatusSnapshot& s, uint32_t now);
    void _drawHeader(const StatusSnapshot& s, bool faulted, bool portrait);
    void _drawStatus(const StatusSnapshot& s, bool faulted, bool portrait, uint32_t now);
    void _drawSettings(const StatusSnapshot& s, bool portrait);
    void _drawWave(const StatusSnapshot& s, int16_t x, int16_t y, int16_t w, int16_t h);
    void _drawRunButton(const StatusSnapshot& s, bool faulted, int16_t x, int16_t y,
                        int16_t w, int16_t h, uint32_t now);
    void _drawRecButton(const StatusSnapshot& s, int16_t x, int16_t y, int16_t w, int16_t h,
                        uint32_t now);
    void _drawStepButton(bool plus, const StatusSnapshot& s, int16_t x, int16_t y, int16_t w, int16_t h);
    void _drawBanner(const StatusSnapshot& s, bool faulted, uint32_t now);
    void _drawGraph(const StatusSnapshot& s, bool portrait);
    void _drawChart(int16_t x, int16_t y, int16_t w, int16_t h, const float* a, uint16_t colA,
                    const float* b, uint16_t colB, float minFs, bool showRun);
    void _pushSample(const StatusSnapshot& s);

    StatusSnapshot _shared = {};
    portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
    QueueHandle_t _cmdQ = nullptr;
    bool _ready = false;
    bool _touchOk = false;
    volatile bool _debug = false;

    volatile uint8_t _rotation = LCD_DEFAULT_ROTATION;
    volatile int8_t  _requestedRotation = -1;
    volatile SwipeEvent _swipe = SwipeEvent::None;
    volatile bool _saveRotation = false;   // set by the task, written to NVS by loop()

    // UI state (display task only)
    uint8_t  _page = 0;           // 0 = STATUS, 1 = SET, 2 = GRAPH
    uint8_t  _span = 2;           // GRAPH time span: 10 / 30 / 60 s

    // trend history (display task only), ring buffer, newest at _gHead - 1
    float    _gVin[GRAPH_LEN], _gIrms[GRAPH_LEN], _gIpk[GRAPH_LEN];
    uint8_t  _gOn[GRAPH_LEN];
    uint16_t _gHead = 0, _gCount = 0;
    uint32_t _lastSeq = 0;
    uint8_t  _selRow = 1;         // SET page: selected row (FREQ)
    uint32_t _armMs = 0;          // START armed at this time
    uint8_t  _guardZone = 0;      // last START / REC tap (see TAP_GUARD_MS)
    uint32_t _guardMs = 0;
    uint32_t _recSentMs = 0;      // last REC command from the screen, 0 = none
    float    _postedVal = 0.0f;   // last value sent with -/+ during this press
    bool     _postedValid = false;
    bool     _holdStop = false;     // the bridge refused a step: no more repeats this press
    char     _localMsg[32] = "";
    uint32_t _localMsgMs = 0;

    Rect    _zones[20];
    uint8_t _nZones = 0;

    // touch tracking (display task only), screen coordinates
    bool     _down = false;
    bool     _needLift = false;    // after a forced release: no new press until the chip reports none
    bool     _contPress = false;   // this press began right after a lift (contact dropout)
    uint32_t _lastUpMs = 0;
    uint8_t  _lastEvent = 0;
    uint16_t _intCount = 0;
    bool     _moved = false;
    uint8_t  _pressZone = Z_NONE;
    uint16_t _repeats = 0;
    int16_t  _startX = 0, _startY = 0, _lastX = 0, _lastY = 0;
    uint32_t _downMs = 0, _seenMs = 0, _lastRepeatMs = 0;
};
