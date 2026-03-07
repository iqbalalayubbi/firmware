#include "SecurityUtils.h"
#include "DebugConfiguration.h"
#include "NodeDB.h"
#include "configuration.h"
#include <cstring>

#ifdef ARCH_ESP32
#include <Preferences.h>
#endif

// ============================================================
// Global instance
// ============================================================
FrameCounterManager frameCounterMgr;

// ============================================================
// HMAC-SHA256 Implementation (RFC 2104)
// ============================================================
#define SHA256_BLOCK_SIZE  64
#define SHA256_DIGEST_SIZE 32

void computeHmacSha256(const uint8_t *key, size_t keyLen,
                       const uint8_t *data, size_t dataLen,
                       uint8_t *output)
{
    uint8_t keyBlock[SHA256_BLOCK_SIZE];
    uint8_t iPad[SHA256_BLOCK_SIZE];
    uint8_t oPad[SHA256_BLOCK_SIZE];
    uint8_t innerDigest[SHA256_DIGEST_SIZE];
    SHA256 sha;

    if (keyLen > SHA256_BLOCK_SIZE) {
        sha.reset();
        sha.update(key, keyLen);
        sha.finalize(keyBlock, SHA256_DIGEST_SIZE);
        memset(keyBlock + SHA256_DIGEST_SIZE, 0, SHA256_BLOCK_SIZE - SHA256_DIGEST_SIZE);
    } else {
        memcpy(keyBlock, key, keyLen);
        memset(keyBlock + keyLen, 0, SHA256_BLOCK_SIZE - keyLen);
    }

    for (int i = 0; i < SHA256_BLOCK_SIZE; i++) {
        iPad[i] = keyBlock[i] ^ 0x36;
        oPad[i] = keyBlock[i] ^ 0x5C;
    }

    sha.reset();
    sha.update(iPad, SHA256_BLOCK_SIZE);
    sha.update(data, dataLen);
    sha.finalize(innerDigest, SHA256_DIGEST_SIZE);

    sha.reset();
    sha.update(oPad, SHA256_BLOCK_SIZE);
    sha.update(innerDigest, SHA256_DIGEST_SIZE);
    sha.finalize(output, SHA256_DIGEST_SIZE);

    // Clear sensitive data from stack
    memset(keyBlock, 0, sizeof(keyBlock));
    memset(iPad, 0, sizeof(iPad));
    memset(oPad, 0, sizeof(oPad));
    memset(innerDigest, 0, sizeof(innerDigest));
}

// ============================================================
// Constant-time comparison
// ============================================================
bool constantTimeCompare(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t result = 0;
    for (size_t i = 0; i < len; i++) {
        result |= a[i] ^ b[i];
    }
    return (result == 0);
}

// ============================================================
// Build HMAC input: [id:4][from:4][to:4][ciphertext:N][fc:4]
// ============================================================
void buildHmacInput(uint32_t id, uint32_t from, uint32_t to,
                    const uint8_t *ciphertext, size_t ctLen,
                    uint32_t frameCounter,
                    uint8_t *outputBuf, size_t *outputLen)
{
    size_t offset = 0;
    memcpy(outputBuf + offset, &id, sizeof(uint32_t));    offset += 4;
    memcpy(outputBuf + offset, &from, sizeof(uint32_t));  offset += 4;
    memcpy(outputBuf + offset, &to, sizeof(uint32_t));    offset += 4;
    memcpy(outputBuf + offset, ciphertext, ctLen);        offset += ctLen;
    memcpy(outputBuf + offset, &frameCounter, sizeof(uint32_t)); offset += 4;
    *outputLen = offset;
}

// ============================================================
// Encode: [FC:4][ciphertext:N][HMAC:8]
// ============================================================
void encodeSecurePayload(uint32_t fc, const uint8_t *ciphertext, size_t ctLen,
                         const uint8_t *hmacTag,
                         uint8_t *outputBuf, size_t *outputLen)
{
    size_t offset = 0;
    memcpy(outputBuf + offset, &fc, sizeof(uint32_t));        offset += 4;
    memcpy(outputBuf + offset, ciphertext, ctLen);            offset += ctLen;
    memcpy(outputBuf + offset, hmacTag, SECURE_HMAC_TAG_SIZE); offset += SECURE_HMAC_TAG_SIZE;
    *outputLen = offset;
}

