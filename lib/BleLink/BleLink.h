#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

// BLE link to a GUI: Nordic UART Service (same UUIDs and pattern as the
// smart-dressing firmware, NimBLE-Arduino 2.x). It is a text pipe, the same
// as the USB serial console:
//
//   RX (WRITE / WRITE_NR, GUI -> ESP): command text, e.g. "F 1000\n". Several
//       lines per write are fine; a write without '\n' counts as one line.
//   TX (NOTIFY, ESP -> GUI): every line the firmware prints (OK/ERR replies,
//       telemetry, events), split into MTU-sized notifies. Lines end in '\n',
//       so the GUI just joins notifies and splits on newlines.
//
// TX goes through a ring buffer that pump() drains from loop(). Each notify
// carries its own copy of the data (ble_gattc_notify_custom), and a chunk is
// only taken off the ring once NimBLE accepted it, so a burst of lines (HELP,
// VER) waits for free buffers (BLE_HS_ENOMEM, counted in busy()) instead of
// being lost. The setValue() + notify() used before only queued "value
// changed" and read the value later, so the next setValue() overwrote chunks
// that were not sent yet (lines went missing or doubled). If the ring is full
// a whole write is dropped and counted (dropped()). The BLE command prints
// the counters.
#define BLE_NUS_SERVICE  "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_NUS_RX       "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"   // GUI -> ESP (WRITE)
#define BLE_NUS_TX       "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"   // ESP -> GUI (NOTIFY)
#define BLE_DEVICE_NAME  "DCAC-HBridge"
#define BLE_MTU          247
#define BLE_CMD_LEN      48
#define BLE_CMD_QUEUE    16
#define BLE_CMD_TOO_LONG "\x15"   // queued in place of a line longer than BLE_CMD_LEN - 1
#define BLE_TX_RING      4096   // bytes waiting to be notified
#define BLE_TX_PER_PUMP  8      // notifies at most per pump() call
// Link settings asked for once the GUI has subscribed (see _maybeAskParams):
#define BLE_DLE_OCTETS      251    // data length extension: one notify per link-layer packet
#define BLE_ITVL_MIN        12     // x 1.25 ms = 15 ms
#define BLE_ITVL_MAX        16     // x 1.25 ms = 20 ms
#define BLE_SUP_TIMEOUT     400    // x 10 ms = 4 s
#define BLE_PARAMS_DELAY_MS 3000   // after subscribe, so GATT discovery is done

class BleLink {
public:
    bool begin(const char* name = BLE_DEVICE_NAME);

    // Queues text for the GUI if one is connected and subscribed, then pumps.
    // Call send() and pump() from one task only (loop()).
    void send(const char* s, size_t n);

    // Sends queued text as notifies of at most MTU-3 bytes; call every loop().
    void pump();

    // Commands written by the GUI, one line each, for loop() to run.
    bool popCommand(char* out, size_t n);

    bool isConnected() const { return _connected; }
    uint16_t mtu() const     { return _mtu; }
    const char* address() const { return _addr; }
    bool isSubscribed() const   { return _subscribed; }
    uint32_t dropped() const    { return _dropped; }
    uint32_t cmdDropped() const { return _cmdDropped; }   // command lines lost, queue full
    uint32_t connCount() const  { return _connCount; }    // changes on every new connection
    uint32_t sent() const       { return _sent; }     // notifies accepted by NimBLE
    uint32_t busy() const       { return _busy; }     // retries while NimBLE was out of buffers
    uint32_t fails() const      { return _fails; }    // other notify errors (chunk dropped)
    int lastError() const       { return _lastRc; }   // NimBLE rc of the last error, 0 = none
    size_t queued() const       { return _used; }     // bytes waiting in the ring
    float intervalMs() const    { return _itvl * 1.25f; }
    uint16_t latency() const    { return _latency; }
    uint16_t timeoutMs() const  { return _timeout * 10; }
    uint8_t phyTx() const       { return _phyTx; }    // 1 = 1M, 2 = 2M, 0 = not reported yet
    uint8_t phyRx() const       { return _phyRx; }
    int dleResult() const       { return _dleRc; }    // NimBLE rc of the DLE request, 1 = not asked yet
    int phyResult() const       { return _phyRc; }    // 0 = 2M PHY request sent
    // True once after the connection parameters changed (connect or update).
    bool takeParamsChanged();

    // --- used by the NimBLE callbacks (single instance) ---
    void _onConnect(uint16_t conn);
    void _onDisconnect(int reason);
    void _onMtu(uint16_t mtu) { _mtu = mtu; }
    void _onRx(const uint8_t* d, size_t n);
    void _onSubscribe(bool on);
    void _onParams(uint16_t itvl, uint16_t latency, uint16_t timeout);
    void _onPhy(uint8_t tx, uint8_t rx);

private:
    void _pushLine();
    void _maybeAskParams();

    QueueHandle_t _q = nullptr;
    void* _tx = nullptr;               // NimBLECharacteristic*
    volatile bool _connected = false;
    volatile bool _subscribed = false;
    volatile bool _resetTx = false;    // set by NimBLE callbacks, handled in loop()
    char _ring[BLE_TX_RING];           // loop() only
    size_t _head = 0, _used = 0;
    uint32_t _dropped = 0, _sent = 0, _busy = 0, _fails = 0;
    volatile uint16_t _itvl = 0, _latency = 0, _timeout = 0;   // BLE units (1.25 ms, events, 10 ms)
    volatile bool _paramsChanged = false;
    volatile uint32_t _subscribedMs = 0;
    bool _paramsAsked = false;
    volatile uint8_t _phyTx = 0, _phyRx = 0;
    int _dleRc = 1, _phyRc = 1;
    int _lastRc = 0;
    volatile uint16_t _conn = 0xFFFF;  // BLE_HS_CONN_HANDLE_NONE
    volatile uint16_t _mtu = 23;
    char _addr[18] = "";
    char _rxLine[BLE_CMD_LEN];         // NimBLE host task only
    size_t _rxLen = 0;
    bool _rxOverflow = false;          // the line being received is too long
    volatile uint32_t _cmdDropped = 0;
    volatile uint32_t _connCount = 0;
};
