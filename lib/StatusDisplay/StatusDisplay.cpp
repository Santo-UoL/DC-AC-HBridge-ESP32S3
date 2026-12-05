#include "StatusDisplay.h"
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <Wire.h>
#include <math.h>
// Adafruit GFX fonts; they need the GFXfont type from Arduino_GFX first.
#include "FreeSans9pt7b.h"
#include "FreeSansBold9pt7b.h"
#include "FreeSansBold12pt7b.h"
#include "FreeSansBold18pt7b.h"
#include "LeedsLogo.h"

static Arduino_DataBus* s_bus = nullptr;
static Arduino_GFX*     s_lcd = nullptr;
static Arduino_Canvas*  s_canvas = nullptr;
static volatile bool    s_tpInt = false;

// JD9853 register setup, taken from Waveshare's Arduino example for this
// board (01_gfx_helloworld). It runs after the generic ST7789 init.
static const uint8_t kJd9853Init[] = {
    BEGIN_WRITE,
    WRITE_COMMAND_8, 0x11,          // sleep out
    END_WRITE,
    DELAY, 120,

    BEGIN_WRITE,
    WRITE_C8_D16, 0xDF, 0x98, 0x53,
    WRITE_C8_D8, 0xB2, 0x23,
    WRITE_COMMAND_8, 0xB7, WRITE_BYTES, 4, 0x00, 0x47, 0x00, 0x6F,
    WRITE_COMMAND_8, 0xBB, WRITE_BYTES, 6, 0x1C, 0x1A, 0x55, 0x73, 0x63, 0xF0,
    WRITE_C8_D16, 0xC0, 0x44, 0xA4,
    WRITE_C8_D8, 0xC1, 0x16,
    WRITE_COMMAND_8, 0xC3, WRITE_BYTES, 8, 0x7D, 0x07, 0x14, 0x06, 0xCF, 0x71, 0x72, 0x77,
    WRITE_COMMAND_8, 0xC4, WRITE_BYTES, 12,
    0x00, 0x00, 0xA0, 0x79, 0x0B, 0x0A, 0x16, 0x79, 0x0B, 0x0A, 0x16, 0x82,
    WRITE_COMMAND_8, 0xC8, WRITE_BYTES, 32,
    0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00,
    0x3F, 0x32, 0x29, 0x29, 0x27, 0x2B, 0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0D, 0x04, 0x00,
    WRITE_COMMAND_8, 0xD0, WRITE_BYTES, 5, 0x04, 0x06, 0x6B, 0x0F, 0x00,
    WRITE_C8_D16, 0xD7, 0x00, 0x30,
    WRITE_C8_D8, 0xE6, 0x14,
    WRITE_C8_D8, 0xDE, 0x01,
    WRITE_COMMAND_8, 0xB7, WRITE_BYTES, 5, 0x03, 0x13, 0xEF, 0x35, 0x35,
    WRITE_COMMAND_8, 0xC1, WRITE_BYTES, 3, 0x14, 0x15, 0xC0,
    WRITE_C8_D16, 0xC2, 0x06, 0x3A,
    WRITE_C8_D16, 0xC4, 0x72, 0x12,
    WRITE_C8_D8, 0xBE, 0x00,
    WRITE_C8_D8, 0xDE, 0x02,
    WRITE_COMMAND_8, 0xE5, WRITE_BYTES, 3, 0x00, 0x02, 0x00,
    WRITE_COMMAND_8, 0xE5, WRITE_BYTES, 3, 0x01, 0x02, 0x00,
    WRITE_C8_D8, 0xDE, 0x00,
    WRITE_C8_D8, 0x35, 0x00,
    WRITE_C8_D8, 0x3A, 0x05,         // RGB565
    WRITE_COMMAND_8, 0x2A, WRITE_BYTES, 4, 0x00, 0x22, 0x00, 0xCD,
    WRITE_COMMAND_8, 0x2B, WRITE_BYTES, 4, 0x00, 0x00, 0x01, 0x3F,
    WRITE_C8_D8, 0xDE, 0x02,
    WRITE_COMMAND_8, 0xE5, WRITE_BYTES, 3, 0x00, 0x02, 0x00,
    WRITE_C8_D8, 0xDE, 0x00,
    WRITE_C8_D8, 0x36, 0x00,
    WRITE_COMMAND_8, 0x21,           // inversion on (IPS)
    END_WRITE,
    DELAY, 10,

    BEGIN_WRITE,
    WRITE_COMMAND_8, 0x29,           // display on
    END_WRITE
};

// ---------------------------------------------------------------- look

static const uint16_t C_BG     = RGB565(8, 10, 14);
static const uint16_t C_PANEL  = RGB565(26, 30, 38);
static const uint16_t C_LINE   = RGB565(58, 64, 76);
static const uint16_t C_TEXT   = RGB565(236, 239, 243);
static const uint16_t C_DIM    = RGB565(138, 146, 158);
static const uint16_t C_ACCENT = RGB565(48, 132, 255);
static const uint16_t C_SEL    = RGB565(24, 58, 112);
static const uint16_t C_RUN    = RGB565(22, 150, 70);
static const uint16_t C_STOP   = RGB565(210, 40, 40);
static const uint16_t C_ARM    = RGB565(226, 140, 16);
static const uint16_t C_OFF    = RGB565(70, 76, 88);
static const uint16_t C_FAULT  = RGB565(190, 28, 28);
static const uint16_t C_POS    = RGB565(255, 192, 56);   // +V, volts
static const uint16_t C_NEG    = RGB565(64, 192, 255);   // -V, amps
static const uint16_t C_NEG2   = RGB565(30, 92, 128);    // I peak trace
static const uint16_t C_GRID   = RGB565(38, 43, 52);

static const uint8_t kSpanSec[3] = {10, 30, 60};

static const GFXfont* F_SMALL = &FreeSans9pt7b;
static const GFXfont* F_BOLD  = &FreeSansBold9pt7b;
static const GFXfont* F_MID   = &FreeSansBold12pt7b;
static const GFXfont* F_BIG   = &FreeSansBold18pt7b;

static const char* kPrefsNs  = "ui";
static const char* kPrefsRot = "rot";

enum Align : uint8_t { A_LEFT, A_CENTER, A_RIGHT };

// y is the text baseline (GFX fonts)
static void text(const GFXfont* f, uint16_t col, int16_t x, int16_t y, const char* s, Align a = A_LEFT) {
    Arduino_Canvas* g = s_canvas;
    g->setFont(f);
    g->setTextSize(1);
    g->setTextColor(col);
    if (a != A_LEFT) {
        int16_t x1, y1;
        uint16_t w, h;
        g->getTextBounds(s, 0, y, &x1, &y1, &w, &h);
        x -= (a == A_CENTER) ? (int16_t)(x1 + w / 2) : (int16_t)(x1 + w);
    }
    g->setCursor(x, y);
    g->print(s);
}

static int16_t textWidth(const GFXfont* f, const char* s) {
    int16_t x1, y1;
    uint16_t w, h;
    s_canvas->setFont(f);
    s_canvas->setTextSize(1);
    s_canvas->getTextBounds(s, 0, 50, &x1, &y1, &w, &h);
    return (int16_t)(x1 + w);
}

static void fmtFreq(char* o, size_t n, float hz) {
    if (hz >= 100000.0f)     snprintf(o, n, "%.0f kHz", hz / 1000.0f);
    else if (hz >= 10000.0f) snprintf(o, n, "%.2f kHz", hz / 1000.0f);
    else if (hz >= 1000.0f)  snprintf(o, n, "%.3f kHz", hz / 1000.0f);
    else if (hz >= 100.0f)   snprintf(o, n, "%.1f Hz", hz);
    else                     snprintf(o, n, "%.2f Hz", hz);
}

