#pragma once

#include <Arduino.h>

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

#define LCD_REFRESH_MS   200
#define LCD_TICK_MS      20       // touch polling period
#define LCD_TASK_CORE    0        // loop(), the MCPWM ISR and the ADC stay on core 1

#define SWIPE_MIN_PX     50       // horizontal travel needed for a swipe
#define SWIPE_MAX_MS     1500
#define TOUCH_RELEASE_MS 120      // no touch report for this long = finger lifted

// Everything the screen shows. main.cpp fills it; the display task copies it.
struct StatusSnapshot {
    bool     running;
    bool     spwm;
    float    freqHz;
    uint32_t carrierHz;
    float    modActual;
    float    modTarget;
    uint32_t deadTimeNs;
    float    vin, va, vb;
    float    iAvg, iRms, iPk;
    float    ilimA, vmaxV;
    const char* fault;   // "NONE" when healthy; must point to a string literal
};

enum class SwipeEvent : uint8_t { None, Left, Right };

class StatusDisplay {
public:
    // Initialises panel and touch, then starts a low-priority task on
    // LCD_TASK_CORE that polls the touch and redraws. Returns false if the
    // panel or frame buffer could not be set up (firmware keeps running).
    bool begin();

    // Cheap: copies the snapshot under a spinlock. Call as often as you like.
    void publish(const StatusSnapshot& s);

    void    setRotation(uint8_t r);          // 0..3, applied by the task
    uint8_t getRotation() const { return _rotation; }
    bool    hasTouch() const    { return _touchOk; }

    // Last swipe seen by the task, for logging from loop(). Clears it.
    SwipeEvent takeSwipe();

    void setBacklight(bool on);

private:
    static void _taskEntry(void* arg);
    static void IRAM_ATTR _onTouchInt();
    void _pollTouch(uint32_t now);
    bool _readTouch(int16_t& px, int16_t& py, uint8_t& count);
    void _onSwipe(int16_t dpx, int16_t dpy);
    void _applyRotation(uint8_t r);
    void _draw(const StatusSnapshot& s);
    void _drawLandscape(const StatusSnapshot& s, bool faulted, uint16_t barColor);
    void _drawPortrait(const StatusSnapshot& s, bool faulted, uint16_t barColor);

    StatusSnapshot _shared = {};
    portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
    bool _ready = false;
    bool _touchOk = false;

    volatile uint8_t _rotation = LCD_DEFAULT_ROTATION;
    volatile int8_t  _requestedRotation = -1;
    volatile SwipeEvent _swipe = SwipeEvent::None;
    bool _saveRotation = false;   // NVS write waits until the bridge is off

    // touch tracking (display task only)
    bool     _down = false;
    int16_t  _startX = 0, _startY = 0, _lastX = 0, _lastY = 0;
    uint32_t _downMs = 0, _seenMs = 0;
};
