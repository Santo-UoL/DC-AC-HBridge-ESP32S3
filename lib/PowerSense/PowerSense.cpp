#include "PowerSense.h"
#include <math.h>

void PowerSense::begin(int pinVin, int pinI, int pinVa, int pinVb) {
    _pinVin = pinVin; _pinI = pinI; _pinVa = pinVa; _pinVb = pinVb;
    analogReadResolution(12);
    const int pins[] = {_pinVin, _pinI, _pinVa, _pinVb};
    for (int p : pins) {
        pinMode(p, INPUT);
        analogSetPinAttenuation(p, ADC_11db);   // ~0..3.1 V
    }
    const uint32_t now = micros();
    _lastIUs = _lastVUs = _winStartUs = now;
}

bool PowerSense::calibrateZero(float* measuredMv, int samples) {
    uint32_t sum = 0;
    for (int i = 0; i < samples; i++) sum += analogReadMilliVolts(_pinI);
    const float mv = (float)sum / samples;
    if (measuredMv) *measuredMv = mv;
    if (fabsf(mv - PS_I_ZERO_MV) > PS_I_ZERO_TOL_MV) return false;
    _zeroMv = mv;
    return true;
}

int PowerSense::captureScope(PsScopeSample* buf, int n, uint32_t intervalUs, float ilimA,
                             float vinMaxV, int* tripped) {
    if (tripped) *tripped = 0;
    if (n > PS_SCOPE_MAX_N) n = PS_SCOPE_MAX_N;
    if (intervalUs && n > (int)(PS_SCOPE_MAX_US / intervalUs)) n = PS_SCOPE_MAX_US / intervalUs;
    if (n < 1) n = 1;
    const float iLimMv = ilimA * PS_INA_GAIN * PS_SHUNT_OHMS * 1000.0f;
    const float vMaxMv = vinMaxV * 1000.0f / PS_DIVIDER_RATIO;
    int overI = 0, overV = 0;
    const uint32_t t0 = micros();
    uint32_t due = t0;
    int k = 0;
    for (; k < n; k++) {
        if (intervalUs) {
            while ((int32_t)(micros() - due) < 0) {}
            due += intervalUs;
        }
        PsScopeSample& s = buf[k];
        s.tUs = micros() - t0;
        s.iMv = analogReadMilliVolts(_pinI);
        s.vaMv = analogReadMilliVolts(_pinVa);
        s.vbMv = analogReadMilliVolts(_pinVb);
        s.vinMv = analogReadMilliVolts(_pinVin);
        if (ilimA > 0.0f) {
            overI = fabsf((float)s.iMv - _zeroMv) > iLimMv ? overI + 1 : 0;
            if (overI >= 2) { if (tripped) *tripped = 1; k++; break; }
        }
        if (vinMaxV > 0.0f) {
            overV = s.vinMv > vMaxMv ? overV + 1 : 0;
            if (overV >= 2) { if (tripped) *tripped = 2; k++; break; }
        }
        if (micros() - t0 > PS_SCOPE_MAX_US) { k++; break; }   // free-running and slow
    }
    // the regular sampling restarts from now, not with a burst of late samples
    _lastIUs = _lastVUs = micros();
    return k;
}

bool PowerSense::update() {
    const uint32_t now = micros();

    if (now - _lastIUs >= PS_I_SAMPLE_US) {
        _lastIUs = now;
        const float i = _mvToAmps((float)analogReadMilliVolts(_pinI));
        _iLast = i;
        _iNew = true;
        _sumI += i;
        _sumI2 += (double)i * i;
        _nI++;
        if (fabsf(i) > _pkWin) _pkWin = fabsf(i);
    }

    if (now - _lastVUs >= PS_V_SAMPLE_US) {
        _lastVUs = now;
        const uint32_t vinMv = analogReadMilliVolts(_pinVin);
        _vinLast = vinMv * (PS_DIVIDER_RATIO / 1000.0f);
        _vNew = true;
        _sumVin += vinMv;
        _sumVa  += analogReadMilliVolts(_pinVa);
        _sumVb  += analogReadMilliVolts(_pinVb);
        _nV++;
    }

    if (now - _winStartUs >= PS_WINDOW_US && _nI > 0 && _nV > 0) {
        _winStartUs = now;
        const float k = PS_DIVIDER_RATIO / 1000.0f / _nV;
        _vin = _sumVin * k;
        _va  = _sumVa * k;
        _vb  = _sumVb * k;
        _iAvg = _sumI / _nI;
        _iRms = sqrt(_sumI2 / _nI);
        _iPk = _pkWin;
        _nIlast = _nI;
        _sumI = _sumI2 = _sumVin = _sumVa = _sumVb = 0;
        _nI = _nV = 0;
        _pkWin = 0.0f;
        return true;
    }
    return false;
}