// ============================================================
// Decode: [FC:4][ciphertext:N][HMAC:8]
// ============================================================
bool decodeSecurePayload(const uint8_t *inputBuf, size_t inputLen,
                         uint32_t *fc, const uint8_t **ciphertextPtr, size_t *ctLen,
                         const uint8_t **hmacTagPtr)
{
    if (inputLen < SECURE_OVERHEAD) return false;
    memcpy(fc, inputBuf, sizeof(uint32_t));
    *ciphertextPtr = inputBuf + SECURE_FC_SIZE;
    *ctLen = inputLen - SECURE_OVERHEAD;
    *hmacTagPtr = inputBuf + inputLen - SECURE_HMAC_TAG_SIZE;
    return true;
}

// ============================================================
// Format bytes as hex string: "a3 7f d2 91"
// ============================================================
void formatBytesHex(const uint8_t *bytes, size_t numBytes, char *outBuf)
{
    for (size_t i = 0; i < numBytes; i++) {
        sprintf(outBuf + i * 3, "%02x ", bytes[i]);
    }
    if (numBytes > 0) outBuf[numBytes * 3 - 1] = '\0';
    else outBuf[0] = '\0';
}

// ============================================================
// FrameCounterManager
// ============================================================

FrameCounterManager::FrameCounterManager()
{
    reset();
}

void FrameCounterManager::reset()
{
    memset(txCounters, 0, sizeof(txCounters));
    memset(lastSavedTx, 0, sizeof(lastSavedTx));
    rxCounters.clear();
    rxUpdatesSinceLastSave = 0;
}

uint32_t FrameCounterManager::getAndIncrementTx(uint8_t channelIndex)
{
    if (channelIndex >= MAX_NUM_CHANNELS) {
        LOG_ERROR("Invalid channel index %d", channelIndex);
        return 0;
    }
    return txCounters[channelIndex]++;
}

uint32_t FrameCounterManager::getTxCounter(uint8_t channelIndex) const
{
    if (channelIndex >= MAX_NUM_CHANNELS) return 0;
    return txCounters[channelIndex];
}

int64_t FrameCounterManager::getLastRxCounter(uint32_t nodeId, uint8_t channelIndex) const
{
    uint64_t key = makeRxKey(nodeId, channelIndex);
    auto it = rxCounters.find(key);
    if (it == rxCounters.end()) return -1;
    return static_cast<int64_t>(it->second);
}

bool FrameCounterManager::validateAndUpdateRx(uint32_t nodeId, uint8_t channelIndex, uint32_t fc)
{
    uint64_t key = makeRxKey(nodeId, channelIndex);
    auto it = rxCounters.find(key);
    if (it == rxCounters.end()) {
        // Bootstrap: first time seeing this node/channel, accept any FC
        rxCounters[key] = fc;
        SC_LOG("Bootstrap FC=%u for node 0x%x ch=%d", fc, nodeId, channelIndex);
        return true;
    }
    uint32_t lastFC = it->second;
    if (fc > lastFC && fc <= lastFC + FRAME_COUNTER_WINDOW) {
        it->second = fc;
        maybeSaveRxToNVS();
        return true;
    }
    SC_LOG("FC REJECTED: received=%u, last=%u, node=0x%x, ch=%d",
           fc, lastFC, nodeId, channelIndex);
    return false;
}

// ============================================================
// HMAC Key Access — reads from config.security.hmac_key
// ============================================================

const uint8_t* FrameCounterManager::getHmacKey() const
{
    // config is a global variable (meshtastic_Config) defined in NodeDB
    // config.security.hmac_key is the protobuf field added in TAHAP 1
    if (!isHmacKeyConfigured()) return nullptr;
    return config.security.hmac_key.bytes;
}

bool FrameCounterManager::isHmacKeyConfigured() const
{
    if (config.security.hmac_key.size == 0) return false;
    // Check if all zeros
    for (size_t i = 0; i < config.security.hmac_key.size; i++) {
        if (config.security.hmac_key.bytes[i] != 0) return true;
    }
    return false;
}

// ============================================================
// NVS Persistence (ESP32 only)
// ============================================================

#ifdef ARCH_ESP32

