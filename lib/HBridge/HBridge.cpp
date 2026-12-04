#include "HBridge.h"
#include <math.h>

// Sine table in RAM (Q15), indexed by the top bits of a 32-bit phase accumulator
#define SINE_BITS 10
#define SINE_LEN  (1u << SINE_BITS)
static int16_t s_sine[SINE_LEN];
static bool s_sineReady = false;

// Timer resolutions tried from fine to coarse until the period fits the
// 16-bit counter (MCPWM clock is 160 MHz on the ESP32-S3).
static const uint32_t kResolutions[] = {
    80000000, 40000000, 20000000, 10000000, 5000000,
    2000000, 1000000, 500000, 250000, 100000
};

#define HB_TRY(expr, msg)          \
    do {                           \
        if ((expr) != ESP_OK) {    \
            _err = (msg);          \
            _teardown();           \
            return false;          \
        }                          \
    } while (0)

bool HBridge::begin(int pinHA, int pinLA, int pinHB, int pinLB) {
    _pinH[0] = pinHA; _pinL[0] = pinLA;
    _pinH[1] = pinHB; _pinL[1] = pinLB;
    _parkPins();

    if (!s_sineReady) {
        for (uint32_t i = 0; i < SINE_LEN; i++) {
            s_sine[i] = (int16_t)lroundf(32767.0f * sinf(2.0f * PI * i / SINE_LEN));
        }
        s_sineReady = true;
    }
    return true;
}

void HBridge::_parkPins() {
    for (int i = 0; i < 2; i++) {
        pinMode(_pinH[i], OUTPUT); digitalWrite(_pinH[i], LOW);
        pinMode(_pinL[i], OUTPUT); digitalWrite(_pinL[i], LOW);
    }
}

bool HBridge::start() {
    if (_running) return true;
    _err = "";
    _modActual = 0.0f;
    _modQ15 = 0;
    _phase = 0;
    if (!_build()) {
        _parkPins();
        return false;
    }
    _running = true;
    _lastRampUs = micros();
    return true;
}

void HBridge::stop() {
    if (!_running && !_timer) return;
    _running = false;
    _isrActive = false;

    // Force the high-side generators low: through the dead-time stage that
    // turns both low sides on, so the load current freewheels to zero.
    for (int i = 0; i < 2; i++) {
        if (_genH[i]) mcpwm_generator_set_force_level(_genH[i], 0, true);
    }
    delayMicroseconds(50);

    _teardown();
    _parkPins();   // now all four gates off
    _modActual = 0.0f;
    _modQ15 = 0;
}

