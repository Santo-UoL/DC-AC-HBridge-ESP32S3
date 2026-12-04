#include "StatusDisplay.h"
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <Wire.h>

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

// Colours
static const uint16_t C_BG     = RGB565(0, 0, 0);
static const uint16_t C_TEXT   = RGB565(235, 235, 235);
static const uint16_t C_DIM    = RGB565(130, 130, 130);
static const uint16_t C_RUN    = RGB565(0, 150, 70);
static const uint16_t C_OFF    = RGB565(70, 70, 80);
static const uint16_t C_FAULT  = RGB565(200, 30, 30);
static const uint16_t C_VOLT   = RGB565(255, 200, 60);
static const uint16_t C_AMP    = RGB565(80, 200, 255);

static const char* kPrefsNs  = "ui";
static const char* kPrefsRot = "rot";

bool StatusDisplay::begin() {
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

    Preferences prefs;
    uint8_t rot = LCD_DEFAULT_ROTATION;
    if (prefs.begin(kPrefsNs, true)) {
        rot = prefs.getUChar(kPrefsRot, LCD_DEFAULT_ROTATION) & 3;
        prefs.end();
    }
    _applyRotation(rot);

    // Touch: reset, then poll on the INT flag from the display task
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

    return xTaskCreatePinnedToCore(_taskEntry, "lcd", 4096, this, 1, nullptr, LCD_TASK_CORE) == pdPASS;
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

void StatusDisplay::setRotation(uint8_t r) {
    _requestedRotation = (int8_t)(r & 3);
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
    TickType_t last = xTaskGetTickCount();
    uint32_t lastDrawMs = 0;
    bool dirty = true;

    for (;;) {
        const uint32_t now = millis();

        const int8_t req = self->_requestedRotation;
        if (req >= 0) {
            self->_requestedRotation = -1;
            self->_applyRotation((uint8_t)req);
            self->_saveRotation = true;
            dirty = true;
        }

        const uint8_t before = self->_rotation;
        self->_pollTouch(now);
        if (self->_rotation != before) dirty = true;

        StatusSnapshot s;
        portENTER_CRITICAL(&self->_mux);
        s = self->_shared;
        portEXIT_CRITICAL(&self->_mux);

        if (dirty || now - lastDrawMs >= LCD_REFRESH_MS) {
            self->_draw(s);
            lastDrawMs = now;
            dirty = false;
        }

        // An NVS write stalls the flash cache, which would delay the SPWM
        // interrupt, so the new orientation is only stored with the bridge off.
        if (self->_saveRotation && !s.running) {
            Preferences prefs;
            if (prefs.begin(kPrefsNs, false)) {
                prefs.putUChar(kPrefsRot, self->_rotation);
                prefs.end();
            }
            self->_saveRotation = false;
        }

        vTaskDelayUntil(&last, pdMS_TO_TICKS(LCD_TICK_MS));
    }
}

// Reads the first touch point, in panel coordinates (native portrait,
// same frame as the canvas at rotation 0).
bool StatusDisplay::_readTouch(int16_t& px, int16_t& py, uint8_t& count) {
    uint8_t d[14] = {0};
    Wire.beginTransmission(TP_I2C_ADDR);
    Wire.write(0x01);
    if (Wire.endTransmission() != 0) return false;
    if (Wire.requestFrom((uint8_t)TP_I2C_ADDR, (uint8_t)sizeof(d)) != sizeof(d)) return false;
    Wire.readBytes(d, sizeof(d));

    count = d[1];
    if (count == 0 || count > 5) { count = 0; return true; }
    const int16_t rx = (int16_t)(((d[2] & 0x0F) << 8) | d[3]);
    const int16_t ry = (int16_t)(((d[4] & 0x0F) << 8) | d[5]);
    px = (LCD_PANEL_W - 1) - rx;   // the touch X axis runs opposite to the panel
    py = ry;
    return true;
}

void StatusDisplay::_pollTouch(uint32_t now) {
    if (!_touchOk) return;

    if (s_tpInt) {
        s_tpInt = false;
        int16_t x = 0, y = 0;
        uint8_t n = 0;
        if (_readTouch(x, y, n)) {
            if (n > 0) {
                if (!_down) {
                    _down = true;
                    _startX = x; _startY = y;
                    _downMs = now;
                }
                _lastX = x; _lastY = y;
                _seenMs = now;
            } else if (_down) {
                _down = false;
                if (_seenMs - _downMs <= SWIPE_MAX_MS) _onSwipe(_lastX - _startX, _lastY - _startY);
            }
        }
    }

    if (_down && now - _seenMs > TOUCH_RELEASE_MS) {
        _down = false;
        if (_seenMs - _downMs <= SWIPE_MAX_MS) _onSwipe(_lastX - _startX, _lastY - _startY);
    }
}

// dpx/dpy are in panel coordinates; turn them into what the viewer sees with
// the current rotation (same mapping as Arduino_Canvas), then act on a
// mostly horizontal swipe: right = a quarter turn one way, left = back.
void StatusDisplay::_onSwipe(int16_t dpx, int16_t dpy) {
    int16_t dx, dy;
    switch (_rotation) {
        case 1:  dx = dpy;  dy = -dpx; break;
        case 2:  dx = -dpx; dy = -dpy; break;
        case 3:  dx = -dpy; dy = dpx;  break;
        default: dx = dpx;  dy = dpy;  break;
    }
    if (abs(dx) < SWIPE_MIN_PX || abs(dx) < 2 * abs(dy)) return;

    const bool right = dx > 0;
    _applyRotation(right ? (_rotation + 1) & 3 : (_rotation + 3) & 3);
    _saveRotation = true;
    _swipe = right ? SwipeEvent::Right : SwipeEvent::Left;
}

static void fmtFreq(char* out, size_t n, float hz) {
    if (hz >= 1000.0f) snprintf(out, n, "%.2fkHz", hz / 1000.0f);
    else               snprintf(out, n, "%.1fHz", hz);
}

void StatusDisplay::_draw(const StatusSnapshot& s) {
    if (!_ready) return;
    const bool faulted = s.fault && strcmp(s.fault, "NONE") != 0;
    const uint16_t barColor = faulted ? C_FAULT : (s.running ? C_RUN : C_OFF);

    s_canvas->fillScreen(C_BG);
    if (s_canvas->width() > s_canvas->height()) _drawLandscape(s, faulted, barColor);
    else                                        _drawPortrait(s, faulted, barColor);
    s_canvas->flush();
}

// 320 x 172
void StatusDisplay::_drawLandscape(const StatusSnapshot& s, bool faulted, uint16_t barColor) {
    Arduino_Canvas* g = s_canvas;
    const int16_t W = g->width();
    char buf[40], f[16];

    // header: state on the left, mode and frequency on the right
    g->fillRect(0, 0, W, 28, barColor);
    g->setTextSize(2);
    g->setTextColor(C_TEXT);
    g->setCursor(8, 6);
    g->print(faulted ? "FAULT" : (s.running ? "RUN" : "OFF"));
    fmtFreq(f, sizeof(f), s.freqHz);
    snprintf(buf, sizeof(buf), "%s %s", s.spwm ? "SPWM" : "SQ", f);
    g->setCursor(W - 8 - (int16_t)strlen(buf) * 12, 6);
    g->print(buf);

    // big readings
    g->setTextSize(1);
    g->setTextColor(C_DIM);
    g->setCursor(8, 36);
    g->print("VIN");
    g->setCursor(W / 2 + 8, 36);
    g->print("I RMS");

    g->setTextSize(3);
    g->setTextColor(C_VOLT);
    g->setCursor(8, 48);
    snprintf(buf, sizeof(buf), "%.2fV", s.vin);
    g->print(buf);
    g->setTextColor(C_AMP);
    g->setCursor(W / 2 + 8, 48);
    snprintf(buf, sizeof(buf), "%.3fA", s.iRms);
    g->print(buf);

    // detail rows
    g->setTextSize(2);
    g->setTextColor(C_TEXT);
    g->setCursor(8, 80);
    snprintf(buf, sizeof(buf), "VA %.2f  VB %.2f", s.va, s.vb);
    g->print(buf);
    g->setCursor(8, 100);
    snprintf(buf, sizeof(buf), "IPK %.2fA IAV %.2fA", s.iPk, s.iAvg);
    g->print(buf);
    g->setCursor(8, 120);
    if (s.spwm) snprintf(buf, sizeof(buf), "M %.2f/%.2f FC %.1fk", s.modActual, s.modTarget, s.carrierHz / 1000.0f);
    else        snprintf(buf, sizeof(buf), "Square 50%% duty");
    g->print(buf);
    g->setCursor(8, 140);
    snprintf(buf, sizeof(buf), "DT %luns ILIM %.1fA", (unsigned long)s.deadTimeNs, s.ilimA);
    g->print(buf);

    // footer
    g->setTextSize(1);
    g->setCursor(8, 162);
    if (faulted) {
        g->setTextColor(C_FAULT);
        snprintf(buf, sizeof(buf), "FAULT: %s  (send CLR)", s.fault);
    } else {
        g->setTextColor(C_DIM);
        snprintf(buf, sizeof(buf), "VMAX %.1fV   swipe <> to rotate", s.vmaxV);
    }
    g->print(buf);
}

// 172 x 320
void StatusDisplay::_drawPortrait(const StatusSnapshot& s, bool faulted, uint16_t barColor) {
    Arduino_Canvas* g = s_canvas;
    const int16_t W = g->width();
    char buf[32], f[16];

    g->fillRect(0, 0, W, 28, barColor);
    g->setTextSize(2);
    g->setTextColor(C_TEXT);
    g->setCursor(8, 6);
    g->print(faulted ? "FAULT" : (s.running ? "RUN" : "OFF"));

    fmtFreq(f, sizeof(f), s.freqHz);
    snprintf(buf, sizeof(buf), "%s %s", s.spwm ? "SPWM" : "SQ", f);
    g->setCursor(8, 36);
    g->print(buf);

    g->setTextSize(1);
    g->setTextColor(C_DIM);
    g->setCursor(8, 60);
    g->print("VIN");
    g->setCursor(8, 100);
    g->print("I RMS");

    g->setTextSize(3);
    g->setTextColor(C_VOLT);
    g->setCursor(8, 70);
    snprintf(buf, sizeof(buf), "%.2fV", s.vin);
    g->print(buf);
    g->setTextColor(C_AMP);
    g->setCursor(8, 110);
    snprintf(buf, sizeof(buf), "%.3fA", s.iRms);
    g->print(buf);

    g->setTextSize(2);
    g->setTextColor(C_TEXT);
    int16_t y = 144;
    auto row = [&](const char* text) {
        g->setCursor(8, y);
        g->print(text);
        y += 20;
    };
    snprintf(buf, sizeof(buf), "VA  %.2f", s.va);  row(buf);
    snprintf(buf, sizeof(buf), "VB  %.2f", s.vb);  row(buf);
    snprintf(buf, sizeof(buf), "IPK %.2fA", s.iPk); row(buf);
    snprintf(buf, sizeof(buf), "IAV %.2fA", s.iAvg); row(buf);
    if (s.spwm) {
        snprintf(buf, sizeof(buf), "M %.2f/%.2f", s.modActual, s.modTarget); row(buf);
        snprintf(buf, sizeof(buf), "FC %.1fk", s.carrierHz / 1000.0f);         row(buf);
    } else {
        row("Square 50%");
        row("");
    }
    snprintf(buf, sizeof(buf), "DT %luns", (unsigned long)s.deadTimeNs); row(buf);
    snprintf(buf, sizeof(buf), "ILIM %.1fA", s.ilimA);                    row(buf);

    g->setTextSize(1);
    g->setCursor(8, 308);
    if (faulted) {
        g->setTextColor(C_FAULT);
        snprintf(buf, sizeof(buf), "FAULT: %s", s.fault);
    } else {
        g->setTextColor(C_DIM);
        snprintf(buf, sizeof(buf), "VMAX %.1fV  swipe <>", s.vmaxV);
    }
    g->print(buf);
}
