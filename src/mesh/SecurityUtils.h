#pragma once

#include <cstdint>
#include <cstring>
#include <unordered_map>
#include "mesh-pb-constants.h"

// ============================================================
// SecureChannel Constants
// ============================================================
#define SECURE_FC_SIZE        4      // Frame counter: 4 bytes (uint32_t LE)
#define SECURE_OVERHEAD       SECURE_FC_SIZE // 4 bytes overhead
#define FRAME_COUNTER_WINDOW    16384  // LoRaWAN standard window size
#define FC_NVS_GUARD_VALUE      16     // Guard value added when loading TX counters from NVS
#define FC_NVS_SAVE_INTERVAL    8      // Save TX counters to NVS every N packets sent
#define FC_RX_NVS_SAVE_INTERVAL 4      // Save RX counters to NVS every N packets received
#define FC_OVERRIDE_SENTINEL     0x80000000UL // If set in tx_after, lower 31 bits carry FC override value

// ============================================================
// Custom Log Macro — bypasses Meshtastic log level filter
// Uses ::printf() which writes directly to stdout on Portduino
// and Serial on ESP32, regardless of LogLevel setting
// ============================================================
#ifdef ARCH_PORTDUINO
  #define SC_LOG(fmt, ...) ::printf("[SC] " fmt "\n", ##__VA_ARGS__)
#else
  #define SC_LOG(fmt, ...) LOG_WARN("[SC] " fmt, ##__VA_ARGS__)
#endif

// ============================================================
// SecureChannel Payload Encode/Decode
// ============================================================

void encodeSecurePayload(uint32_t fc, const uint8_t *ciphertext, size_t ctLen,
                         uint8_t *outputBuf, size_t *outputLen);

bool decodeSecurePayload(const uint8_t *inputBuf, size_t inputLen,
                         uint32_t *fc, const uint8_t **ciphertextPtr, size_t *ctLen);

void formatBytesHex(const uint8_t *bytes, size_t numBytes, char *outBuf);

// ============================================================
// Frame Counter Manager
// ============================================================

class FrameCounterManager
{
  public:
    FrameCounterManager();

    // --- TX Counter ---
    uint32_t getAndIncrementTx(uint8_t channelIndex);
    uint32_t getTxCounter(uint8_t channelIndex) const;
    void setTxOverride(uint8_t channelIndex, uint32_t overrideValue);
    void clearTxOverride(uint8_t channelIndex);

    // --- RX Counter ---
    bool validateAndUpdateRx(uint32_t nodeId, uint8_t channelIndex, uint32_t fc);
    int64_t getLastRxCounter(uint32_t nodeId, uint8_t channelIndex) const;

    // --- NVS Persistence (ESP32 only) ---
    void saveToNVS();                      // Save all TX counters to NVS flash
    void loadFromNVS();                    // Load TX+RX counters from NVS on boot
    void maybeSaveToNVS(uint8_t channelIndex); // Save TX if interval reached

    void saveRxToNVS();                    // Save all RX counters to NVS flash
    void loadRxFromNVS();                  // Load RX counters from NVS on boot
    void maybeSaveRxToNVS();              // Save RX if interval reached

    // --- Reset ---
    void reset();
    void clearNVS();                       // Erase all FC data from NVS flash

  private:
    uint32_t txCounters[MAX_NUM_CHANNELS];
    uint32_t lastSavedTx[MAX_NUM_CHANNELS]; // Last TX value saved to NVS
    uint32_t txOverrideValue[MAX_NUM_CHANNELS];
    bool txOverrideActive[MAX_NUM_CHANNELS];
    std::unordered_map<uint64_t, uint32_t> rxCounters;
    uint32_t rxUpdatesSinceLastSave;        // Counter for RX NVS save interval

    static uint64_t makeRxKey(uint32_t nodeId, uint8_t channelIndex)
    {
        return (static_cast<uint64_t>(nodeId) << 8) | channelIndex;
    }
};

extern FrameCounterManager frameCounterMgr;