static void fmtTime(char* o, size_t n, float us) {
    if (us >= 10000.0f)     snprintf(o, n, "%.2f ms", us / 1000.0f);
    else if (us >= 1000.0f) snprintf(o, n, "%.3f ms", us / 1000.0f);
    else if (us >= 100.0f)  snprintf(o, n, "%.1f us", us);
    else                    snprintf(o, n, "%.2f us", us);
}

static const char* paramName(StatusDisplay::Param p) {
    switch (p) {
        case StatusDisplay::P_MODE: return "Mode";
        case StatusDisplay::P_FREQ: return "Frequency";
        case StatusDisplay::P_TON:  return "T on (+V)";
        case StatusDisplay::P_TOFF: return "T off (-V)";
        case StatusDisplay::P_DUTY: return "Duty (+V)";
        case StatusDisplay::P_M:    return "Mod. index";
        case StatusDisplay::P_FC:   return "Carrier";
        case StatusDisplay::P_RAMP: return "Ramp";
        case StatusDisplay::P_DT:   return "Dead time";
        case StatusDisplay::P_ILIM: return "I limit";
    }
    return "";
}

static const char* paramShort(StatusDisplay::Param p) {
    switch (p) {
        case StatusDisplay::P_FREQ: return "Freq";
        case StatusDisplay::P_TON:  return "T on";
        case StatusDisplay::P_TOFF: return "T off";
        case StatusDisplay::P_DUTY: return "Duty";
        case StatusDisplay::P_M:    return "M";
        case StatusDisplay::P_FC:   return "FC";
        case StatusDisplay::P_DT:   return "DT";
        case StatusDisplay::P_ILIM: return "ILIM";
        default: return paramName(p);
    }
}

static float paramValue(const StatusSnapshot& s, StatusDisplay::Param p) {
    switch (p) {
        case StatusDisplay::P_FREQ: return s.spwm ? s.spwmHz : s.sqHz;
        case StatusDisplay::P_TON:  return s.tonUs;
        case StatusDisplay::P_TOFF: return s.toffUs;
        case StatusDisplay::P_DUTY: return s.duty * 100.0f;
        case StatusDisplay::P_M:    return s.modTarget;
        case StatusDisplay::P_FC:   return (float)s.carrierHz;
        case StatusDisplay::P_RAMP: return s.rampPerS;
        case StatusDisplay::P_DT:   return (float)s.deadTimeNs;
        case StatusDisplay::P_ILIM: return s.ilimA;
        default: return 0.0f;
    }
}

static void fmtParam(char* o, size_t n, const StatusSnapshot& s, StatusDisplay::Param p) {
    const float v = paramValue(s, p);
    switch (p) {
        case StatusDisplay::P_MODE: snprintf(o, n, "%s", s.spwm ? "Sine PWM" : "AC square"); break;
        case StatusDisplay::P_FREQ: fmtFreq(o, n, v); break;
        case StatusDisplay::P_TON:
        case StatusDisplay::P_TOFF: fmtTime(o, n, v); break;
        case StatusDisplay::P_DUTY: snprintf(o, n, "%.1f %%", v); break;
        case StatusDisplay::P_M:    snprintf(o, n, "%.2f", v); break;
        case StatusDisplay::P_FC:   snprintf(o, n, "%.1f kHz", v / 1000.0f); break;
        case StatusDisplay::P_RAMP: snprintf(o, n, "%.2f /s", v); break;
        case StatusDisplay::P_DT:   snprintf(o, n, "%lu ns", (unsigned long)s.deadTimeNs); break;
        case StatusDisplay::P_ILIM: snprintf(o, n, "%.1f A", v); break;
    }
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// About 1 % of the value per step, rounded to the step (x10 when fast).
static float decadeStep(float v, int dir, bool fast) {
    const float base = (dir < 0) ? v * 0.9999f : v;
    float st = powf(10.0f, floorf(log10f(base > 1e-6f ? base : 1e-6f)) - 2.0f);
    if (fast) st *= 10.0f;
    const float r = v + dir * st;
    return roundf(r / st) * st;
}

static float linStep(float v, int dir, float st) {
    return roundf((v + dir * st) / st) * st;
}

// ---------------------------------------------------------------- setup

bool StatusDisplay::begin(const char* version) {
    _version = version;
    _cmdQ = xQueueCreate(UI_CMD_QUEUE, UI_CMD_LEN);

    pinMode(LCD_PIN_BL, OUTPUT);
    digitalWrite(LCD_PIN_BL, LOW);

    pinMode(LCD_PIN_RST, OUTPUT);
    digitalWrite(LCD_PIN_RST, LOW);
    delay(10);
    digitalWrite(LCD_PIN_RST, HIGH);
    delay(10);

    s_bus = new Arduino_ESP32SPI(LCD_PIN_DC, LCD_PIN_CS, LCD_PIN_SCK, LCD_PIN_MOSI);
    s_lcd = new Arduino_ST7789(s_bus, GFX_NOT_DEFINED, 0, false,
                               LCD_PANEL_W, LCD_PANEL_H,
                               LCD_COL_OFS, 0, LCD_COL_OFS, 0);
    if (!s_lcd->begin()) return false;
    s_bus->batchOperation(kJd9853Init, sizeof(kJd9853Init));
    s_lcd->setRotation(0);          // the panel stays native; the canvas rotates
    s_lcd->fillScreen(C_BG);

    // Frame buffer in the panel's native 172x320 layout. Its own rotation
    // maps drawing coordinates, so all four orientations use the same buffer
    // and flush() always writes the panel the same way. No flicker.
    s_canvas = new Arduino_Canvas(LCD_PANEL_W, LCD_PANEL_H, s_lcd);
    if (!s_canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) return false;
    s_canvas->setTextWrap(false);

    Preferences prefs;
    uint8_t rot = LCD_DEFAULT_ROTATION;
    if (prefs.begin(kPrefsNs, true)) {
        rot = prefs.getUChar(kPrefsRot, LCD_DEFAULT_ROTATION) & 3;
        prefs.end();
    }
    _applyRotation(rot);
    _drawSplash();   // on screen as soon as the backlight comes on; the task keeps it LCD_SPLASH_MS

    // Touch: reset, then read it from the display task
    pinMode(TP_PIN_RST, OUTPUT);
    digitalWrite(TP_PIN_RST, LOW);
    delay(20);
    digitalWrite(TP_PIN_RST, HIGH);
    delay(300);
    Wire.begin(TP_PIN_SDA, TP_PIN_SCL, 400000);
    Wire.beginTransmission(TP_I2C_ADDR);
    _touchOk = (Wire.endTransmission() == 0);
    if (_touchOk) {
        pinMode(TP_PIN_INT, INPUT_PULLUP);
        attachInterrupt(TP_PIN_INT, _onTouchInt, FALLING);
    }

    digitalWrite(LCD_PIN_BL, HIGH);
    _ready = true;

    return xTaskCreatePinnedToCore(_taskEntry, "lcd", 8192, this, 1, nullptr, LCD_TASK_CORE) == pdPASS;
}

// Draw an 8-bit coverage mask in fg over bg (anti-aliased edges).
static void drawMask(int16_t x0, int16_t y0, const uint8_t* m, int16_t w, int16_t h, uint16_t fg, uint16_t bg) {
    const int fr = (fg >> 11) & 31, fgc = (fg >> 5) & 63, fb = fg & 31;
    const int br = (bg >> 11) & 31, bgc = (bg >> 5) & 63, bb = bg & 31;
    for (int16_t y = 0; y < h; y++) {
        for (int16_t x = 0; x < w; x++) {
            const int a = m[y * w + x];
            if (!a) continue;
            const uint16_t c = (uint16_t)(((br + (fr - br) * a / 255) << 11) |
                                          ((bgc + (fgc - bgc) * a / 255) << 5) |
                                          (bb + (fb - bb) * a / 255));
            s_canvas->drawPixel(x0 + x, y0 + y, c);
        }
    }
}

// Boot screen: University of Leeds logo with LIRMM (Leeds Institute of
// Rheumatic and Musculoskeletal Medicine) beside it, or under it in
// portrait, then the firmware name and version.
void StatusDisplay::_drawSplash() {
    Arduino_Canvas* g = s_canvas;
    const int16_t W = g->width(), H = g->height();
    g->fillScreen(C_BG);
    const char* kInst = "LIRMM";
    const int16_t tw = textWidth(&FreeSansBold18pt7b, kInst);
    int16_t subY;
    if (W > H) {   // landscape: logo | LIRMM in one row
        const int16_t lw = LEEDS_LOGO_LANDSCAPE_W, lh = LEEDS_LOGO_LANDSCAPE_H, gap = 8;
        const int16_t x0 = (W - (lw + 2 * gap + 1 + tw)) / 2, y0 = 34;
        drawMask(x0, y0, kLeedsLogoLandscape, lw, lh, C_TEXT, C_BG);
        g->drawFastVLine(x0 + lw + gap, y0 - 2, lh + 4, C_LINE);
        text(&FreeSansBold18pt7b, C_TEXT, x0 + lw + 2 * gap + 1, y0 + lh - 2, kInst);
        subY = y0 + lh + 40;
    } else {       // portrait: logo, line, LIRMM
        const int16_t lw = LEEDS_LOGO_PORTRAIT_W, lh = LEEDS_LOGO_PORTRAIT_H, y0 = 80;
        drawMask((W - lw) / 2, y0, kLeedsLogoPortrait, lw, lh, C_TEXT, C_BG);
        g->drawFastHLine((W - lw) / 2, y0 + lh + 14, lw, C_LINE);
        text(&FreeSansBold18pt7b, C_TEXT, W / 2, y0 + lh + 56, kInst, A_CENTER);
        subY = y0 + lh + 110;
    }
    text(&FreeSansBold9pt7b, C_DIM, W / 2, subY, "DC-AC H-Bridge", A_CENTER);
    if (_version) {
        char v[24];
        snprintf(v, sizeof(v), "firmware %s", _version);
        text(&FreeSans9pt7b, C_DIM, W / 2, subY + 22, v, A_CENTER);
    }
    g->flush();
}

void IRAM_ATTR StatusDisplay::_onTouchInt() {
    s_tpInt = true;
}

void StatusDisplay::setBacklight(bool on) {
    digitalWrite(LCD_PIN_BL, on ? HIGH : LOW);
}

void StatusDisplay::publish(const StatusSnapshot& s) {
    portENTER_CRITICAL(&_mux);
    _shared = s;
    portEXIT_CRITICAL(&_mux);
}

bool StatusDisplay::popCommand(char* out, size_t n) {
    if (!_cmdQ || n < UI_CMD_LEN) return false;
    return xQueueReceive(_cmdQ, out, 0) == pdTRUE;
}

void StatusDisplay::_post(const char* cmd) {
    if (!_cmdQ) return;
    char buf[UI_CMD_LEN];
    strncpy(buf, cmd, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    xQueueSend(_cmdQ, buf, 0);
}

void StatusDisplay::_note(const char* msg) {
    strncpy(_localMsg, msg, sizeof(_localMsg) - 1);
    _localMsg[sizeof(_localMsg) - 1] = '\0';
    _localMsgMs = millis();
}

void StatusDisplay::setRotation(uint8_t r) {
    _requestedRotation = (int8_t)(r & 3);
}

bool StatusDisplay::takeRotationSave() {
    if (!_saveRotation) return false;
    _saveRotation = false;
    return true;
}

void StatusDisplay::saveRotation() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putUChar(kPrefsRot, _rotation);
        prefs.end();
    }
}

