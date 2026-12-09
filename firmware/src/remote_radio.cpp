// Ported from Harmonizer src/smart_hub.cpp and src/config/smart_hub.cpp
// (soaresbrun0/Harmonizer, AGPL-3.0).
#include "remote_radio.h"

#include <Arduino.h>
#include <esp_random.h>
#include <Preferences.h>
#include <RF24.h>
#include <SPI.h>

#include "board.h"
#include "hubbo/api/remote_port.h"
#include "console.h"

namespace hubbo::fw {

namespace {

// Abandon a partial exchange after silence and resume channel discovery.
constexpr uint32_t kPairingSilenceMs = 2000;
constexpr const char *kPrefsNamespace = "hubbo-radio";
constexpr const char *kPrefsEndpoint = "endpoint";
constexpr const char *kPrefsChannel = "channel";
constexpr const char *kPrefsAddress = "address";

RF24 radio(board::nrf24::kCe, board::nrf24::kCsn);

bool loadEndpoint(RadioEndpoint *out) {
    Preferences prefs;
    if (!prefs.begin(kPrefsNamespace, true)) {
        return false;  // namespace doesn't exist yet
    }
    RadioEndpoint endpoint;
    if (prefs.isKey(kPrefsEndpoint)) {
        const uint64_t packed = prefs.getULong64(kPrefsEndpoint);
        endpoint = {static_cast<uint8_t>(packed >> 40), packed & 0xFFFFFFFFFFULL};
    } else {
        endpoint.channel = prefs.getUChar(kPrefsChannel, 0xFF);
        endpoint.address = prefs.getULong64(kPrefsAddress, 0);
    }
    prefs.end();
    if (!endpoint.isValid()) {
        return false;
    }
    *out = endpoint;
    return true;
}

void saveEndpoint(const RadioEndpoint &endpoint) {
    Preferences prefs;
    prefs.begin(kPrefsNamespace, false);
    const uint64_t packed = (static_cast<uint64_t>(endpoint.channel) << 40) | endpoint.address;
    if (!prefs.putULong64(kPrefsEndpoint, packed)) con.println("radio: failed to save paired endpoint");
    prefs.end();
}

void eraseEndpoint() {
    Preferences prefs;
    prefs.begin(kPrefsNamespace, false);
    prefs.clear();
    prefs.end();
}

}  // namespace

bool RadioEndpoint::isValid() const {
    return hubbo::api::isValidRemoteEndpoint({channel, address});
}

void RemoteRadio::persistEndpoint(const RadioEndpoint &endpoint, bool erase) {
    if (erase) {
        eraseEndpoint();
    } else {
        saveEndpoint(endpoint);
    }
}

void RemoteRadio::persist(const RadioEndpoint &endpoint, bool erase) {
    if (persist_ != nullptr) {
        persist_(endpoint, erase);
    } else {
        persistEndpoint(endpoint, erase);
    }
}

uint32_t RemoteRadio::scanRemainingMs(uint32_t nowMs) const {
    if (state_ != api::RadioState::Scanning) {
        return 0;
    }
    const uint32_t elapsed = nowMs - scanStartedMs_;
    return elapsed >= scanTimeoutMs_ ? 0 : scanTimeoutMs_ - elapsed;
}

uint8_t RemoteRadio::scanChannel() const {
    return remote::kPairingChannels[channelIndex_];
}

bool RemoteRadio::begin(config::RadioPower power) {
    if (state_ != api::RadioState::NotReady) {
        return true;
    }
    SPI.begin(board::nrf24::kSck, board::nrf24::kMiso, board::nrf24::kMosi, board::nrf24::kCsn);
    if (!radio.begin(&SPI)) {
        con.println("radio: nRF24L01+ not responding");
        return false;
    }
    radio.setDataRate(RF24_2MBPS);
    radio.enableDynamicPayloads();
    radio.enableAckPayload();
    radio.setCRCLength(RF24_CRC_16);
    applyPower(power);
    hasRpd_ = radio.isPVariant();
    state_ = api::RadioState::Idle;
    con.printf("radio: nRF24L01+ ready (%s, power %s)\n", hasRpd_ ? "+ variant" : "non-+",
               config::radioPowerName(power));

    RadioEndpoint saved;
    if (loadEndpoint(&saved)) {
        listen(saved);
    } else {
        con.println("radio: no endpoint saved. Send `pair`, then hold Menu + Mute on the remote");
    }
    return true;
}

void RemoteRadio::loop(uint32_t nowMs) {
    switch (state_) {
        case api::RadioState::NotReady:
        case api::RadioState::Idle:
            break;
        case api::RadioState::Scanning:
            scanStep(nowMs);
            break;
        case api::RadioState::Listening:
            drain();
            break;
    }
}

void RemoteRadio::applyPower(config::RadioPower power) {
    static constexpr uint8_t kLevels[] = {RF24_PA_MIN, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX};
    radio.setPALevel(kLevels[static_cast<uint8_t>(power)], true);
    power_ = power;
}

void RemoteRadio::setPower(config::RadioPower power) {
    if (state_ == api::RadioState::NotReady || power == power_) {
        return;
    }
    // W_REGISTER is for standby only (datasheet): drop out of RX around it.
    const bool listening = state_ == api::RadioState::Listening || state_ == api::RadioState::Scanning;
    if (listening) {
        radio.ce(LOW);
    }
    applyPower(power);
    if (listening) {
        radio.ce(HIGH);
    }
    con.printf("radio: power %s\n", config::radioPowerName(power));
}

// --- Listening -----------------------------------------------------------

void RemoteRadio::listen(const RadioEndpoint &endpoint) {
    // Data rate, dynamic payloads and CRC are set once in begin().
    radio.setChannel(endpoint.channel);
    radio.openReadingPipe(1, endpoint.address & 0xFFFFFFFF00ULL);
    radio.openReadingPipe(2, endpoint.address & 0xFFFFFFFFFFULL);
    radio.startListening();
    endpoint_ = endpoint;
    state_ = api::RadioState::Listening;
    con.printf("radio: listening on channel %u, address 0x%010llX\n",
                  static_cast<unsigned>(endpoint.channel),
                  static_cast<unsigned long long>(endpoint.address));
}

void RemoteRadio::stopListening() {
    radio.stopListening();
    for (uint8_t pipe = 0; pipe < 3; ++pipe) radio.closeReadingPipe(pipe);
    radio.flush_rx();
    state_ = api::RadioState::Idle;
    sink_.onListeningStopped();
}

remote::Signal RemoteRadio::readSignal() const {
#ifdef HUBBO_REMOTE_LOG
    if (!hasRpd_) {
        return remote::Signal::Unknown;
    }
    return radio.testRPD() ? remote::Signal::Strong : remote::Signal::Weak;  // one register read
#else
    return remote::Signal::Unknown;  // only the remote log uses it
#endif
}

void RemoteRadio::drain() {
    uint8_t pipe = 0;
    bool signalRead = false;  // RPD latches on the newest packet: one read per pass serves them all
    remote::Signal signal = remote::Signal::Unknown;
    while (radio.available(&pipe)) {
        uint8_t bytes[32];
        const uint8_t length = radio.getDynamicPayloadSize();
        if (length == 0 || length > sizeof(bytes)) {
            continue;  // RF24 already flushed a corrupt payload
        }
        radio.read(bytes, length);
        const uint32_t readUs = micros();
        if (!signalRead) {
            signal = readSignal();
            signalRead = true;
        }
        payloadCount_++;
        lastPayloadMs_ = millis();
        sink_.onRadioPayload(bytes, length, pipe, readUs, signal);
    }
}

void RemoteRadio::forgetEndpoint() {
    if (state_ == api::RadioState::Scanning) {
        stopScan();
    }
    if (state_ == api::RadioState::Listening) {
        stopListening();
    }
    endpoint_ = {};
    if (state_ != api::RadioState::NotReady) {
        persist(endpoint_, true);
    }
    con.println("radio: remote endpoint forgotten");
}

bool RemoteRadio::setEndpoint(const RadioEndpoint &endpoint) {
    if (state_ == api::RadioState::NotReady || !endpoint.isValid()) {
        return false;
    }
    if (state_ == api::RadioState::Scanning) {
        stopScan();
    }
    if (state_ == api::RadioState::Listening) {
        stopListening();  // releases held buttons (PayloadSink::onListeningStopped)
    }
    persist(endpoint, false);
    listen(endpoint);
    return true;
}

// --- Direct pairing --------------------------------------------------------

void RemoteRadio::beginPairingAttempt() {
    // Use a fresh prefix even when restarting after a partial exchange.
    uint32_t prefix;
    do {
        prefix = esp_random();
    } while (prefix == (endpoint_.address >> 8) || prefix == (pairing_.address() >> 8) ||
             prefix == (remote::kPairingAddress >> 8));
    pairing_ = remote::Pairing((static_cast<uint64_t>(prefix) << 8) | 0x31, esp_random());
    radio.flush_rx();
    radio.flush_tx();
    radio.setChannel(scanChannel());
    radio.openReadingPipe(0, remote::kPairingAddress);
    radio.openReadingPipe(1, pairing_.address());
    radio.openReadingPipe(2, pairing_.address() & 0xFFFFFFFF00ULL);
    radio.startListening();
}

bool RemoteRadio::startScan(uint32_t nowMs, uint32_t timeoutMs) {
    if (state_ == api::RadioState::NotReady || state_ == api::RadioState::Scanning) return false;
    if (state_ == api::RadioState::Listening) stopListening();
    channelIndex_ = 0;
    scanStartedMs_ = lastScanStepMs_ = nowMs;
    scanTimeoutMs_ = timeoutMs;
    beginPairingAttempt();
    state_ = api::RadioState::Scanning;
    con.println("radio: pairing open. Hold Menu + Mute on the remote for five seconds");
    return true;
}

void RemoteRadio::stopScan() {
    if (state_ == api::RadioState::Scanning) finishScan(api::ScanState::Stopped);
}

void RemoteRadio::finishScan(api::ScanState result) {
    radio.stopListening();
    for (uint8_t pipe = 0; pipe < 3; ++pipe) radio.closeReadingPipe(pipe);
    radio.flush_rx();
    radio.flush_tx();
    state_ = api::RadioState::Idle;
    lastScanResult_ = result;
    if (result == api::ScanState::Found) {
        endpoint_ = {scanChannel(), pairing_.address()};
        persist(endpoint_, false);
        con.println("radio: remote paired");
    } else {
        con.println(result == api::ScanState::Stopped ? "radio: pairing stopped" : "radio: pairing timed out");
    }
    if (endpoint_.isValid()) listen(endpoint_);
}

void RemoteRadio::scanStep(uint32_t nowMs) {
    if (nowMs - scanStartedMs_ >= scanTimeoutMs_) {
        finishScan(api::ScanState::TimedOut);
        return;
    }

    uint8_t pipe;
    while (radio.available(&pipe)) {
        uint8_t bytes[32];
        const uint8_t length = radio.getDynamicPayloadSize();
        if (!length || length > sizeof(bytes)) continue;
        radio.read(bytes, length);
        const uint32_t readUs = micros();
        // Advance only if hardware actually queued the reply for the next poll.
        auto next = pairing_;
        remote::PairReply reply;
        using Action = remote::Pairing::Action;
        const auto action = next.receive(pipe, bytes, length, reply);
        if (action == Action::Reply) {
            radio.flush_tx();  // replace any uncollected retry
            if (radio.writeAckPayload(pipe, reply.bytes, reply.length)) {
                pairing_ = next;
                lastScanStepMs_ = nowMs;
            }
        } else if (action == Action::Complete || action == Action::Button) {
            const auto signal = readSignal();
            finishScan(api::ScanState::Found);
            if (action == Action::Button) {
                ++payloadCount_;
                lastPayloadMs_ = nowMs;
                sink_.onRadioPayload(bytes, length, 2, readUs, signal);  // endpoint is normal pipe 2
            }
            return;
        }
    }

    const uint32_t dwell = pairing_.active() ? kPairingSilenceMs : remote::kPairingDwellMs;
    if (nowMs - lastScanStepMs_ < dwell) return;
    lastScanStepMs_ = nowMs;
    channelIndex_ = (channelIndex_ + 1) % sizeof(remote::kPairingChannels);
    if (pairing_.active()) {
        radio.stopListening();
        beginPairingAttempt();
    } else {
        radio.ce(LOW);
        radio.setChannel(scanChannel());
        radio.ce(HIGH);
    }
}

}  // namespace hubbo::fw
