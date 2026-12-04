#include "SdLogger.h"
#include <FS.h>
#include <SD_MMC.h>
#include <stdarg.h>

static File s_file;
static bool s_mounted = false;

static const char kCsvHeader[] =
    "time_s,millis,run,mode,f_hz,duty_pct,ton_us,toff_us,m,dt_ns,"
    "vin_v,va_v,vb_v,i_avg_a,i_rms_a,i_pk_a,fault,event\n";

bool SdLogger::begin() {
    _q = xQueueCreate(REC_QUEUE_LEN, sizeof(LogRow));
    if (!_q) return false;
    return xTaskCreatePinnedToCore(_taskEntry, "rec", 4096, this, 1, nullptr, REC_TASK_CORE) == pdPASS;
}

void SdLogger::start(uint32_t periodMs) {
    if (periodMs < REC_MIN_MS) periodMs = REC_MIN_MS;
    if (periodMs > REC_MAX_MS) periodMs = REC_MAX_MS;
    _periodMs = periodMs;
    _reqStop = false;
    _reqStart = true;
}

void SdLogger::stop() {
    _reqStart = false;
    _reqStop = true;
}

bool SdLogger::due(uint32_t now) {
    if (!_recording) return false;
    if (now - _lastDueMs + 20 < _periodMs) return false;   // 20 ms slack: rows come on 200 ms windows
    _lastDueMs = now;
    return true;
}

void SdLogger::log(const LogRow& r) {
    if (!_recording || !_q) return;
    if (xQueueSend(_q, &r, 0) != pdTRUE) _dropped = _dropped + 1;
}

bool SdLogger::takeMessage(char* out, size_t n, bool& isError) {
    bool got = false;
    portENTER_CRITICAL(&_msgMux);
    if (_msgNew) {
        strncpy(out, _msg, n - 1);
        out[n - 1] = '\0';
        isError = _msgErr;
        _msgNew = false;
        got = true;
    }
    portEXIT_CRITICAL(&_msgMux);
    return got;
}

void SdLogger::_message(bool err, const char* fmt, ...) {
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    portENTER_CRITICAL(&_msgMux);
    strncpy(_msg, tmp, sizeof(_msg) - 1);
    _msg[sizeof(_msg) - 1] = '\0';
    _msgErr = err;
    _msgNew = true;
    portEXIT_CRITICAL(&_msgMux);
}

void SdLogger::_taskEntry(void* arg) {
    static_cast<SdLogger*>(arg)->_run();
}

void SdLogger::_run() {
    LogRow r;
    char line[256];
    for (;;) {
        if (_reqStart) {
            _reqStart = false;
            if (_recording) _close(nullptr);
            if (_open()) {
                _recording = true;
                _message(false, "OK REC ON FILE:%s CARD:%luMB FREE:%luMB", _file,
                         (unsigned long)_cardMB, (unsigned long)_freeMB);
            }
        }
        if (_reqStop) {
            _reqStop = false;
            if (_recording) _close("OK REC OFF");
            else _message(false, "OK REC OFF");
        }

        if (xQueueReceive(_q, &r, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (_recording) {
                const float t = (r.ms - _startMs) / 1000.0f;
                const int n = snprintf(line, sizeof(line),
                    "%.3f,%lu,%d,%s,%.3f,%.1f,%.2f,%.2f,%.3f,%lu,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%s,%s\n",
                    t, (unsigned long)r.ms, r.running ? 1 : 0, r.spwm ? "SPWM" : "SQ",
                    r.freqHz, r.dutyPct, r.tonUs, r.toffUs, r.mod, (unsigned long)r.deadTimeNs,
                    r.vin, r.va, r.vb, r.iAvg, r.iRms, r.iPk,
                    r.fault ? r.fault : "", r.event);
                if (n > 0 && _write(line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1)) {
                    _rows = _rows + 1;
                } else {
                    _close("ERR REC write failed, card removed or full");
                }
            }
        }

        if (_recording && millis() - _lastFlushMs >= REC_FLUSH_MS && !_flush()) {
            _close("ERR REC write failed, card removed or full");
        }
    }
}

bool SdLogger::_open() {
    if (!s_mounted) {
        SD_MMC.setPins(SD_PIN_CLK, SD_PIN_CMD, SD_PIN_D0, SD_PIN_D1, SD_PIN_D2, SD_PIN_D3);
        s_mounted = SD_MMC.begin(SD_MOUNT_POINT, false, false, SDMMC_FREQ_DEFAULT, 2);
        if (!s_mounted) {
            // some cards only come up in 1-bit mode
            SD_MMC.end();
            SD_MMC.setPins(SD_PIN_CLK, SD_PIN_CMD, SD_PIN_D0);
            s_mounted = SD_MMC.begin(SD_MOUNT_POINT, true, false, SDMMC_FREQ_DEFAULT, 2);
        }
        if (!s_mounted || SD_MMC.cardType() == CARD_NONE) {
            SD_MMC.end();
            s_mounted = false;
            _message(true, "ERR REC no SD card");
            return false;
        }
    }
    _cardMB = (uint32_t)(SD_MMC.cardSize() / (1024ULL * 1024ULL));
    _freeMB = (uint32_t)((SD_MMC.totalBytes() - SD_MMC.usedBytes()) / (1024ULL * 1024ULL));

    _file[0] = '\0';
    for (unsigned i = 1; i <= 9999; i++) {
        char name[20];
        snprintf(name, sizeof(name), "/LOG_%04u.CSV", i);
        if (!SD_MMC.exists(name)) {
            strncpy(_file, name, sizeof(_file) - 1);
            break;
        }
    }
    if (!_file[0]) {
        _close(nullptr);
        _message(true, "ERR REC card has 9999 logs");
        return false;
    }
    s_file = SD_MMC.open(_file, FILE_WRITE);
    if (!s_file) {
        SD_MMC.end();
        s_mounted = false;
        _message(true, "ERR REC cannot create %s", _file);
        return false;
    }
    _len = 0;
    _rows = 0;
    _dropped = 0;
    _startMs = millis();
    _lastDueMs = _startMs - _periodMs;   // first row right away
    _lastFlushMs = _startMs;
    xQueueReset(_q);
    _write(kCsvHeader, sizeof(kCsvHeader) - 1);
    _flush();
    return true;
}

// Writes what is left, closes the file and unmounts the card.
void SdLogger::_close(const char* why) {
    _recording = false;
    if (s_file) {
        _flush();
        s_file.close();
    }
    if (s_mounted) {
        SD_MMC.end();
        s_mounted = false;
    }
    if (why) {
        const bool err = strncmp(why, "ERR", 3) == 0;
        _message(err, "%s FILE:%s ROWS:%lu DROPPED:%lu", why, _file,
                 (unsigned long)_rows, (unsigned long)_dropped);
    }
}

bool SdLogger::_write(const char* s, size_t n) {
    if (_len + n > sizeof(_buf)) {
        if (s_file.write((const uint8_t*)_buf, _len) != _len) return false;
        _len = 0;
    }
    if (n > sizeof(_buf)) return s_file.write((const uint8_t*)s, n) == n;
    memcpy(_buf + _len, s, n);
    _len += n;
    return true;
}

bool SdLogger::_flush() {
    bool ok = true;
    if (_len && s_file) ok = s_file.write((const uint8_t*)_buf, _len) == _len;
    _len = 0;
    if (s_file) s_file.flush();   // fflush + fsync: the rows survive a power cut
    _lastFlushMs = millis();
    return ok;
}