SwipeEvent StatusDisplay::takeSwipe() {
    SwipeEvent e = _swipe;
    _swipe = SwipeEvent::None;
    return e;
}

void StatusDisplay::_applyRotation(uint8_t r) {
    _rotation = r & 3;
    s_canvas->setRotation(_rotation);
}

void StatusDisplay::_taskEntry(void* arg) {
    StatusDisplay* self = static_cast<StatusDisplay*>(arg);
    vTaskDelay(pdMS_TO_TICKS(LCD_SPLASH_MS));   // boot logo drawn in begin()
    s_tpInt = false;                            // touches on the logo screen are not commands
    TickType_t last = xTaskGetTickCount();
    uint32_t lastDrawMs = 0;
    bool dirty = true;

    for (;;) {
        const uint32_t now = millis();

        // exchange, so a ROT that arrives between the read and the clear is kept
        const int8_t req = __atomic_exchange_n(&self->_requestedRotation, (int8_t)-1, __ATOMIC_SEQ_CST);
        if (req >= 0) {
            self->_applyRotation((uint8_t)req);
            self->_saveRotation = true;
            if (self->_down) {   // a press can't continue in another frame (it would look like a swipe)
                self->_down = false;
                self->_pressZone = Z_NONE;
                self->_needLift = true;
            }
            dirty = true;
        }

        StatusSnapshot s;
        portENTER_CRITICAL(&self->_mux);
        s = self->_shared;
        portEXIT_CRITICAL(&self->_mux);

        if (s.seq != self->_lastSeq) {
            // one sample per 100 ms window, also for windows missed while busy
            uint32_t n = s.seq - self->_lastSeq;
            if (n > 5) n = 1;   // first snapshot or a long stall: don't smear the trace
            self->_lastSeq = s.seq;
            while (n--) self->_pushSample(s);
            if (self->_page == 2) dirty = true;
        }

        if (self->_pollTouch(now, s)) dirty = true;

        if (dirty || now - lastDrawMs >= LCD_REFRESH_MS) {
            self->_draw(s, now);
            lastDrawMs = now;
            dirty = false;
        }


        vTaskDelayUntil(&last, pdMS_TO_TICKS(LCD_TICK_MS));
    }
}

// ---------------------------------------------------------------- touch

// Reads the first touch point, in panel coordinates (native portrait,
// same frame as the canvas at rotation 0).
bool StatusDisplay::_readTouch(int16_t& px, int16_t& py, uint8_t& count) {
    uint8_t d[14] = {0};
    Wire.beginTransmission(TP_I2C_ADDR);
    Wire.write(0x01);
    if (Wire.endTransmission() != 0) return false;
    if (Wire.requestFrom((uint8_t)TP_I2C_ADDR, (uint8_t)sizeof(d)) != sizeof(d)) return false;
    Wire.readBytes(d, sizeof(d));

    // FocalTech-style report: d[1] = points, d[2] bits 7:6 = event of the
    // first point (0 down, 1 lift-up, 2 contact, 3 none). After the finger
    // lifts the chip may keep returning one point with the lift-up event,
    // so that counts as no touch.
    count = d[1];
    _lastEvent = d[2] >> 6;
    if (count == 0 || count > 5 || _lastEvent == 1 || _lastEvent == 3) { count = 0; return true; }
    const int16_t rx = (int16_t)(((d[2] & 0x0F) << 8) | d[3]);
    const int16_t ry = (int16_t)(((d[4] & 0x0F) << 8) | d[5]);
    px = (LCD_PANEL_W - 1) - rx;   // the touch X axis runs opposite to the panel
    py = ry;
    return true;
}