bool HBridge::_build() {
    const bool spwm = (_mode == HBMode::Spwm);
    const float fsw = spwm ? (float)_fcHz : _sqHz;

    // --- timer: pick the finest resolution whose period fits the counter ---
    _timer = nullptr;
    for (uint32_t res : kResolutions) {
        uint32_t period = (uint32_t)lroundf((float)res / fsw);
        if (spwm) {
            period &= ~3u;                     // peak = period/2, even
            if (period / 2 > 65535) continue;
        } else {
            if (period > 65535) continue;
        }
        if (period < 64) break;                // too coarse to be useful

        mcpwm_timer_config_t tc = {};
        tc.group_id = 0;
        tc.clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT;
        tc.resolution_hz = res;
        tc.count_mode = spwm ? MCPWM_TIMER_COUNT_MODE_UP_DOWN : MCPWM_TIMER_COUNT_MODE_UP;
        tc.period_ticks = period;
        tc.flags.update_period_on_empty = !spwm;   // live F changes in SQ mode
        mcpwm_timer_handle_t t = nullptr;
        if (mcpwm_new_timer(&tc, &t) == ESP_OK) {
            _timer = t;
            _resHz = res;
            _periodTicks = period;
            break;
        }
    }
    if (!_timer) { _err = "no MCPWM timer for this frequency"; return false; }

    // Rounded up: at low square frequencies the timer is coarse (50 Hz runs at
    // 2 MHz, 500 ns ticks) and rounding to nearest made DT 700 only 500 ns.
    uint64_t dt = ((uint64_t)_dtNs * _resHz + 999999999ULL) / 1000000000ULL;
    _dtTicks = dt < 1 ? 1 : (uint32_t)dt;

    const int32_t peak = spwm ? (int32_t)(_periodTicks / 2) : (int32_t)_periodTicks;
    _halfPeak = peak / 2;
    _cmpMin = (int32_t)_dtTicks;
    _cmpMax = peak - (int32_t)_dtTicks;

    // --- one operator per leg, both on the same timer ---
    for (int leg = 0; leg < 2; leg++) {
        mcpwm_operator_config_t oc = {};
        oc.group_id = 0;
        HB_TRY(mcpwm_new_operator(&oc, &_oper[leg]), "operator");
        HB_TRY(mcpwm_operator_connect_timer(_oper[leg], _timer), "connect timer");

        mcpwm_comparator_config_t cc = {};
        cc.flags.update_cmp_on_tez = true;
        HB_TRY(mcpwm_new_comparator(_oper[leg], &cc, &_cmp[leg]), "comparator");
        const uint32_t cmp0 = spwm ? (uint32_t)_halfPeak : _sqCompare(_periodTicks);
        HB_TRY(mcpwm_comparator_set_compare_value(_cmp[leg], cmp0), "compare");

        mcpwm_generator_config_t gc = {};
        gc.gen_gpio_num = _pinH[leg];
        HB_TRY(mcpwm_new_generator(_oper[leg], &gc, &_genH[leg]), "generator H");
        gc.gen_gpio_num = _pinL[leg];
        HB_TRY(mcpwm_new_generator(_oper[leg], &gc, &_genL[leg]), "generator L");

        if (spwm) {
            // Centre-aligned: high while count > compare
            HB_TRY(mcpwm_generator_set_action_on_compare_event(_genH[leg],
                       MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, _cmp[leg], MCPWM_GEN_ACTION_HIGH)),
                   "action");
            HB_TRY(mcpwm_generator_set_action_on_compare_event(_genH[leg],
                       MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_DOWN, _cmp[leg], MCPWM_GEN_ACTION_LOW)),
                   "action");
        } else {
            // Asymmetric AC square: leg A high for Ton (+VIN on the load),
            // then leg B high for Toff (-VIN). The compare value is Ton.
            const mcpwm_generator_action_t atZero = leg == 0 ? MCPWM_GEN_ACTION_HIGH : MCPWM_GEN_ACTION_LOW;
            const mcpwm_generator_action_t atHalf = leg == 0 ? MCPWM_GEN_ACTION_LOW : MCPWM_GEN_ACTION_HIGH;
            HB_TRY(mcpwm_generator_set_action_on_timer_event(_genH[leg],
                       MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, atZero)),
                   "action");
            HB_TRY(mcpwm_generator_set_action_on_compare_event(_genH[leg],
                       MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, _cmp[leg], atHalf)),
                   "action");
        }

        // Active-high complementary pair: H rising edge delayed, L = inverted H
        // with its rising edge (H falling) delayed. Both sides see the dead time.
        mcpwm_dead_time_config_t dtc = {};
        dtc.posedge_delay_ticks = _dtTicks;
        dtc.negedge_delay_ticks = 0;
        HB_TRY(mcpwm_generator_set_dead_time(_genH[leg], _genH[leg], &dtc), "dead time H");
        dtc = {};
        dtc.posedge_delay_ticks = 0;
        dtc.negedge_delay_ticks = _dtTicks;
        dtc.flags.invert_output = true;
        HB_TRY(mcpwm_generator_set_dead_time(_genH[leg], _genL[leg], &dtc), "dead time L");
    }

    if (spwm) {
        _updatePhaseStep();
        mcpwm_timer_event_callbacks_t cbs = {};
        cbs.on_empty = _onEmpty;
        HB_TRY(mcpwm_timer_register_event_callbacks(_timer, &cbs, this), "callback");
        _isrActive = true;
    }

    HB_TRY(mcpwm_timer_enable(_timer), "timer enable");
    _timerEnabled = true;
    HB_TRY(mcpwm_timer_start_stop(_timer, MCPWM_TIMER_START_NO_STOP), "timer start");
    return true;
}

