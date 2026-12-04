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
#define REC_DEFAULT_MS    100      // one row per PowerSense window
#define REC_MIN_MS        100
#define REC_MAX_MS        60000
#define REC_FLUSH_MS      1000     // data reaches the card at least this often
#define REC_QUEUE_LEN     32
#define REC_TASK_CORE     0        // card writes can stall for tens of ms; keep them off loop()
#define REC_TASK_STACK    8192     // FatFs long-name buffers, float snprintf and SD_MMC.begin
#define SD_MSG_LEN        128      // "ERR REC write failed ... FILE:... ROWS:... DROPPED:..."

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

#define SD_LIST_MAX        64      // files reported by a list job
#define SD_CHUNK           4096    // bytes per read job (download)
#define SD_NAME_LEN        32
#define SD_IDLE_UNMOUNT_MS 5000    // after a file job the card stays mounted this long

struct SdFileInfo {
    char     name[SD_NAME_LEN];    // without the leading '/'
    uint32_t size;
};

enum class SdJob : uint8_t { None, List, Read, Delete };

// Records rows to /LOG_nnnn.CSV on the TF card. loop() only queues rows;
// mounting, writing and closing happen in a task on REC_TASK_CORE. The card
// is mounted on start() and unmounted on stop(), so it can be pulled out
// whenever recording is off (and no file job ran in the last 5 s).
//
// File jobs (the SD command: list, download, delete) also run in that task,
// one at a time: loop() requests one, polls jobDone(), reads the result and
// calls jobAck(). The results are only valid between jobDone() and jobAck().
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

    // --- file jobs (false = another job is pending or the name is not valid) ---
    bool requestList();
    bool requestRead(const char* name, uint32_t offset);   // up to SD_CHUNK bytes from offset
    bool requestDelete(const char* name);
    bool jobIdle() const      { return _job == SdJob::None && !_jobDone; }
    bool jobDone() const      { return _jobDone; }
    SdJob jobKind() const     { return _doneJob; }
    void jobAck()             { _jobDone = false; }
    bool jobOk() const        { return _jobErr[0] == '\0'; }
    const char* jobError() const { return _jobErr; }
    const char* jobName() const  { return _jobName; }
    uint8_t listCount() const { return _listN; }
    uint16_t listTotal() const { return _listTotal; }   // files on the card (may exceed listCount)
    const SdFileInfo& listEntry(uint8_t i) const { return _list[i]; }
    const uint8_t* chunk() const { return _chunk; }
    size_t chunkLen() const   { return _chunkLen; }
    uint32_t chunkOffset() const { return _jobOffset; }
    uint32_t fileSize() const { return _fileSize; }
    static bool validName(const char* name);

private:
    bool _mount();
    void _doJob();
    static void _taskEntry(void* arg);
    void _run();
    bool _open();
    void _close(const char* why);
    bool _write(const char* s, size_t n);
    bool _flush();
    void _writeRow(const LogRow& r);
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
    char _msg[SD_MSG_LEN] = "";
    bool _msgErr = false;
    bool _msgNew = false;

    // file job: request written by loop(), result by the task
    volatile SdJob _job = SdJob::None;
    volatile bool _jobDone = false;
    SdJob _doneJob = SdJob::None;
    char _jobName[SD_NAME_LEN] = "";
    uint32_t _jobOffset = 0;
    char _jobErr[40] = "";
    uint32_t _lastJobMs = 0;
    SdFileInfo _list[SD_LIST_MAX];
    uint8_t _listN = 0;
    uint16_t _listTotal = 0;
    uint8_t _chunk[SD_CHUNK];
    size_t _chunkLen = 0;
    uint32_t _fileSize = 0;
};