// Panel point -> what the viewer sees with the current rotation (same
// mapping as Arduino_Canvas).
void StatusDisplay::_toScreen(int16_t px, int16_t py, int16_t& x, int16_t& y) const {
    switch (_rotation) {
        case 1:  x = py;                       y = (LCD_PANEL_W - 1) - px; break;
        case 2:  x = (LCD_PANEL_W - 1) - px;   y = (LCD_PANEL_H - 1) - py; break;
        case 3:  x = (LCD_PANEL_H - 1) - py;   y = px;                     break;
        default: x = px;                       y = py;                     break;
    }
}

// Returns true when the screen should be redrawn now.
bool StatusDisplay::_pollTouch(uint32_t now, const StatusSnapshot& s) {
    if (!_touchOk) return false;
    bool dirty = false;

    // While a finger is down the chip is read every tick, so a held button
    // keeps repeating and the lift is seen as soon as the count drops to 0.
    if (s_tpInt || _down) {
        if (s_tpInt && _down) _intCount++;
        s_tpInt = false;
        int16_t px = 0, py = 0;
        uint8_t n = 0;
        if (_readTouch(px, py, n)) {
            if (n == 0) _needLift = false;   // the chip saw the finger go
            if (n > 0 && _needLift) {
                // a hold that was cut off (or a ghost touch) must lift first
            } else if (n > 0) {
                int16_t x, y;
                _toScreen(px, py, x, y);
                if (!_down) {
                    _down = true;
                    _intCount = 0;
                    _moved = false;
                    _repeats = 0;
                    _holdStop = false;
                    _postedValid = false;
                    // The chip can drop the contact for a moment while the finger
                    // stays down; a press that starts right after a lift is the
                    // same press, and must not give START / REC a second tap.
                    _contPress = _lastUpMs && now - _lastUpMs < TAP_GUARD_MS;
                    _startX = x; _startY = y;
                    _downMs = now;
                    _pressZone = _hit(x, y);
                    if (_debug) Serial.printf("TOUCH DOWN x:%d y:%d raw:%d,%d zone:%u page:%u row:%u\n",
                                              x, y, px, py, _pressZone, _page, _selRow);
                    dirty = true;
                }
                _lastX = x; _lastY = y;
                _seenMs = now;
                if (!_moved && (abs(x - _startX) > TAP_SLOP_PX || abs(y - _startY) > TAP_SLOP_PX)) {
                    _moved = true;
                    dirty = true;
                }
            } else if (_down) {
                _release(now, s);
                dirty = true;
            }
        }
    }

    if (_down && now - _seenMs > TOUCH_RELEASE_MS) {
        _release(now, s);
        dirty = true;
    } else if (_down && now - _downMs > TOUCH_MAX_HOLD_MS) {
        // Held too long (or a ghost touch): end it without a tap, and take no
        // new press until the chip reports the finger gone, so a stuck touch
        // can't keep stepping a setting or arm and confirm START.
        _release(now, s, true);
        _needLift = true;
        dirty = true;
    }

    // -/+ held: repeat, faster after a while (not on the Mode row)
    if (_down && !_moved && !_holdStop && (_pressZone == Z_MINUS || _pressZone == Z_PLUS) &&
        _rowParam(s.spwm, _selRow) != P_MODE &&
        now - _downMs >= HOLD_DELAY_MS && now - _lastRepeatMs >= HOLD_REPEAT_MS) {
        _step(s, _pressZone == Z_PLUS ? +1 : -1, now - _downMs >= HOLD_FAST_MS);
        _repeats++;
        _lastRepeatMs = now;
        dirty = true;
    }
    return dirty;
}

void StatusDisplay::_release(uint32_t now, const StatusSnapshot& s, bool forced) {
    _down = false;
    _lastUpMs = now ? now : 1;
    const int16_t dx = _lastX - _startX;
    const int16_t dy = _lastY - _startY;
    if (_debug) Serial.printf("TOUCH UP dx:%d dy:%d held:%lums moved:%d repeats:%u zone:%u ev:%u ints:%u\n",
                              dx, dy, (unsigned long)(_seenMs - _downMs), _moved, _repeats, _pressZone,
                              _lastEvent, _intCount);

    // A long straight stroke picks the orientation: left/right = landscape,
    // up/down = portrait. From the other orientation it turns a quarter turn
    // in the swipe direction; within the same one it flips the picture 180.
    const bool horiz = abs(dx) >= SWIPE_MIN_PX && abs(dx) >= 2 * abs(dy);
    const bool vert  = abs(dy) >= SWIPE_MIN_PX && abs(dy) >= 2 * abs(dx);
    if (forced) { _pressZone = Z_NONE; return; }
    if (_repeats == 0 && (horiz || vert) && _seenMs - _downMs <= SWIPE_MAX_MS) {
        const bool landscapeNow = (_rotation & 1) != 0;
        const bool positive = horiz ? dx > 0 : dy > 0;   // right or down
        uint8_t r;
        if (horiz == landscapeNow) r = _rotation ^ 2;
        else                       r = positive ? (_rotation + 1) & 3 : (_rotation + 3) & 3;
        _applyRotation(r);
        _saveRotation = true;
        _swipe = horiz ? (positive ? SwipeEvent::Right : SwipeEvent::Left)
                       : (positive ? SwipeEvent::Down : SwipeEvent::Up);
        _pressZone = Z_NONE;
        return;
    }

    const uint8_t zone = _pressZone;
    _pressZone = Z_NONE;
    if (_moved || _repeats > 0 || zone == Z_NONE) return;
    _onTap(zone, s, now);
}

void StatusDisplay::_onTap(uint8_t zone, const StatusSnapshot& s, uint32_t now) {
    const bool faulted = s.fault && strcmp(s.fault, "NONE") != 0;
    // The touch chip can drop the contact for a moment while the finger is
    // still down, so one press may come out as several taps (seen: 8 x
    // "REC ON" from one press, each opening a new log file). START and REC
    // act on the bridge and the card, so taps on the same one of them closer
    // than TAP_GUARD_MS count as one press; otherwise a single press could
    // arm and confirm START. A rapid series stays one press until it stops.
    if (zone == Z_RUN || zone == Z_REC) {
        if (_contPress) return;   // the second half of a press the chip split in two
        const bool repeat = zone == _guardZone && now - _guardMs < TAP_GUARD_MS;
        _guardZone = zone;
        _guardMs = now;
        if (repeat) return;
    }
    switch (zone) {
        // leaving the page disarms START: a confirm must follow the arm directly
        case Z_TAB_STATUS: _page = 0; _armMs = 0; break;
        case Z_TAB_SET:    _page = 1; _armMs = 0; break;
        case Z_TAB_GRAPH:  _page = 2; _armMs = 0; break;
        case Z_GRAPH:      _span = (_span + 1) % 3; break;
        case Z_PILL:       if (s.running) _post("OFF"); break;   // stop from any page
        case Z_RUN:
            if (faulted) {
                _post("CLR");
            } else if (s.running) {
                _post("OFF");
                _armMs = 0;
            } else if (_armed(now)) {
                _post("ON");
                _armMs = 0;
            } else {
                _armMs = now ? now : 1;
            }
            break;
        case Z_REC:
            // s.recording only changes once the card task has opened or
            // closed the file, so give it time before another toggle.
            if (s.recBusy || (_recSentMs && now - _recSentMs < REC_TAP_LOCK_MS)) break;
            _post(s.recording ? "REC OFF" : "REC ON");
            _recSentMs = now ? now : 1;
            break;
        case Z_MINUS: _step(s, -1, false); break;
        case Z_PLUS:  _step(s, +1, false); break;
        default:
            if (zone >= Z_ROW0 && zone < Z_ROW0 + SET_ROWS) _selRow = zone - Z_ROW0;
            break;
    }
}

