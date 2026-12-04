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
    return xTaskCreatePinnedToCore(_taskEntry, "rec", REC_TASK_STACK, this, 1, nullptr, REC_TASK_CORE) == pdPASS;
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
    if (now - _lastDueMs + 20 < _periodMs) return false;   // 20 ms slack: rows come on 100 ms windows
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
    char tmp[SD_MSG_LEN];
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

// ---------------------------------------------------------------- file jobs

// Plain 8.3-style names in the root: letters, digits, '_', '-', '.'.
// No leading or trailing dot: FatFs drops trailing dots, so "LOG_0001.CSV."
// would open LOG_0001.CSV while a plain string compare calls it another file.
bool SdLogger::validName(const char* name) {
    const size_t n = name ? strlen(name) : 0;
    if (n == 0 || n >= SD_NAME_LEN || name[0] == '.' || name[n - 1] == '.') return false;
    for (size_t i = 0; i < n; i++) {
        const char c = name[i];
        if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') return false;
    }
    return true;
}

bool SdLogger::requestList() {
    if (!jobIdle()) return false;
    _job = SdJob::List;
    return true;
}

bool SdLogger::requestRead(const char* name, uint32_t offset) {
    if (!jobIdle() || !validName(name)) return false;
    strncpy(_jobName, name, sizeof(_jobName) - 1);
    _jobOffset = offset;
    __sync_synchronize();   // name and offset reach the task before the request
    _job = SdJob::Read;
    return true;
}

bool SdLogger::requestDelete(const char* name) {
    if (!jobIdle() || !validName(name)) return false;
    strncpy(_jobName, name, sizeof(_jobName) - 1);
    __sync_synchronize();
    _job = SdJob::Delete;
    return true;
}

// Runs in the task. The result fields are written before _jobDone is set, and
// loop() does not request again until it acknowledged them.
void SdLogger::_doJob() {
    const SdJob job = _job;
    if (job == SdJob::None || _jobDone) return;
    _jobErr[0] = '\0';
    char path[SD_NAME_LEN + 1];
    snprintf(path, sizeof(path), "/%s", _jobName);

    if (!_mount()) {
        strcpy(_jobErr, "no SD card");
    } else if (job == SdJob::List) {
        _listN = 0;
        _listTotal = 0;
        File root = SD_MMC.open("/");
        if (!root) {
            strcpy(_jobErr, "cannot read the card");
        } else {
            for (File f = root.openNextFile(); f; f = root.openNextFile()) {
                if (!f.isDirectory()) {
                    if (_listN < SD_LIST_MAX) {
                        const char* nm = f.name();
                        if (*nm == '/') nm++;
                        strncpy(_list[_listN].name, nm, SD_NAME_LEN - 1);
                        _list[_listN].name[SD_NAME_LEN - 1] = '\0';
                        _list[_listN].size = (uint32_t)f.size();
                        _listN++;
                    }
                    _listTotal++;
                }
                f.close();
            }
            root.close();
        }
    } else if (job == SdJob::Read) {
        File f = SD_MMC.open(path, FILE_READ);
        if (!f || f.isDirectory()) {
            snprintf(_jobErr, sizeof(_jobErr), "no file %s", _jobName);
        } else {
            _fileSize = (uint32_t)f.size();
            _chunkLen = 0;
            if (_jobOffset > _fileSize) strcpy(_jobErr, "offset past the end");
            else if (_jobOffset < _fileSize) {
                // Nothing read before the end is an error (card pulled), not the
                // end of the file: the download must not be reported complete.
                if (f.seek(_jobOffset)) _chunkLen = f.read(_chunk, SD_CHUNK);
                if (_chunkLen == 0) strcpy(_jobErr, "read failed");
            }
        }
        if (f) f.close();
    } else if (job == SdJob::Delete) {
        if (_recording && !strcasecmp(path, _file)) strcpy(_jobErr, "file is being recorded, REC OFF first");
        else if (!SD_MMC.exists(path)) snprintf(_jobErr, sizeof(_jobErr), "no file %s", _jobName);
        else if (!SD_MMC.remove(path)) strcpy(_jobErr, "delete failed");
        else _freeMB = (uint32_t)((SD_MMC.totalBytes() - SD_MMC.usedBytes()) / (1024ULL * 1024ULL));
    }
    _lastJobMs = millis();
    _doneJob = job;
    __sync_synchronize();
    _job = SdJob::None;
    _jobDone = true;
}

void SdLogger::_taskEntry(void* arg) {
    static_cast<SdLogger*>(arg)->_run();
}

void SdLogger::_run() {
    LogRow r;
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
            // rows still queued (the "REC OFF" event row among them) go in first
            while (_recording && xQueueReceive(_q, &r, 0) == pdTRUE) _writeRow(r);
            if (_recording) _close("OK REC OFF");
            else _message(false, "OK REC OFF");
        }

        _doJob();
        // A card only used by file jobs is let go after a while, so it can be pulled out.
        if (s_mounted && !_recording && !_reqStart && millis() - _lastJobMs > SD_IDLE_UNMOUNT_MS) {
            SD_MMC.end();
            s_mounted = false;
        }

        // Short wait: a download asks for the next chunk as soon as it sent one.
        if (xQueueReceive(_q, &r, pdMS_TO_TICKS(10)) == pdTRUE && _recording) _writeRow(r);

        if (_recording && millis() - _lastFlushMs >= REC_FLUSH_MS && !_flush()) {
            _close("ERR REC write failed, card removed or full");
        }
    }
}

// Mounts the card if it is not mounted yet and refreshes the size/free figures.
bool SdLogger::_mount() {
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
            return false;
        }
    }
    _cardMB = (uint32_t)(SD_MMC.cardSize() / (1024ULL * 1024ULL));
    _freeMB = (uint32_t)((SD_MMC.totalBytes() - SD_MMC.usedBytes()) / (1024ULL * 1024ULL));
    return true;
}

bool SdLogger::_open() {
    if (!_mount()) {
        _message(true, "ERR REC no SD card");
        return false;
    }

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

void SdLogger::_writeRow(const LogRow& r) {
    char line[256];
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
