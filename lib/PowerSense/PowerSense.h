#pragma once

#include <Arduino.h>

// Analog sensing on the DC-AC PCB. All four are ADC1 pins, so they keep
// working with WiFi on. Values are from the EasyEDA design / LTspice model.
#define PS_PIN_VIN 5   // J3.10 net VSENSE:   VIN  via R15 100k / R16 22k, C8 100n
#define PS_PIN_I   6   // J3.11 net ISENSE:   U3 INA240A1 OUT via R14 1k / C7 1n
#define PS_PIN_VB  8   // J4.10 net VB_SENSE: OUTB via R23 100k / R24 22k, C14 1n
#define PS_PIN_VA  9   // J4.9  net VA_SENSE: OUTA via R21 100k / R22 22k, C13 1n

#define PS_DIVIDER_RATIO   ((100.0f + 22.0f) / 22.0f)   // 5.545: 3.1 V ADC ~ 17 V
#define PS_SHUNT_OHMS      0.020f                        // R13, between PHA and OUTA
#define PS_INA_GAIN        20.0f                         // INA240A1
#define PS_I_ZERO_MV       1650.0f   // REF1 = 3V3, REF2 = GND -> 3V3/2 at 0 A
#define PS_I_ZERO_TOL_MV   150.0f    // CAL refuses an offset further off than this (dead INA240, current flowing)
// + current flows PHA -> OUTA (leg A sourcing into the load)

#define PS_I_SAMPLE_US     250       // current sample every 250 us (4 kHz)
#define PS_V_SAMPLE_US     2000      // voltages every 2 ms
#define PS_WINDOW_US       100000    // averages / RMS published every 100 ms (5 cycles at 50 Hz)

#define PS_SCOPE_MAX_N     250       // samples in one ISCOPE capture
#define PS_SCOPE_MAX_US    250000    // a capture never blocks loop() longer than this

// One scope sample: raw ADC millivolts, read back to back.
struct PsScopeSample {
    uint32_t tUs;      // from the first sample
    uint16_t iMv, vaMv, vbMv, vinMv;
};

class PowerSense {
public:
    void begin(int pinVin = PS_PIN_VIN, int pinI = PS_PIN_I,
               int pinVa = PS_PIN_VA, int pinVb = PS_PIN_VB);

    // Non-blocking: takes at most one current and one voltage sample per
    // call. Returns true when a new window of averages is ready.
    bool update();

    // Blocking (~10 ms). Only with the bridge off: measures the 0 A offset.
    // An offset outside PS_I_ZERO_MV +- PS_I_ZERO_TOL_MV is not applied (the
    // previous one stays) and false is returned; measuredMv gets the reading.
    bool calibrateZero(float* measuredMv = nullptr, int samples = 256);

    // Blocking scope capture of I, VA, VB and VIN, one set every intervalUs
    // (0 = as fast as the ADC goes, about 4 reads in ~100 us). n is clamped
    // so the capture ends within PS_SCOPE_MAX_US. It still protects: it stops
    // early and sets *tripped (1 = overcurrent, 2 = overvoltage) after two
    // samples in a row over ilimA / vinMaxV (pass 0 to skip a check).
    // Returns the number of samples taken.
    int captureScope(PsScopeSample* buf, int n, uint32_t intervalUs, float ilimA, float vinMaxV,
                     int* tripped);

    float mvToAmps(float mv) const { return _mvToAmps(mv); }
    static float mvToVolts(float mv) { return mv * (PS_DIVIDER_RATIO / 1000.0f); }

    float getLastCurrent() const { return _iLast; }  // newest sample, A
    bool  hasNewCurrent()        { bool f = _iNew; _iNew = false; return f; }

    // newest VIN sample (every 2 ms), for a fast overvoltage check
    float getLastVin() const { return _vinLast; }
    bool  hasNewVin()        { bool f = _vNew; _vNew = false; return f; }

    float getVin() const   { return _vin; }    // window averages, V
    float getVa() const    { return _va; }
    float getVb() const    { return _vb; }
    float getIavg() const  { return _iAvg; }   // A
    float getIrms() const  { return _iRms; }
    float getIpeak() const { return _iPk; }    // largest |I| in the window
    float getZeroMv() const { return _zeroMv; }
    uint32_t getSampleCount() const { return _nIlast; }

private:
    float _mvToAmps(float mv) const {
        return (mv - _zeroMv) / (PS_INA_GAIN * PS_SHUNT_OHMS * 1000.0f);
    }

    int _pinVin = PS_PIN_VIN, _pinI = PS_PIN_I, _pinVa = PS_PIN_VA, _pinVb = PS_PIN_VB;
    float _zeroMv = PS_I_ZERO_MV;

    uint32_t _lastIUs = 0, _lastVUs = 0, _winStartUs = 0;
    float _iLast = 0.0f;
    bool  _iNew = false;
    float _vinLast = 0.0f;
    bool  _vNew = false;

    // window accumulators
    double _sumI = 0, _sumI2 = 0, _sumVin = 0, _sumVa = 0, _sumVb = 0;
    uint32_t _nI = 0, _nV = 0;
    float _pkWin = 0.0f;

    // published
    float _vin = 0, _va = 0, _vb = 0, _iAvg = 0, _iRms = 0, _iPk = 0;
    uint32_t _nIlast = 0;
};