void HBridge::_teardown() {
    _isrActive = false;
    if (_timer && _timerEnabled) {
        mcpwm_timer_start_stop(_timer, MCPWM_TIMER_STOP_EMPTY);
        mcpwm_timer_disable(_timer);
    }
    _timerEnabled = false;
    for (int leg = 0; leg < 2; leg++) {
        if (_genH[leg]) { mcpwm_del_generator(_genH[leg]); _genH[leg] = nullptr; }
        if (_genL[leg]) { mcpwm_del_generator(_genL[leg]); _genL[leg] = nullptr; }
        if (_cmp[leg])  { mcpwm_del_comparator(_cmp[leg]); _cmp[leg] = nullptr; }
        if (_oper[leg]) { mcpwm_del_operator(_oper[leg]);  _oper[leg] = nullptr; }
    }
    if (_timer) { mcpwm_del_timer(_timer); _timer = nullptr; }
}

// Runs once per carrier period (timer at zero). The new compare values are
// latched at the next zero, so the PWM never sees a half-updated period.
bool IRAM_ATTR HBridge::_onEmpty(mcpwm_timer_handle_t, const mcpwm_timer_event_data_t*, void* ctx) {
    HBridge* self = static_cast<HBridge*>(ctx);
    if (!self->_isrActive) return false;

    uint32_t ph = self->_phase + self->_phaseStep;
    self->_phase = ph;
    const int32_t s = s_sine[ph >> (32 - SINE_BITS)];
    const int32_t amp = (self->_halfPeak * self->_modQ15) >> 15;   // ticks
    const int32_t d = (amp * s) >> 15;

    int32_t ca = self->_halfPeak - d;   // leg A duty = 0.5 + m/2 sin
    int32_t cb = self->_halfPeak + d;   // leg B duty = 0.5 - m/2 sin
    if (ca < self->_cmpMin) ca = self->_cmpMin;
    if (ca > self->_cmpMax) ca = self->_cmpMax;
    if (cb < self->_cmpMin) cb = self->_cmpMin;
    if (cb > self->_cmpMax) cb = self->_cmpMax;

    mcpwm_comparator_set_compare_value(self->_cmp[0], (uint32_t)ca);
    mcpwm_comparator_set_compare_value(self->_cmp[1], (uint32_t)cb);
    return false;
}

void HBridge::update() {
    if (!_running || _mode != HBMode::Spwm) return;
    const uint32_t now = micros();
    const float dt = (now - _lastRampUs) * 1e-6f;
    _lastRampUs = now;

    if (_modActual != _modTarget) {
        const float step = _rampPerS * dt;
        if (_modActual < _modTarget) {
            _modActual = fminf(_modActual + step, _modTarget);
        } else {
            _modActual = fmaxf(_modActual - step, _modTarget);
        }
        _modQ15 = (int32_t)lroundf(_modActual * 32767.0f);
    }
}

void HBridge::_updatePhaseStep() {
    _phaseStep = (uint32_t)((double)_foutHz / (double)_fcHz * 4294967296.0);
}

bool HBridge::_restartIfRunning() {
    if (!_running) return true;
    stop();
    return start();
}

bool HBridge::setMode(HBMode mode) {
    if (mode == _mode) return true;
    _mode = mode;
    return _restartIfRunning();
}

bool HBridge::setFrequency(float hz) {
    if (_mode == HBMode::Spwm) {
        // written so NaN fails (x < lo || x > hi is false for NaN)
        if (!(hz >= HB_FOUT_MIN_HZ && hz <= HB_FOUT_MAX_HZ && hz <= _fcHz / 10.0f)) return false;
        _foutHz = hz;
        _updatePhaseStep();
        return true;
    }
    return setSquare(hz, _sqDuty);
}