StatusDisplay::Param StatusDisplay::_rowParam(bool spwm, uint8_t row) const {
    static const Param kSq[SET_ROWS]   = {P_MODE, P_FREQ, P_TON, P_TOFF, P_DUTY, P_DT, P_ILIM};
    static const Param kSpwm[SET_ROWS] = {P_MODE, P_FREQ, P_M, P_FC, P_RAMP, P_DT, P_ILIM};
    if (row >= SET_ROWS) row = 0;
    return spwm ? kSpwm[row] : kSq[row];
}

// One -/+ step of the selected setting, sent as a normal text command.
// Each step starts from the bridge's current value (the snapshot), clamped to
// the plain limits. Some limits depend on other settings (Ton/Toff vs dead
// time, FC vs F): if the bridge refuses a step, the value in the snapshot
// does not move, the next step would send the same value again, and the
// hold stops there instead of filling the screen with errors.
void StatusDisplay::_step(const StatusSnapshot& s, int dir, bool fast) {
    const Param p = _rowParam(s.spwm, _selRow);
    char cmd[UI_CMD_LEN];
    const float cur = paramValue(s, p);
    float v = cur;
    const float minPulseUs = fmaxf(1.0f, 2.0f * s.deadTimeNs / 1000.0f) * 1.001f;

    switch (p) {
        case P_MODE:
            if ((dir > 0) == s.spwm) return;   // already in that mode
            if (s.running) { _note("Stop output first"); return; }
            _post(dir > 0 ? "MODE SPWM" : "MODE SQ");
            return;
        case P_FREQ:
            v = decadeStep(v, dir, fast);
            if (s.spwm) v = clampf(v, 0.1f, fminf(1000.0f, s.carrierHz / 10.0f));
            else        v = clampf(v, 5.0f, 100000.0f);
            snprintf(cmd, sizeof(cmd), "F %.6g", v);
            break;
        case P_TON:
        case P_TOFF: {
            const float other = (p == P_TON) ? s.toffUs : s.tonUs;
            v = decadeStep(v, dir, fast);
            v = clampf(v, fmaxf(minPulseUs, 10.0f - other), 200000.0f - other);
            snprintf(cmd, sizeof(cmd), "%s %.6g", p == P_TON ? "TON" : "TOFF", v);
            break;
        }
        case P_DUTY:
            v = clampf(linStep(v, dir, fast ? 5.0f : 1.0f), 1.0f, 99.0f);
            snprintf(cmd, sizeof(cmd), "DUTY %.6g", v);
            break;
        case P_M:
            v = clampf(linStep(v, dir, fast ? 0.05f : 0.01f), 0.0f, 0.95f);
            snprintf(cmd, sizeof(cmd), "M %.3f", v);
            break;
        case P_FC:
            v = clampf(linStep(v, dir, fast ? 5000.0f : 500.0f), 2000.0f, 50000.0f);
            snprintf(cmd, sizeof(cmd), "FC %lu", (unsigned long)lroundf(v));
            break;
        case P_RAMP:
            v = clampf(linStep(v, dir, fast ? 0.5f : 0.05f), 0.05f, 100.0f);
            snprintf(cmd, sizeof(cmd), "RAMP %.3f", v);
            break;
        case P_DT:
            v = clampf(linStep(v, dir, fast ? 100.0f : 10.0f), 50.0f, 5000.0f);
            snprintf(cmd, sizeof(cmd), "DT %lu", (unsigned long)lroundf(v));
            break;
        case P_ILIM:
            v = clampf(linStep(v, dir, fast ? 0.5f : 0.1f), 0.2f, UI_ILIM_MAX);
            snprintf(cmd, sizeof(cmd), "ILIM %.2f", v);
            break;
    }
    if (v == cur) return;   // at the limit
    if (_postedValid && v == _postedVal) {   // sent before and not taken: refused
        _holdStop = true;
        return;
    }
    _postedVal = v;
    _postedValid = true;
    _post(cmd);
}

void StatusDisplay::_addZone(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t id) {
    if (_nZones >= sizeof(_zones) / sizeof(_zones[0])) return;
    _zones[_nZones++] = {x, y, w, h, id};
}

uint8_t StatusDisplay::_hit(int16_t x, int16_t y) const {
    for (uint8_t i = 0; i < _nZones; i++) {
        const Rect& r = _zones[i];
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return r.id;
    }
    return Z_NONE;
}

bool StatusDisplay::_isPressed(uint8_t id) const {
    return _down && !_moved && _pressZone == id;
}

// ---------------------------------------------------------------- drawing

void StatusDisplay::_draw(const StatusSnapshot& s, uint32_t now) {
    if (!_ready) return;
    const bool faulted = s.fault && strcmp(s.fault, "NONE") != 0;
    const bool portrait = s_canvas->width() < s_canvas->height();

    _nZones = 0;
    s_canvas->fillScreen(C_BG);
    _drawHeader(s, faulted, portrait);
    if (_page == 0)      _drawStatus(s, faulted, portrait, now);
    else if (_page == 1) _drawSettings(s, portrait);
    else                 _drawGraph(s, portrait);
    _drawBanner(s, faulted, now);
    s_canvas->flush();
}

// Tabs on the left, output state on the right (tap it to stop).
void StatusDisplay::_drawHeader(const StatusSnapshot& s, bool faulted, bool portrait) {
    Arduino_Canvas* g = s_canvas;
    const int16_t W = g->width();
    g->fillRect(0, 0, W, 26, C_PANEL);

    // Tabs start a little in from the edge, with a "|" line between them.
    // Portrait is 172 px wide, so "GRAPH" is shortened to fit next to the lamp.
    static const char* const kTabs[2][3] = {{"STATUS", "SET", "GRAPH"}, {"STAT", "SET", "GRAF"}};
    static const int16_t kTabW[2][3] = {{90, 54, 80}, {52, 40, 54}};
    const uint8_t o = portrait ? 1 : 0;
    int16_t x = portrait ? 2 : 8;
    for (uint8_t i = 0; i < 3; i++) {
        const int16_t w = kTabW[o][i];
        if (i > 0) g->drawFastVLine(x, 6, 15, C_LINE);
        text(F_BOLD, _page == i ? C_TEXT : C_DIM, x + w / 2, 18, kTabs[o][i], A_CENTER);
        if (_page == i) g->fillRect(x + 6, 23, w - 12, 3, C_ACCENT);
        _addZone(i == 0 ? 0 : x, 0, i == 0 ? x + w : w, 28, Z_TAB_STATUS + i);
        x += w;
    }

    const uint16_t col = faulted ? C_FAULT : (s.running ? C_RUN : C_OFF);
    const bool blink = s.recording && (millis() / 500) % 2 == 0;
    if (!portrait) {
        // short labels: "OUTPUT ON" (109 px) did not fit the pill
        const int16_t pw = 66;
        const int16_t px = W - pw - 4;
        g->fillRoundRect(px, 3, pw, 20, 10, col);
        if (_isPressed(Z_PILL)) g->drawRoundRect(px, 3, pw, 20, 10, C_TEXT);
        text(F_BOLD, C_TEXT, px + pw / 2, 18, faulted ? "FAULT" : (s.running ? "ON" : "OFF"), A_CENTER);
        if (s.running) _addZone(px - 8, 0, pw + 12, 28, Z_PILL);
        // recording: blinking red dot next to the state, on every page
        if (blink) g->fillCircle(px - 11, 13, 4, C_STOP);
        // BLE GUI connected: blue ring round the pill (as in portrait), so
        // the tabs keep their room
        if (s.bleConnected) {
            g->drawRoundRect(px - 2, 1, pw + 4, 24, 12, C_ACCENT);
            g->drawRoundRect(px - 3, 0, pw + 6, 26, 13, C_ACCENT);
        }
    } else {
        // no room for a label: a coloured lamp, white centre while recording
        const int16_t cx = W - 12;
        g->fillCircle(cx, 13, 8, col);
        if (_isPressed(Z_PILL)) g->drawCircle(cx, 13, 9, C_TEXT);
        if (blink) g->fillCircle(cx, 13, 3, C_TEXT);
        if (s.bleConnected) {   // BLE GUI connected: blue ring
            g->drawCircle(cx, 13, 10, C_ACCENT);
            g->drawCircle(cx, 13, 11, C_ACCENT);
        }
        if (s.running) _addZone(cx - 14, 0, 28, 28, Z_PILL);
    }
}

