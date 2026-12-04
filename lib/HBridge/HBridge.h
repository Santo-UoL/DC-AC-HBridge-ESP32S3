#pragma once

#include <Arduino.h>
#include "driver/mcpwm_prelude.h"

// Full-bridge (two half-bridges) driven by one MCPWM timer with hardware
// dead time. Pin map from the "DC-AC HBridge ESP32S3" PCB, header J3 of the
// Waveshare ESP32-S3-Touch-LCD-1.47. U1 (TC4427) drives leg A / Q1,
// U2 drives leg B / Q2. R9-R12 pull the driver inputs low when the pins float.
#define HB_PIN_HA 3   // J3.8  net HA -> U1 INA -> Q1 high side
#define HB_PIN_LA 4   // J3.9  net LA -> U1 INB -> Q1 low side
#define HB_PIN_HB 1   // J3.6  net HB -> U2 INA -> Q2 high side
#define HB_PIN_LB 2   // J3.7  net LB -> U2 INB -> Q2 low side

#define HB_DEFAULT_DEADTIME_NS   300     // same as the LTspice model
#define HB_DEFAULT_SQ_FREQ_HZ    20000.0f
#define HB_DEFAULT_SQ_DUTY       0.50f   // Ton / (Ton + Toff)
#define HB_DEFAULT_SPWM_FOUT_HZ  50.0f
#define HB_DEFAULT_SPWM_FC_HZ    20000
#define HB_DEFAULT_MOD           0.80f
#define HB_DEFAULT_RAMP_PER_S    0.50f   // modulation index per second

#define HB_MAX_MOD          0.95f
#define HB_DT_MIN_NS        50
#define HB_DT_MAX_NS        5000
#define HB_SQ_MIN_HZ        5.0f
#define HB_SQ_MAX_HZ        100000.0f
#define HB_SQ_MIN_DUTY      0.01f
#define HB_SQ_MAX_DUTY      0.99f
#define HB_SQ_MIN_PULSE_US  1.0f      // and never below 2 x dead time
#define HB_FC_MIN_HZ        2000
#define HB_FC_MAX_HZ        50000
#define HB_FOUT_MIN_HZ      0.1f
#define HB_FOUT_MAX_HZ      1000.0f

enum class HBMode : uint8_t {
    Square,  // AC square: +VIN for Ton (leg A high), -VIN for Toff (leg B high)
    Spwm     // unipolar sine PWM, centre-aligned, A = 0.5+m/2 sin, B = 0.5-m/2 sin
};

class HBridge {
public:
    bool begin(int pinHA = HB_PIN_HA, int pinLA = HB_PIN_LA,
               int pinHB = HB_PIN_HB, int pinLB = HB_PIN_LB);

    bool start();   // builds the MCPWM setup and starts switching
    void stop();    // low sides on briefly, then every gate off
    void update();  // ramps the SPWM modulation index; call every loop()

    // Setters return false if the value is out of range. Square F/Ton/Toff/
    // duty and the SPWM output frequency and index change on the fly (a
    // square period too long for the running timer restarts it). Mode,
    // carrier and dead time restart the bridge.
    bool setMode(HBMode mode);
    bool setFrequency(float hz);      // Square: output freq (keeps duty). SPWM: fundamental
    bool setSquare(float hz, float duty);
    bool setDuty(float duty);                       // Square, 0.01..0.99
    bool setSquareTiming(float tonUs, float toffUs);
    bool setCarrier(uint32_t hz);     // SPWM carrier
    bool setDeadTimeNs(uint32_t ns);
    bool setModulation(float m);      // SPWM target index, 0..HB_MAX_MOD
    bool setRampPerSec(float perSec);

    bool        isRunning() const      { return _running; }
    HBMode      getMode() const        { return _mode; }
    const char* getModeName() const    { return _mode == HBMode::Spwm ? "SPWM" : "SQ"; }
    float       getFrequency() const   { return _mode == HBMode::Spwm ? _foutHz : _sqHz; }
    uint32_t    getCarrier() const     { return _fcHz; }
    float       getSquareHz() const    { return _sqHz; }
    float       getSpwmHz() const      { return _foutHz; }
    float       getDuty() const        { return _sqDuty; }
    float       getTonUs() const       { return 1e6f / _sqHz * _sqDuty; }
    float       getToffUs() const      { return 1e6f / _sqHz * (1.0f - _sqDuty); }
    uint32_t    getDeadTimeNs() const  { return _dtNs; }
    uint32_t    getDeadTimeTicks() const { return _dtTicks; }
    // dead time actually applied while running (rounded up to whole ticks)
    uint32_t    getDeadTimeActualNs() const {
        return _resHz ? (uint32_t)((uint64_t)_dtTicks * 1000000000ULL / _resHz) : _dtNs;
    }
    float       getModTarget() const   { return _modTarget; }
    float       getModActual() const   { return _modActual; }
    float       getRampPerSec() const  { return _rampPerS; }
    uint32_t    getResolutionHz() const { return _resHz; }
    uint32_t    getPeriodTicks() const { return _periodTicks; }
    const char* lastError() const      { return _err; }

private:
    bool _build();
    void _teardown();
    void _parkPins();
    bool _restartIfRunning();
    void _updatePhaseStep();
    float    _sqMinPulseUs(uint32_t dtNs) const;
    bool     _sqValid(float hz, float duty, uint32_t dtNs) const;
    static bool _spwmDtValid(uint32_t fcHz, uint32_t dtNs);
    uint32_t _sqCompare(uint32_t periodTicks) const;
    static bool _onEmpty(mcpwm_timer_handle_t timer,
                         const mcpwm_timer_event_data_t* edata, void* ctx);

    int _pinH[2] = {HB_PIN_HA, HB_PIN_HB};
    int _pinL[2] = {HB_PIN_LA, HB_PIN_LB};

    HBMode   _mode = HBMode::Square;
    float    _sqHz = HB_DEFAULT_SQ_FREQ_HZ;
    float    _sqDuty = HB_DEFAULT_SQ_DUTY;
    float    _foutHz = HB_DEFAULT_SPWM_FOUT_HZ;
    uint32_t _fcHz = HB_DEFAULT_SPWM_FC_HZ;
    uint32_t _dtNs = HB_DEFAULT_DEADTIME_NS;
    float    _modTarget = HB_DEFAULT_MOD;
    float    _modActual = 0.0f;
    float    _rampPerS = HB_DEFAULT_RAMP_PER_S;
    uint32_t _lastRampUs = 0;

    bool     _running = false;
    bool     _timerEnabled = false;
    uint32_t _resHz = 0;
    uint32_t _periodTicks = 0;
    uint32_t _dtTicks = 0;
    const char* _err = "";

    mcpwm_timer_handle_t _timer = nullptr;
    mcpwm_oper_handle_t  _oper[2] = {nullptr, nullptr};
    mcpwm_cmpr_handle_t  _cmp[2] = {nullptr, nullptr};
    mcpwm_gen_handle_t   _genH[2] = {nullptr, nullptr};
    mcpwm_gen_handle_t   _genL[2] = {nullptr, nullptr};

    // Shared with the timer ISR (integer only: no FPU in ISRs on Xtensa)
    volatile bool     _isrActive = false;
    volatile uint32_t _phase = 0;
    volatile uint32_t _phaseStep = 0;
    volatile int32_t  _modQ15 = 0;
    int32_t _halfPeak = 0;   // compare value for 50% duty
    int32_t _cmpMin = 0;
    int32_t _cmpMax = 0;
};