// Shortest Ton or Toff allowed: 1 us, and at least twice the dead time so
// each half still has some real on-time after the dead time is taken out.
float HBridge::_sqMinPulseUs(uint32_t dtNs) const {
    const float twoDt = 2.0f * dtNs / 1000.0f;
    return twoDt > HB_SQ_MIN_PULSE_US ? twoDt : HB_SQ_MIN_PULSE_US;
}

bool HBridge::_sqValid(float hz, float duty, uint32_t dtNs) const {
    if (!(hz >= HB_SQ_MIN_HZ && hz <= HB_SQ_MAX_HZ)) return false;
    if (!(duty >= HB_SQ_MIN_DUTY && duty <= HB_SQ_MAX_DUTY)) return false;
    const float periodUs = 1e6f / hz;
    const float minUs = _sqMinPulseUs(dtNs);
    return periodUs * duty >= minUs && periodUs * (1.0f - duty) >= minUs;
}

uint32_t HBridge::_sqCompare(uint32_t periodTicks) const {
    int32_t c = (int32_t)lroundf(periodTicks * _sqDuty);
    const int32_t lo = (int32_t)_dtTicks + 1;
    const int32_t hi = (int32_t)periodTicks - (int32_t)_dtTicks - 1;
    if (c < lo) c = lo;
    if (c > hi) c = hi;
    return (uint32_t)c;
}

bool HBridge::setSquare(float hz, float duty) {
    if (!_sqValid(hz, duty, _dtNs)) return false;
    _sqHz = hz;
    _sqDuty = duty;
    if (!_running || _mode != HBMode::Square) return true;

    // Live update when the new period fits the running timer's resolution:
    // period and compare are both latched at the next zero, so the output
    // switches over cleanly at a period boundary. Otherwise restart.
    const uint32_t period = (uint32_t)lroundf((float)_resHz / hz);
    if (period <= 65535 && period >= 64) {
        if (mcpwm_timer_set_period(_timer, period) == ESP_OK) {
            _periodTicks = period;
            const uint32_t cmp = _sqCompare(period);
            mcpwm_comparator_set_compare_value(_cmp[0], cmp);
            mcpwm_comparator_set_compare_value(_cmp[1], cmp);
            return true;
        }
    }
    return _restartIfRunning();
}

bool HBridge::setDuty(float duty) {
    return setSquare(_sqHz, duty);
}

bool HBridge::setSquareTiming(float tonUs, float toffUs) {
    if (!(tonUs > 0.0f && toffUs > 0.0f)) return false;
    const float periodUs = tonUs + toffUs;
    return setSquare(1e6f / periodUs, tonUs / periodUs);
}

// SPWM: the compares are clamped to [DT, peak - DT], so DT must stay a small
// part of the carrier period or the output collapses. Limit: 10 % of it.
bool HBridge::_spwmDtValid(uint32_t fcHz, uint32_t dtNs) {
    return (uint64_t)dtNs * fcHz <= 100000000ULL;
}

bool HBridge::setCarrier(uint32_t hz) {
    if (hz < HB_FC_MIN_HZ || hz > HB_FC_MAX_HZ || _foutHz > hz / 10.0f) return false;
    if (!_spwmDtValid(hz, _dtNs)) return false;
    _fcHz = hz;
    if (_mode != HBMode::Spwm) return true;
    return _restartIfRunning();
}

bool HBridge::setDeadTimeNs(uint32_t ns) {
    if (ns < HB_DT_MIN_NS || ns > HB_DT_MAX_NS) return false;
    if (!_sqValid(_sqHz, _sqDuty, ns)) return false;   // Ton/Toff must stay > 2 x DT
    if (!_spwmDtValid(_fcHz, ns)) return false;        // and <= 10 % of the SPWM carrier period
    _dtNs = ns;
    return _restartIfRunning();
}

bool HBridge::setModulation(float m) {
    if (!(m >= 0.0f && m <= HB_MAX_MOD)) return false;   // NaN fails
    _modTarget = m;
    return true;
}

bool HBridge::setRampPerSec(float perSec) {
    if (!(perSec > 0.0f && perSec <= 100.0f)) return false;   // NaN fails
    _rampPerS = perSec;
    return true;
}