void StatusDisplay::_drawWave(const StatusSnapshot& s, int16_t x, int16_t y, int16_t w, int16_t h) {
    Arduino_Canvas* g = s_canvas;
    g->fillRoundRect(x, y, w, h, 6, C_PANEL);
    const int16_t mid = y + h / 2;
    const int16_t amp = h / 2 - 7;
    for (int16_t xx = x + 6; xx < x + w - 6; xx += 6) g->drawFastHLine(xx, mid, 3, C_LINE);

    const uint16_t cPos = s.running ? C_POS : C_DIM;
    const uint16_t cNeg = s.running ? C_NEG : C_DIM;
    const uint16_t cEdge = s.running ? C_TEXT : C_LINE;
    const int16_t x0 = x + 8, x1 = x + w - 8;
    const int16_t pw = (x1 - x0) / 2;   // two periods

    if (!s.spwm) {
        for (int k = 0; k < 2; k++) {
            const int16_t xs = x0 + k * pw;
            int16_t xt = xs + (int16_t)lroundf(pw * s.duty);
            if (xt < xs + 2) xt = xs + 2;
            if (xt > xs + pw - 2) xt = xs + pw - 2;
            const int16_t xe = xs + pw;
            if (k == 0) g->fillRect(xs, mid - amp, 2, amp, cEdge);
            else        g->fillRect(xs, mid - amp, 2, 2 * amp + 2, cEdge);
            g->fillRect(xs, mid - amp, xt - xs, 2, cPos);
            g->fillRect(xt, mid - amp, 2, 2 * amp + 2, cEdge);
            g->fillRect(xt, mid + amp, xe - xt, 2, cNeg);
        }
        g->fillRect(x0 + 2 * pw, mid, 2, amp + 2, cEdge);
    } else {
        const float m = s.running ? s.modActual : s.modTarget;
        const float a = amp * (m / 0.95f);
        int16_t prevY = mid;
        for (int16_t xx = x0; xx <= x1; xx++) {
            const float ph = (xx - x0) * (6.2831853f / pw);
            const int16_t yy = mid - (int16_t)lroundf(sinf(ph) * a);
            const uint16_t c = yy <= mid ? cPos : cNeg;
            const int16_t ya = yy < prevY ? yy : prevY;
            const int16_t yb = yy < prevY ? prevY : yy;
            g->drawFastVLine(xx, ya, yb - ya + 2, c);
            prevY = yy;
        }
    }
}

void StatusDisplay::_drawRunButton(const StatusSnapshot& s, bool faulted, int16_t x, int16_t y,
                                   int16_t w, int16_t h, uint32_t now) {
    Arduino_Canvas* g = s_canvas;
    const char* main;
    const char* sub;
    uint16_t col;
    // The header already shows ON/OFF, so a hint only when one is needed.
    if (faulted)           { col = C_FAULT; main = "CLEAR";  sub = "reset fault"; }
    else if (s.running)    { col = C_STOP;  main = "STOP";   sub = nullptr; }
    else if (_armed(now))  { col = C_ARM;   main = "START?"; sub = "tap again"; }
    else                   { col = C_RUN;   main = "START";  sub = nullptr; }

    g->fillRoundRect(x, y, w, h, 10, col);
    if (_isPressed(Z_RUN)) {
        g->drawRoundRect(x, y, w, h, 10, C_TEXT);
        g->drawRoundRect(x + 1, y + 1, w - 2, h - 2, 9, C_TEXT);
    }
    if (sub) {
        text(F_MID, C_TEXT, x + w / 2, y + h / 2 + 1, main, A_CENTER);
        text(F_SMALL, C_TEXT, x + w / 2, y + h - 9, sub, A_CENTER);
    } else {
        text(F_MID, C_TEXT, x + w / 2, y + h / 2 + 8, main, A_CENTER);
    }
    _addZone(x, y, w, h, Z_RUN);
}

void StatusDisplay::_drawRecButton(const StatusSnapshot& s, int16_t x, int16_t y, int16_t w,
                                   int16_t h, uint32_t now) {
    Arduino_Canvas* g = s_canvas;
    char buf[20];
    const int16_t cy = y + h / 2;
    if (s.recBusy) {
        g->fillRoundRect(x, y, w, h, 8, C_ARM);
        text(F_BOLD, C_TEXT, x + w / 2, cy + 6, "SD ...", A_CENTER);
    } else if (s.recording) {
        g->fillRoundRect(x, y, w, h, 8, C_FAULT);
        if ((now / 500) % 2 == 0) g->fillCircle(x + 14, cy, 6, C_TEXT);
        snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)(s.recSec / 60), (unsigned long)(s.recSec % 60));
        text(F_BOLD, C_TEXT, x + w / 2 + 8, cy + 6, buf, A_CENTER);
    } else {
        g->fillRoundRect(x, y, w, h, 8, C_PANEL);
        g->fillCircle(x + 14, cy, 6, C_STOP);
        text(F_BOLD, C_TEXT, x + w / 2 + 8, cy + 6, "REC", A_CENTER);
    }
    if (_isPressed(Z_REC)) g->drawRoundRect(x, y, w, h, 8, C_TEXT);
    _addZone(x, y, w, h, Z_REC);
}

// One reading in a card: dim label, big number, small unit.
// stacked: label above the number (landscape); else label left, number right.
static void drawReading(int16_t x, int16_t y, int16_t w, int16_t h, const char* label,
                        const char* num, const char* unit, uint16_t col, bool stacked) {
    s_canvas->fillRoundRect(x, y, w, h, 6, C_PANEL);
    const int16_t uw = textWidth(F_SMALL, unit);
    if (stacked) {
        text(F_SMALL, C_DIM, x + 8, y + 15, label);
        text(F_MID, col, x + 8, y + 38, num);
        text(F_SMALL, C_DIM, x + 8 + textWidth(F_MID, num) + 4, y + 38, unit);
    } else {
        const int16_t base = y + h / 2 + 8;
        text(F_SMALL, C_DIM, x + 10, base - 2, label);
        text(F_SMALL, C_DIM, x + w - 10, base, unit, A_RIGHT);
        text(F_MID, col, x + w - 10 - uw - 5, base, num, A_RIGHT);
    }
}

