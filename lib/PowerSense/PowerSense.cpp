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
