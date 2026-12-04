#pragma once

#include <Arduino.h>

// LED_STAT on the DC-AC PCB: J4.11 -> R17 -> D2 -> GND, active high.
// (D3 is the 3V3 power LED, not under firmware control.)
#define LED_STAT_PIN 7

enum class LedPattern : uint8_t {
    Off,
    Idle,     // short blink every second
    Running,  // solid on
    Fault     // fast blink
};

class StatusLed {
public:
    void begin(int pin = LED_STAT_PIN) {
        _pin = pin;
        pinMode(_pin, OUTPUT);
        digitalWrite(_pin, LOW);
    }

    void set(LedPattern p) { _pattern = p; }

    void update() {
        const uint32_t t = millis();
        bool on = false;
        switch (_pattern) {
            case LedPattern::Off:     on = false; break;
            case LedPattern::Idle:    on = (t % 1000) < 60; break;
            case LedPattern::Running: on = true; break;
            case LedPattern::Fault:   on = (t % 200) < 100; break;
        }
        if (on != _on) {
            _on = on;
            digitalWrite(_pin, on ? HIGH : LOW);
        }
    }

private:
    int _pin = LED_STAT_PIN;
    LedPattern _pattern = LedPattern::Idle;
    bool _on = false;
};
