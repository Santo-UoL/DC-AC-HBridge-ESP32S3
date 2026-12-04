#include "BleLink.h"
#include <NimBLEDevice.h>

static BleLink* g_self = nullptr;

class LinkServerCb : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
        // Don't force connection parameters here: Windows may still be doing
        // GATT discovery and can fail it (seen on the smart-dressing GUI).
        (void)server;
        if (g_self) {
            g_self->_onConnect(info.getConnHandle());
            g_self->_onParams(info.getConnInterval(), info.getConnLatency(), info.getConnTimeout());
        }
    }
    void onConnParamsUpdate(NimBLEConnInfo& info) override {
        if (g_self) g_self->_onParams(info.getConnInterval(), info.getConnLatency(), info.getConnTimeout());
    }
    void onPhyUpdate(NimBLEConnInfo& info, uint8_t txPhy, uint8_t rxPhy) override {
        (void)info;
        if (g_self) g_self->_onPhy(txPhy, rxPhy);
    }
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& info, int reason) override {
        (void)server; (void)info;
        if (g_self) g_self->_onDisconnect(reason);
    }
    void onMTUChange(uint16_t mtu, NimBLEConnInfo& info) override {
        (void)info;
        if (g_self) g_self->_onMtu(mtu);
    }
};

class LinkRxCb : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo& info) override {
        (void)info;
        NimBLEAttValue v = chr->getValue();
        if (g_self) g_self->_onRx(v.data(), v.length());
    }
};

class LinkTxCb : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic* chr, NimBLEConnInfo& info, uint16_t subValue) override {
        (void)chr; (void)info;
        if (g_self) g_self->_onSubscribe(subValue & 0x0001);   // bit 0 = notifications
    }
};

static LinkServerCb s_serverCb;
static LinkRxCb     s_rxCb;
static LinkTxCb     s_txCb;

bool BleLink::begin(const char* name) {
    g_self = this;
    _q = xQueueCreate(BLE_CMD_QUEUE, BLE_CMD_LEN);
    if (!_q) return false;

    if (!NimBLEDevice::init(name)) return false;
    // Just Works bonding, no PIN: Windows often won't do GATT discovery on an
    // unbonded LE device. The characteristics themselves need no encryption.
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setMTU(BLE_MTU);
    strncpy(_addr, NimBLEDevice::getAddress().toString().c_str(), sizeof(_addr) - 1);

    NimBLEServer* server = NimBLEDevice::createServer();
    server->setCallbacks(&s_serverCb);
    server->advertiseOnDisconnect(true);

    NimBLEService* svc = server->createService(BLE_NUS_SERVICE);
    NimBLECharacteristic* tx = svc->createCharacteristic(BLE_NUS_TX, NIMBLE_PROPERTY::NOTIFY);
    NimBLECharacteristic* rx = svc->createCharacteristic(
        BLE_NUS_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
    rx->setCallbacks(&s_rxCb);
    tx->setCallbacks(&s_txCb);
    _tx = tx;

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->setName(name);
    adv->addServiceUUID(svc->getUUID());
    adv->enableScanResponse(true);
    return adv->start();
}

void BleLink::_onConnect(uint16_t conn) {
    _conn = conn;
    _connCount = _connCount + 1;
    _connected = true;
}

void BleLink::_onDisconnect(int reason) {
    (void)reason;
    _connected = false;
    _subscribed = false;
    _paramsAsked = false;
    _resetTx = true;
    _mtu = 23;
}

void BleLink::_onSubscribe(bool on) {
    _subscribed = on;
    if (on) _subscribedMs = millis();
    if (!on) _resetTx = true;
}

void BleLink::_onParams(uint16_t itvl, uint16_t latency, uint16_t timeout) {
    _itvl = itvl;
    _latency = latency;
    _timeout = timeout;
    _paramsChanged = true;
}

bool BleLink::takeParamsChanged() {
    if (!_paramsChanged) return false;
    _paramsChanged = false;
    return true;
}

void BleLink::_onPhy(uint8_t tx, uint8_t rx) {
    _phyTx = tx;
    _phyRx = rx;
    _paramsChanged = true;
}

// Make the link use less air time. Without data length extension a 156-byte
// telemetry line goes out as 7 link-layer packets of 27 bytes; when the PC's
// radio is shared (seen with a Bluetooth mouse on the same adapter) it skips
// most of our connection events, the notifies wait for buffers and the GUI
// gets a line every ~2 s. With DLE a line is one packet; 2M PHY halves its
// air time; a shorter interval gives more chances per second.
// Asking during GATT discovery can make Windows fail it, so this runs once,
// a while after the GUI subscribed. The PC may refuse any of it.
void BleLink::_maybeAskParams() {
    if (_paramsAsked || !_connected || !_subscribed) return;
    if (millis() - _subscribedMs < BLE_PARAMS_DELAY_MS) return;
    _paramsAsked = true;
    NimBLEServer* server = NimBLEDevice::getServer();
    _dleRc = ble_gap_set_data_len(_conn, BLE_DLE_OCTETS, (BLE_DLE_OCTETS + 14) * 8);
    _phyRc = server->updatePhy(_conn, BLE_GAP_LE_PHY_1M_MASK | BLE_GAP_LE_PHY_2M_MASK,
                               BLE_GAP_LE_PHY_1M_MASK | BLE_GAP_LE_PHY_2M_MASK, 0) ? 0 : -1;
    server->updateConnParams(_conn, BLE_ITVL_MIN, BLE_ITVL_MAX, 0, BLE_SUP_TIMEOUT);
}

void BleLink::_onRx(const uint8_t* d, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const char c = (char)d[i];
        if (c == '\r' || c == '\n') {
            _pushLine();
        } else if (_rxLen < sizeof(_rxLine) - 1) {
            _rxLine[_rxLen++] = c;
        } else {
            _rxOverflow = true;   // never run a cut-off command (a setpoint could change)
        }
    }
    _pushLine();   // a write without a newline is one whole command
}

