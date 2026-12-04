#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

// TF card slot of the Waveshare ESP32-S3-Touch-LCD-1.47 (schematic: TF1,
// 10k pull-ups R2-R7), SDMMC 4-bit. Not used by the DC-AC PCB.
#define SD_PIN_CLK  16
#define SD_PIN_CMD  15
#define SD_PIN_D0   17
#define SD_PIN_D1   18
#define SD_PIN_D2   13
#define SD_PIN_D3   14

#define SD_MOUNT_POINT    "/sdcard"
#define REC_DEFAULT_MS    200      // one row per PowerSense window
#define REC_MIN_MS        200
#define REC_MAX_MS        60000
#define REC_FLUSH_MS      1000     // data reaches the card at least this often
#define REC_QUEUE_LEN     32
#define REC_TASK_CORE     0        // card writes can stall for tens of ms; keep them off loop()

// One CSV row. event is empty for periodic rows.
struct LogRow {
    uint32_t ms;            // millis()
    bool     running, spwm;
    float    freqHz, dutyPct, tonUs, toffUs, mod;
    uint32_t deadTimeNs;
    float    vin, va, vb, iAvg, iRms, iPk;
    const char* fault;      // string literal
    char     event[40];
};

// Records rows to /LOG_nnnn.CSV on the TF card. loop() only queues rows;
// mounting, writing and closing happen in a task on REC_TASK_CORE. The card
// is mounted on start() and unmounted on stop(), so it can be pulled out
// whenever recording is off.
class SdLogger {
public:
    bool begin();

    // Requests; the task carries them out. Results come back through
    // takeMessage(): "OK REC ..." or "ERR REC ...".
    void start(uint32_t periodMs = REC_DEFAULT_MS);
    void stop();

    bool isRecording() const { return _recording; }
    bool isBusy() const      { return _reqStart || _reqStop; }
    uint32_t periodMs() const { return _periodMs; }
    uint32_t startMs() const  { return _startMs; }
    uint32_t rows() const     { return _rows; }
    uint32_t dropped() const  { return _dropped; }
    const char* fileName() const { return _file; }
    uint32_t cardMB() const   { return _cardMB; }
    uint32_t freeMB() const   { return _freeMB; }

    // True once per period while recording.
    bool due(uint32_t now);
    // Non-blocking; a full queue drops the row and counts it.
    void log(const LogRow& r);

    // One status line for the serial port / LCD, if there is a new one.
    bool takeMessage(char* out, size_t n, bool& isError);

private:
    static void _taskEntry(void* arg);
    void _run();
    bool _open();
    void _close(const char* why);
    bool _write(const char* s, size_t n);
    bool _flush();
    void _message(bool err, const char* fmt, ...);

    QueueHandle_t _q = nullptr;
    volatile bool _reqStart = false, _reqStop = false;
    volatile bool _recording = false;
    volatile uint32_t _periodMs = REC_DEFAULT_MS;
    volatile uint32_t _startMs = 0, _rows = 0, _dropped = 0;
    volatile uint32_t _cardMB = 0, _freeMB = 0;
    uint32_t _lastDueMs = 0;
    char _file[20] = "";

    // task side
    char     _buf[2048];
    size_t   _len = 0;
    uint32_t _lastFlushMs = 0;

    portMUX_TYPE _msgMux = portMUX_INITIALIZER_UNLOCKED;
    char _msg[64] = "";
    bool _msgErr = false;
    bool _msgNew = false;
};