// Only what is needed at a glance: mode, frequency, the wave, VIN and I RMS,
// and the two buttons. VA/VB, Ipk, Iavg, DT and ILIM are on the GRAPH and
// SET pages, in the CSV log and in the serial/BLE telemetry.
void StatusDisplay::_drawStatus(const StatusSnapshot& s, bool faulted, bool portrait, uint32_t now) {
    Arduino_Canvas* g = s_canvas;
    char buf[40], a[20], b[20];
    const int16_t W = g->width();

    // mode chip + output frequency (a short chip, so the frequency always fits)
    const char* mode = s.spwm ? "SPWM" : "SQ";
    const int16_t cw = textWidth(F_BOLD, mode) + 14;
    g->fillRoundRect(6, 32, cw, 20, 5, C_SEL);
    text(F_BOLD, C_TEXT, 6 + cw / 2, 47, mode, A_CENTER);
    fmtFreq(buf, sizeof(buf), s.spwm ? s.spwmHz : s.sqHz);
    if (portrait) {
        const GFXfont* ff = 6 + cw + 6 + textWidth(F_MID, buf) <= W - 6 ? F_MID : F_BOLD;
        text(ff, C_TEXT, W - 6, ff == F_MID ? 50 : 47, buf, A_RIGHT);
    }
    else          text(F_MID, C_TEXT, 6 + cw + 10, 50, buf);

    const int16_t ww = portrait ? W - 12 : 200;
    const int16_t wh = portrait ? 44 : 40;
    _drawWave(s, 6, 58, ww, wh);

    // what the wave means: +V time left, -V time right (second line if they
    // would touch, which only happens on the narrow portrait screen)
    const int16_t ty = 58 + wh + 17;
    if (!s.spwm) {
        fmtTime(a, sizeof(a), s.tonUs);
        fmtTime(b, sizeof(b), s.toffUs);
        snprintf(buf, sizeof(buf), "+%s", a);
        text(F_SMALL, C_POS, 6, ty, buf);
        const int16_t wa = textWidth(F_SMALL, buf);
        snprintf(buf, sizeof(buf), "-%s", b);
        const bool wrap = wa + textWidth(F_SMALL, buf) + 10 > ww;
        text(F_SMALL, C_NEG, 6 + ww, wrap ? ty + 16 : ty, buf, A_RIGHT);
    } else {
        snprintf(buf, sizeof(buf), "M %.2f", s.running ? s.modActual : s.modTarget);
        text(F_SMALL, C_POS, 6, ty, buf);
        snprintf(buf, sizeof(buf), "FC %.0f kHz", s.carrierHz / 1000.0f);
        text(F_SMALL, C_NEG, 6 + ww, ty, buf, A_RIGHT);
    }

    char vin[12], irms[12];
    snprintf(vin, sizeof(vin), "%.2f", s.vin);
    snprintf(irms, sizeof(irms), "%.3f", s.iRms);
    if (!portrait) {
        // 320 x 172: wave and readings on the left, the buttons on the right
        drawReading(6, 124, 97, 44, "VIN", vin, "V", C_POS, true);
        drawReading(109, 124, 97, 44, "I RMS", irms, "A", C_NEG, true);
        _drawRunButton(s, faulted, 214, 32, 102, 84, now);
        _drawRecButton(s, 214, 124, 102, 44, now);
    } else {
        // 172 x 320
        drawReading(6, 142, ww, 34, "VIN", vin, "V", C_POS, false);
        drawReading(6, 182, ww, 34, "I RMS", irms, "A", C_NEG, false);
        _drawRecButton(s, 6, 224, ww, 30, now);
        _drawRunButton(s, faulted, 6, 260, ww, 56, now);
    }
}

void StatusDisplay::_drawStepButton(bool plus, const StatusSnapshot& s, int16_t x, int16_t y,
                                    int16_t w, int16_t h) {
    Arduino_Canvas* g = s_canvas;
    const uint8_t id = plus ? Z_PLUS : Z_MINUS;
    const Param p = _rowParam(s.spwm, _selRow);
    const bool modeRow = p == P_MODE;
    const bool disabled = modeRow && s.running;
    const bool current = modeRow && (plus == s.spwm);   // the mode already in use

    uint16_t col = disabled ? C_PANEL : (current ? C_ACCENT : C_SEL);
    if (_isPressed(id) && !disabled) col = C_ACCENT;
    g->fillRoundRect(x, y, w, h, 10, col);
    const uint16_t fg = disabled ? C_LINE : C_TEXT;
    const int16_t cx = x + w / 2, cy = y + h / 2;
    if (modeRow) {
        text(F_MID, fg, cx, cy + 8, plus ? "SPWM" : "SQ", A_CENTER);
    } else {
        g->fillRect(cx - 14, cy - 3, 28, 6, fg);
        if (plus) g->fillRect(cx - 3, cy - 14, 6, 28, fg);
    }
    _addZone(x, y, w, h, id);
}

void StatusDisplay::_drawSettings(const StatusSnapshot& s, bool portrait) {
    Arduino_Canvas* g = s_canvas;
    char buf[24];
    const int16_t W = g->width();
    const int16_t listW = portrait ? W : 218;
    const int16_t rowH = portrait ? 24 : 20;
    const int16_t base = portrait ? 17 : 15;

    for (uint8_t i = 0; i < SET_ROWS; i++) {
        const Param p = _rowParam(s.spwm, i);
        const int16_t y = 28 + i * rowH;
        const bool sel = i == _selRow;
        if (sel) g->fillRoundRect(2, y + 1, listW - 4, rowH - 2, 5, C_SEL);
        else if (_isPressed(Z_ROW0 + i)) g->fillRoundRect(2, y + 1, listW - 4, rowH - 2, 5, C_PANEL);
        fmtParam(buf, sizeof(buf), s, p);
        const char* label = paramName(p);
        if (8 + textWidth(F_SMALL, label) + 8 + textWidth(F_BOLD, buf) > listW - 8) label = paramShort(p);
        text(F_SMALL, sel ? C_TEXT : C_DIM, 8, y + base, label);
        text(F_BOLD, C_TEXT, listW - 8, y + base, buf, A_RIGHT);
        _addZone(0, y, listW, rowH, Z_ROW0 + i);
    }

    const Param p = _rowParam(s.spwm, _selRow);
    if (!portrait) {
        _drawStepButton(true, s, 224, 30, 92, 68);
        _drawStepButton(false, s, 224, 102, 92, 68);
    } else {
        // the selected setting, big, above the buttons
        g->drawFastHLine(6, 199, W - 12, C_LINE);
        text(F_SMALL, C_DIM, 6, 218, paramName(p));
        fmtParam(buf, sizeof(buf), s, p);
        text(F_MID, C_TEXT, W / 2, 246, buf, A_CENTER);
        _drawStepButton(false, s, 4, 256, 80, 60);
        _drawStepButton(true, s, 88, 256, 80, 60);
    }
}