void BleLink::_pushLine() {
    if (!_rxLen && !_rxOverflow) return;
    char buf[BLE_CMD_LEN];
    if (_rxOverflow) {
        strcpy(buf, BLE_CMD_TOO_LONG);
    } else {
        _rxLine[_rxLen] = '\0';
        memcpy(buf, _rxLine, _rxLen + 1);
    }
    if (xQueueSend(_q, buf, 0) != pdTRUE) _cmdDropped = _cmdDropped + 1;
    _rxLen = 0;
    _rxOverflow = false;
}

bool BleLink::popCommand(char* out, size_t n) {
    if (!_q || n < BLE_CMD_LEN) return false;
    return xQueueReceive(_q, out, 0) == pdTRUE;
}

void BleLink::send(const char* s, size_t n) {
    if (_resetTx) { _resetTx = false; _head = _used = 0; }
    if (!_connected || !_subscribed || !n) return;
    if (n > BLE_TX_RING - _used) {   // no room: drop the whole write, keep lines intact
        _dropped++;
        return;
    }
    size_t tail = (_head + _used) % BLE_TX_RING;
    for (size_t i = 0; i < n; i++) {
        _ring[tail] = s[i];
        tail = (tail + 1) % BLE_TX_RING;
    }
    _used += n;
    pump();
}

void BleLink::pump() {
    _maybeAskParams();
    if (_resetTx) { _resetTx = false; _head = _used = 0; }
    if (!_used || !_tx) return;
    if (!_connected || !_subscribed) { _head = _used = 0; return; }
    const uint16_t attr = static_cast<NimBLECharacteristic*>(_tx)->getHandle();
    const uint16_t mtu = _mtu;
    size_t chunk = mtu > 3 ? mtu - 3 : 20;
    uint8_t buf[BLE_MTU];
    if (chunk > sizeof(buf)) chunk = sizeof(buf);
    for (int k = 0; k < BLE_TX_PER_PUMP && _used; k++) {
        const size_t len = _used < chunk ? _used : chunk;
        for (size_t j = 0; j < len; j++) buf[j] = (uint8_t)_ring[(_head + j) % BLE_TX_RING];
        // The data is copied into an mbuf right now (not read back from the
        // characteristic later). Out of buffers: keep the chunk, retry on the
        // next pump(). Any other error: drop the chunk so the link can't stall.
        os_mbuf* om = ble_hs_mbuf_from_flat(buf, len);
        int rc = om ? ble_gattc_notify_custom(_conn, attr, om) : BLE_HS_ENOMEM;   // frees om
        if (rc == BLE_HS_ENOMEM) {   // controller still busy with earlier chunks
            _busy++;
            break;
        }
        if (rc != 0) {
            _fails++;
            _lastRc = rc;
        } else {
            _sent++;
        }
        _head = (_head + len) % BLE_TX_RING;
        _used -= len;
    }
}