void FrameCounterManager::saveToNVS()
{
    Preferences preferences;
    preferences.begin("sc_fc", false); // namespace "sc_fc", read-write
    for (int i = 0; i < MAX_NUM_CHANNELS; i++) {
        char key[8];
        snprintf(key, sizeof(key), "tx_ch%d", i);
        preferences.putUInt(key, txCounters[i]);
        lastSavedTx[i] = txCounters[i];
    }
    preferences.end();
    SC_LOG("TX counters saved to NVS");
}

void FrameCounterManager::loadFromNVS()
{
    Preferences preferences;
    preferences.begin("sc_fc", true); // read-only
    for (int i = 0; i < MAX_NUM_CHANNELS; i++) {
        char key[8];
        snprintf(key, sizeof(key), "tx_ch%d", i);
        uint32_t saved = preferences.getUInt(key, 0);
        // Add guard value to handle crash before last save
        txCounters[i] = saved + FC_NVS_GUARD_VALUE;
        lastSavedTx[i] = txCounters[i];
    }
    preferences.end();
    SC_LOG("TX counters loaded from NVS (with guard +%d)", FC_NVS_GUARD_VALUE);

    // Immediately persist guarded values so that repeated crashes/restarts
    // always advance the TX counter instead of reusing the same base value.
    saveToNVS();

    // Also restore RX counters to maintain anti-replay protection across reboots
    loadRxFromNVS();
}

void FrameCounterManager::maybeSaveToNVS(uint8_t channelIndex)
{
    if (channelIndex >= MAX_NUM_CHANNELS) return;
    // Save when counter has advanced FC_NVS_SAVE_INTERVAL since last save
    if (txCounters[channelIndex] - lastSavedTx[channelIndex] >= FC_NVS_SAVE_INTERVAL) {
        saveToNVS();
    }
}

void FrameCounterManager::saveRxToNVS()
{
    Preferences preferences;
    preferences.begin("sc_rx", false); // namespace "sc_rx", read-write
    uint32_t count = 0;
    for (auto &entry : rxCounters) {
        char kkey[8], vkey[8];
        snprintf(kkey, sizeof(kkey), "k%u", count);
        snprintf(vkey, sizeof(vkey), "v%u", count);
        preferences.putULong64(kkey, entry.first);
        preferences.putUInt(vkey, entry.second);
        count++;
    }
    preferences.putUInt("n", count);
    preferences.end();
    rxUpdatesSinceLastSave = 0;
    SC_LOG("RX counters saved to NVS (%u entries)", count);
}

void FrameCounterManager::loadRxFromNVS()
{
    Preferences preferences;
    preferences.begin("sc_rx", true); // read-only
    uint32_t count = preferences.getUInt("n", 0);
    for (uint32_t i = 0; i < count; i++) {
        char kkey[8], vkey[8];
        snprintf(kkey, sizeof(kkey), "k%u", i);
        snprintf(vkey, sizeof(vkey), "v%u", i);
        uint64_t k = preferences.getULong64(kkey, 0);
        uint32_t v = preferences.getUInt(vkey, 0);
        if (k != 0) rxCounters[k] = v;
    }
    preferences.end();
    SC_LOG("RX counters loaded from NVS (%u entries)", count);
}

void FrameCounterManager::maybeSaveRxToNVS()
{
    rxUpdatesSinceLastSave++;
    if (rxUpdatesSinceLastSave >= FC_RX_NVS_SAVE_INTERVAL) {
        saveRxToNVS();
    }
}

void FrameCounterManager::clearNVS()
{
    Preferences preferences;
    preferences.begin("sc_fc", false);
    preferences.clear();
    preferences.end();
    preferences.begin("sc_rx", false);
    preferences.clear();
    preferences.end();
    SC_LOG("NVS frame counters cleared");
}

#else
// Non-ESP32 platforms: no-op implementations
void FrameCounterManager::saveToNVS() {}
void FrameCounterManager::loadFromNVS() {}
void FrameCounterManager::maybeSaveToNVS(uint8_t) {}
void FrameCounterManager::saveRxToNVS() {}
void FrameCounterManager::loadRxFromNVS() {}
void FrameCounterManager::maybeSaveRxToNVS() {}
void FrameCounterManager::clearNVS() {}
#endif