// One line over the top of the body: a recent error, else an active fault.
void StatusDisplay::_drawBanner(const StatusSnapshot& s, bool faulted, uint32_t now) {
    const char* msg = nullptr;
    char buf[48];
    if (_localMsg[0] && now - _localMsgMs < MSG_SHOW_MS) {
        msg = _localMsg;
    } else if (s.msg[0] && now - s.msgMs < MSG_SHOW_MS) {
        msg = s.msg;
    } else if (faulted && _page == 0) {
        snprintf(buf, sizeof(buf), "FAULT: %s", s.fault);
        msg = buf;
    }
    if (!msg) return;
    const int16_t W = s_canvas->width();
    const GFXfont* f = textWidth(F_BOLD, msg) <= W - 8 ? F_BOLD : F_SMALL;
    if (textWidth(f, msg) <= W - 8) {
        s_canvas->fillRect(0, 27, W, 24, C_FAULT);
        text(f, C_TEXT, W / 2, 44, msg, A_CENTER);
        return;
    }
    // Too wide (portrait): two lines, split at the space nearest the middle.
    char l1[48], l2[48];
    strncpy(l1, msg, sizeof(l1) - 1);
    l1[sizeof(l1) - 1] = '\0';
    const int len = (int)strlen(l1);
    int cut = -1;
    for (int i = 0; i < len; i++) {
        if (l1[i] == ' ' && (cut < 0 || abs(i - len / 2) < abs(cut - len / 2))) cut = i;
    }
    l2[0] = '\0';
    if (cut > 0) {
        strncpy(l2, l1 + cut + 1, sizeof(l2) - 1);
        l2[sizeof(l2) - 1] = '\0';
        l1[cut] = '\0';
    }
    s_canvas->fillRect(0, 27, W, 40, C_FAULT);
    text(F_SMALL, C_TEXT, W / 2, 43, l1, A_CENTER);
    text(F_SMALL, C_TEXT, W / 2, 61, l2, A_CENTER);
}

// ---------------------------------------------------------------- graph

void StatusDisplay::_pushSample(const StatusSnapshot& s) {
    _gVin[_gHead] = s.vin;
    _gIrms[_gHead] = s.iRms;
    _gIpk[_gHead] = s.iPk;
    _gOn[_gHead] = s.running ? 1 : 0;
    _gHead = (_gHead + 1) % GRAPH_LEN;
    if (_gCount < GRAPH_LEN) _gCount++;
}

// 1, 2 or 5 x 10^n, at least 10 % above v
static float niceScale(float v, float minFs) {
    v = fmaxf(v, minFs) * 1.1f;
    const float e = powf(10.0f, floorf(log10f(v)));
    const float m = v / e;
    return (m <= 1.0f ? 1.0f : m <= 2.0f ? 2.0f : m <= 5.0f ? 5.0f : 10.0f) * e;
}

static void fmtScale(char* o, size_t n, float v) {
    if (v >= 10.0f)     snprintf(o, n, "%.0f", v);
    else if (v >= 1.0f) snprintf(o, n, "%.1f", v);
    else                snprintf(o, n, "%.2f", v);
}

// Trend of a (and b, drawn first and dimmer) over the selected span, newest
// at the right edge. Autoscaled from 0, 1-2-5 full scale, grid at 50 %.
void StatusDisplay::_drawChart(int16_t x, int16_t y, int16_t w, int16_t h, const float* a, uint16_t colA,
                               const float* b, uint16_t colB, float minFs, bool showRun) {
    Arduino_Canvas* g = s_canvas;
    const int spanN = kSpanSec[_span] * GRAPH_PER_S;
    const int n = _gCount < spanN ? _gCount : spanN;
    const int first = (_gHead - n + GRAPH_LEN) % GRAPH_LEN;

    float vmax = 0.0f;
    for (int k = 0; k < n; k++) {
        const int i = (first + k) % GRAPH_LEN;
        vmax = fmaxf(vmax, a[i]);
        if (b) vmax = fmaxf(vmax, b[i]);
    }
    const float fs = niceScale(vmax, minFs);

    // frame, grid and scale labels (built-in 6x8 font in the left margin)
    g->fillRect(x, y, w, h, C_BG);
    g->drawFastHLine(x, y, w, C_GRID);
    for (int16_t xx = x; xx < x + w; xx += 4) g->drawPixel(xx, y + h / 2, C_LINE);
    g->drawFastHLine(x, y + h - 1, w, C_LINE);
    for (int q = 1; q < 6; q++) g->drawFastVLine(x + w * q / 6, y, h, C_GRID);
    char buf[12];
    g->setFont((const GFXfont*)nullptr);
    g->setTextSize(1);
    g->setTextColor(C_DIM);
    fmtScale(buf, sizeof(buf), fs);
    g->setCursor(x - 3 - 6 * (int16_t)strlen(buf), y);
    g->print(buf);
    fmtScale(buf, sizeof(buf), fs / 2);
    g->setCursor(x - 3 - 6 * (int16_t)strlen(buf), y + h / 2 - 4);
    g->print(buf);
    g->setCursor(x - 9, y + h - 8);
    g->print("0");
    if (n < 2) return;

    auto px = [&](int k) -> int16_t { return x + w - 1 - (int16_t)((long)(n - 1 - k) * (w - 1) / (spanN - 1)); };
    auto py = [&](float v) -> int16_t {
        int16_t yy = y + h - 1 - (int16_t)lroundf(v / fs * (h - 1));
        return yy < y ? y : (yy > y + h - 1 ? y + h - 1 : yy);
    };

    if (showRun) {   // green strip where the output was on
        for (int k = 0; k < n; k++) {
            if (!_gOn[(first + k) % GRAPH_LEN]) continue;
            const int16_t x0 = px(k);
            const int16_t x1 = k + 1 < n ? px(k + 1) : x0 + 1;
            g->fillRect(x0, y + h - 3, x1 - x0 > 0 ? x1 - x0 : 1, 3, C_RUN);
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        const float* v = pass == 0 ? b : a;
        if (!v) continue;
        const uint16_t c = pass == 0 ? colB : colA;
        int16_t lx = px(0), ly = py(v[first]);
        for (int k = 1; k < n; k++) {
            const int16_t nx = px(k), ny = py(v[(first + k) % GRAPH_LEN]);
            g->drawLine(lx, ly, nx, ny, c);
            if (pass == 1) g->drawLine(lx, ly - 1, nx, ny - 1, c);   // 2 px for the main trace
            lx = nx; ly = ny;
        }
    }
}

void StatusDisplay::_drawGraph(const StatusSnapshot& s, bool portrait) {
    char buf[24];
    const int16_t W = s_canvas->width();
    const int16_t L = 30;                      // left margin for the scale
    const int16_t cw = W - L - 4;
    const int16_t ch = portrait ? 110 : 48;
    const int16_t y1 = portrait ? 34 : 32;     // first title baseline
    const int16_t y2 = portrait ? 184 : 104;   // second title baseline

    // voltage
    snprintf(buf, sizeof(buf), "VIN %.2f V", s.vin);
    text(F_BOLD, C_POS, 4, y1 + 12, buf);
    snprintf(buf, sizeof(buf), "%u s", kSpanSec[_span]);
    text(F_SMALL, C_DIM, W - 4, y1 + 12, buf, A_RIGHT);
    _drawChart(L, y1 + 18, cw, ch, _gVin, C_POS, nullptr, 0, 1.0f, false);

    // current
    snprintf(buf, sizeof(buf), "I %.3f A", s.iRms);
    text(F_BOLD, C_NEG, 4, y2 + 12, buf);
    snprintf(buf, sizeof(buf), "pk %.2f", s.iPk);
    text(F_SMALL, RGB565(110, 160, 200), W - 4, y2 + 12, buf, A_RIGHT);
    _drawChart(L, y2 + 18, cw, ch, _gIrms, C_NEG, _gIpk, C_NEG2, 0.1f, true);

    // tap a chart to change the time span
    _addZone(0, y1, W, (y2 + 18 + ch) - y1, Z_GRAPH);
}
