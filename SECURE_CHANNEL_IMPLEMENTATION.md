# Detail Implementasi Secure Channel Message

## Firmware Meshtastic — Frame Counter + HMAC-SHA256

---

## Daftar Isi

1. [Ringkasan Sistem](#1-ringkasan-sistem)
2. [Arsitektur Encrypt-then-MAC](#2-arsitektur-encrypt-then-mac)
3. [Wire Format](#3-wire-format)
4. [File yang Dimodifikasi](#4-file-yang-dimodifikasi)
5. [Detail Implementasi: HMAC-SHA256](#5-detail-implementasi-hmac-sha256)
6. [Detail Implementasi: Frame Counter](#6-detail-implementasi-frame-counter)
7. [Detail Implementasi: Payload Encode/Decode](#7-detail-implementasi-payload-encodedecode)
8. [Detail Implementasi: Integrasi Router](#8-detail-implementasi-integrasi-router)
9. [Detail Implementasi: AdminModule (Write-Only Key)](#9-detail-implementasi-adminmodule-write-only-key)
10. [Detail Implementasi: NVS Persistence](#10-detail-implementasi-nvs-persistence)
11. [Detail Implementasi: Lifecycle Integration](#11-detail-implementasi-lifecycle-integration)
12. [Konstanta dan Konfigurasi](#12-konstanta-dan-konfigurasi)
13. [Skenario Pengujian](#13-skenario-pengujian)
14. [Batasan dan Catatan](#14-batasan-dan-catatan)

---

## 1. Ringkasan Sistem

Sistem Secure Channel menambahkan **dua mekanisme keamanan** di atas enkripsi AES-CTR yang sudah ada pada firmware Meshtastic:

| Mekanisme | Tujuan |
|-----------|--------|
| **Frame Counter (FC)** | Pencegahan replay attack |
| **HMAC-SHA256** | Jaminan integritas dan autentikasi pesan |

**Pendekatan:** Encrypt-then-MAC (EtM) — plaintext dienkripsi lebih dulu dengan AES-CTR, kemudian ciphertext dibungkus dengan FC dan HMAC tag. Kunci HMAC **terpisah** dari PSK (Pre-Shared Key) dan bersifat **write-only**.

---

## 2. Arsitektur Encrypt-then-MAC

### Alur Pengirim (TX Path)

```
plaintext = pb_encode(Data struct)
ciphertext = AES-CTR-Encrypt(PSK, from, id, plaintext)
fc = getAndIncrementTx(channelIndex)
hmac_input = [id:4][from:4][to:4][ciphertext:N][fc:4]
tag = truncate(HMAC-SHA256(hmac_key, hmac_input), 8 bytes)
wire = [fc:4][ciphertext:N][tag:8]
```

### Alur Penerima (RX Path)

```
Parse wire → fc, ciphertext, tag
Recompute HMAC → constant-time compare → GAGAL? tolak (DECODE_FATAL)
Validasi FC (> lastFC AND <= lastFC + 16384) → REPLAY? tolak (DECODE_FAILURE)
plaintext = AES-CTR-Decrypt(PSK, from, id, ciphertext)
Data struct = pb_decode(plaintext)
```

### Keuntungan EtM

- Verifikasi integritas **sebelum** dekripsi (hemat komputasi jika HMAC gagal)
- Ciphertext tidak pernah dimodifikasi saat proses verifikasi
- Konstruksi yang direkomendasikan kriptografi modern (Bellare & Namprempre, 2000)

---

## 3. Wire Format

Format `p->encrypted.bytes` setelah Secure Channel:

```
Offset  | Ukuran  | Isi
--------|---------|------------------------------------------
0       | 4 byte  | Frame Counter (uint32_t, little-endian)
4       | N byte  | Ciphertext (AES-CTR encrypted serialized Data)
4+N     | 8 byte  | HMAC Tag (truncated HMAC-SHA256, 8 byte pertama)
--------|---------|------------------------------------------
Total   | N+12    | Secure Channel Payload
```

**HMAC Input Layout:**

```
[packet_id:4 LE][from:4 LE][to:4 LE][ciphertext:N][frame_counter:4 LE]
Total: 16 + N byte
```

---

## 4. File yang Dimodifikasi

| File | Perubahan |
|------|-----------|
| `protobufs/meshtastic/config.proto` | Tambah field `hmac_key = 9` di `SecurityConfig` |
| `src/mesh/generated/meshtastic/config.pb.h` | Generate typedef dan struct untuk `hmac_key` (32 byte) |
| `src/mesh/generated/meshtastic/config.pb.cpp` | Generate field descriptor untuk `hmac_key` |
| `src/mesh/SecurityUtils.h` | Header: deklarasi `FrameCounterManager`, fungsi HMAC, konstanta |
| `src/mesh/SecurityUtils.cpp` | Implementasi: HMAC-SHA256, frame counter, NVS persistence |
| `src/mesh/Router.cpp` | Integrasi SC di `perhapsEncode()` dan `perhapsDecode()` |
| `src/modules/AdminModule.cpp` | Write-only handling untuk `hmac_key` |
| `src/platform/esp32/main-esp32.cpp` | Load frame counter dari NVS saat boot |
| `src/sleep.cpp` | Save frame counter ke NVS sebelum deep sleep |

---

## 5. Detail Implementasi: HMAC-SHA256

**File:** `src/mesh/SecurityUtils.cpp` (line 20–63)

### 5.1 `computeHmacSha256()`

Implementasi RFC 2104 dengan SHA-256 (block size 64 byte, digest 32 byte):

```cpp
void computeHmacSha256(const uint8_t *key, size_t keyLen,
                       const uint8_t *data, size_t dataLen,
                       uint8_t *output);
```

**Langkah-langkah:**

1. **Key Padding:**
   - Jika `keyLen > 64`: hash key dengan SHA-256 → 32 byte, pad sisa dengan 0
   - Jika `keyLen <= 64`: copy key, pad sisa dengan 0
2. **Inner/Outer Padding:**
   - `iPad[i] = keyBlock[i] ^ 0x36`
   - `oPad[i] = keyBlock[i] ^ 0x5C`
3. **Inner Hash:** `SHA256(iPad || data)`
4. **Outer Hash:** `SHA256(oPad || innerDigest)` → output 32 byte
5. **Cleanup:** Zero-kan semua buffer sensitif dari stack (`keyBlock`, `iPad`, `oPad`, `innerDigest`)

### 5.2 `constantTimeCompare()`

```cpp
bool constantTimeCompare(const uint8_t *a, const uint8_t *b, size_t len);
```

- Menggunakan OR akumulatif (`result |= a[i] ^ b[i]`) untuk **mencegah timing attack**
- Selalu membandingkan **seluruh** panjang data, tidak short-circuit
- Return `true` jika dan hanya jika `result == 0`

### 5.3 `buildHmacInput()`

```cpp
void buildHmacInput(uint32_t id, uint32_t from, uint32_t to,
                    const uint8_t *ciphertext, size_t ctLen,
                    uint32_t frameCounter,
                    uint8_t *outputBuf, size_t *outputLen);
```

Menyusun input HMAC dalam format:

| Offset | Ukuran | Isi |
|--------|--------|-----|
| 0 | 4 byte | `packet_id` (LE) |
| 4 | 4 byte | `from` node ID (LE) |
| 8 | 4 byte | `to` node ID (LE) |
| 12 | N byte | `ciphertext` |
| 12+N | 4 byte | `frame_counter` (LE) |

Memasukkan metadata paket (id, from, to) ke dalam HMAC input memastikan bahwa **modifikasi header** juga terdeteksi.

---

## 6. Detail Implementasi: Frame Counter

**File:** `src/mesh/SecurityUtils.h` (line 68–105) dan `src/mesh/SecurityUtils.cpp` (line 145–200)

### 6.1 Class `FrameCounterManager`

```cpp
class FrameCounterManager {
    uint32_t txCounters[MAX_NUM_CHANNELS];       // Per-channel TX counter
    uint32_t lastSavedTx[MAX_NUM_CHANNELS];       // Untuk interval NVS save
    std::unordered_map<uint64_t, uint32_t> rxCounters; // Per-node per-channel RX
    uint32_t rxUpdatesSinceLastSave;              // Counter interval RX NVS save
};
```

**RX Key Encoding:**
```cpp
static uint64_t makeRxKey(uint32_t nodeId, uint8_t channelIndex) {
    return (static_cast<uint64_t>(nodeId) << 8) | channelIndex;
}
```

### 6.2 TX Counter — `getAndIncrementTx()`

```cpp
uint32_t getAndIncrementTx(uint8_t channelIndex);
```

- Mengembalikan counter saat ini, lalu **increment** (post-increment)
- Validasi `channelIndex < MAX_NUM_CHANNELS`
- Counter dimulai dari 0 (atau dari NVS + guard setelah reboot)

### 6.3 RX Counter — `validateAndUpdateRx()`

```cpp
bool validateAndUpdateRx(uint32_t nodeId, uint8_t channelIndex, uint32_t fc);
```

**Logika validasi:**

1. **Bootstrap Mode:** Jika node+channel belum pernah dilihat (`rxCounters.find() == end()`), terima FC apapun dan simpan sebagai baseline
2. **Normal Mode:** Terima jika `fc > lastFC && fc <= lastFC + FRAME_COUNTER_WINDOW (16384)`
3. **Rejected:** FC yang <= lastFC (replay) atau > lastFC + window (terlalu jauh) ditolak
4. Setelah update, panggil `maybeSaveRxToNVS()` untuk persistence

### 6.4 HMAC Key Access

```cpp
const uint8_t* getHmacKey() const;
bool isHmacKeyConfigured() const;
```

- Membaca dari `config.security.hmac_key` (global config protobuf)
- Return `nullptr` jika key belum di-set (size == 0) atau semua byte == 0
- Jika `nullptr`, Secure Channel di-bypass → mode normal Meshtastic

---

## 7. Detail Implementasi: Payload Encode/Decode

**File:** `src/mesh/SecurityUtils.cpp` (line 100–130)

### 7.1 `encodeSecurePayload()`

```cpp
void encodeSecurePayload(uint32_t fc, const uint8_t *ciphertext, size_t ctLen,
                         const uint8_t *hmacTag,
                         uint8_t *outputBuf, size_t *outputLen);
```

Menyusun wire format: `[FC:4][ciphertext:N][HMAC:8]`

### 7.2 `decodeSecurePayload()`

```cpp
bool decodeSecurePayload(const uint8_t *inputBuf, size_t inputLen,
                         uint32_t *fc, const uint8_t **ciphertextPtr, size_t *ctLen,
                         const uint8_t **hmacTagPtr);
```

- Return `false` jika `inputLen < SECURE_OVERHEAD (12)` — paket terlalu kecil
- Parsing menggunakan **pointer arithmetic** (tanpa alokasi) untuk efisiensi
- `ciphertextPtr` menunjuk langsung ke buffer input (zero-copy)

---

## 8. Detail Implementasi: Integrasi Router

**File:** `src/mesh/Router.cpp`

### 8.1 Transmit Path — `perhapsEncode()` (line ~658–705)

Terintegrasi di dua lokasi (PKI enabled dan non-PKI), logika identik:

```
1. Cek hmacKey = frameCounterMgr.getHmacKey()
2. Jika nullptr → bypass SC, enkripsi normal AES-CTR
3. Jika key ada:
   a. Validasi ukuran: numbytes + header + 12 <= MAX_LORA_PAYLOAD_LEN
   b. AES-CTR encrypt plaintext → ciphertext (bytes[])
   c. fc = getAndIncrementTx(chIndex)
   d. buildHmacInput(id, from, to, ciphertext, ctLen, fc)
   e. computeHmacSha256(hmacKey, 32, hmacInput, hmacInputLen, hmacFull)
   f. encodeSecurePayload(fc, ciphertext, numbytes, hmacFull, p->encrypted.bytes)
   g. maybeSaveToNVS(chIndex)
   h. SC_LOG dengan detail: FC, HMAC hex, len, channel, dst, packet ID, preview pesan
```

### 8.2 Receive Path — `perhapsDecode()` (line ~395–495)

```
1. Cek hmacKey = frameCounterMgr.getHmacKey()
2. Jika nullptr → bypass SC, dekripsi normal AES-CTR + pb_decode
3. Jika key ada:
   a. Validasi rawSize >= SECURE_OVERHEAD (12)
   b. decodeSecurePayload() → parse FC, ciphertextPtr, ctLen, hmacTagPtr
   c. buildHmacInput + computeHmacSha256 → recompute HMAC
   d. constantTimeCompare(hmacComputed, hmacTagPtr, 8)
      - GAGAL → log detail (received vs computed HMAC hex) → return DECODE_FATAL
   e. memcpy savedHmacTag (sebelum union overwrite)
   f. validateAndUpdateRx(from, chIndex, fc)
      - GAGAL → log "REPLAY ATTACK DETECTED" → return DECODE_FAILURE
   g. AES-CTR decrypt ciphertext saja (tanpa FC/HMAC)
   h. pb_decode → set p->decoded
   i. SC_LOG: FC, HMAC hex, from, channel, packet ID, preview pesan
```

**Perbedaan return value:**

| Kondisi | Return | Efek |
|---------|--------|------|
| HMAC gagal | `DECODE_FATAL` | Paket di-drop sepenuhnya, **tidak** di-forward sebagai encrypted |
| FC replay | `DECODE_FAILURE` | Paket ditolak |
| Sukses | `decrypted = true` | Paket diterima dan diproses |

---

## 9. Detail Implementasi: AdminModule (Write-Only Key)

**File:** `src/modules/AdminModule.cpp`

### 9.1 `handleSetConfig()` — Preserve Existing Key (line ~710–716)

```cpp
case meshtastic_Config_security_tag:
    {
        auto savedHmacKey = config.security.hmac_key;    // Simpan key lama
        config.security = c.payload_variant.security;     // Struct copy (overwrite semua)
        // Jika incoming hmac_key kosong, restore key lama
        if (c.payload_variant.security.hmac_key.size == 0 ||
            memfll(c.payload_variant.security.hmac_key.bytes, 0, 32)) {
            config.security.hmac_key = savedHmacKey;
        }
    }
```

**Tujuan:** Saat user mengubah setting security lain (misal PKI key), hmac_key yang sudah di-set tidak ikut terhapus karena CLI mengirim struct kosong untuk field yang tidak diubah.

### 9.2 `handleGetConfig()` — Zero Out Before Response (line ~918–920)

```cpp
case meshtastic_AdminMessage_ConfigType_SECURITY_CONFIG:
    res.get_config_response.payload_variant.security = config.security;
    // Write-only: zero out hmac_key before sending response
    memset(res.get_config_response.payload_variant.security.hmac_key.bytes, 0, 32);
    res.get_config_response.payload_variant.security.hmac_key.size = 0;
```

**Tujuan:** HMAC key tidak pernah bisa dibaca kembali melalui API — **write-only** untuk keamanan tambahan.

---

## 10. Detail Implementasi: NVS Persistence

**File:** `src/mesh/SecurityUtils.cpp` (line 225–330, hanya aktif di `ARCH_ESP32`)

### 10.1 TX Counter Persistence

| Fungsi | Namespace | Deskripsi |
|--------|-----------|-----------|
| `saveToNVS()` | `sc_fc` | Simpan semua TX counter ke NVS, update `lastSavedTx` |
| `loadFromNVS()` | `sc_fc` | Load TX counter + **guard value (+16)**, langsung `saveToNVS()` dan `loadRxFromNVS()` |
| `maybeSaveToNVS(ch)` | — | Simpan jika `txCounter - lastSavedTx >= FC_NVS_SAVE_INTERVAL (8)` |

**NVS Key Format TX:** `tx_ch0`, `tx_ch1`, ..., `tx_ch7`

**Guard Value (+16):**
- Saat boot, counter di-advance +16 dari nilai NVS terakhir
- Mencegah reuse counter jika crash terjadi sebelum NVS save berikutnya
- Worst case setelah crash: 16 counter terbuang (acceptable)
- Setelah load, langsung persist guarded value agar crash berulang tetap advance

### 10.2 RX Counter Persistence

| Fungsi | Namespace | Deskripsi |
|--------|-----------|-----------|
| `saveRxToNVS()` | `sc_rx` | Simpan semua RX counter (key-value pairs) |
| `loadRxFromNVS()` | `sc_rx` | Load RX counter saat boot |
| `maybeSaveRxToNVS()` | — | Simpan jika `rxUpdatesSinceLastSave >= FC_RX_NVS_SAVE_INTERVAL (4)` |

**NVS Key Format RX:**
- `n` = jumlah entry
- `k0`, `k1`, ... = key (uint64: nodeId << 8 | channelIndex)
- `v0`, `v1`, ... = value (uint32: last FC)

### 10.3 `clearNVS()`

Menghapus semua data FC dari NVS (namespace `sc_fc` dan `sc_rx`).

### 10.4 Non-ESP32 Platform

Semua fungsi NVS adalah no-op (`{}`) pada platform selain ESP32.

---

## 11. Detail Implementasi: Lifecycle Integration

### 11.1 Boot — `main-esp32.cpp` (line ~148)

```cpp
#include "SecurityUtils.h"
// ...
frameCounterMgr.loadFromNVS();
```

Dipanggil setelah `Preferences` tersedia, sebelum radio mulai beroperasi.

### 11.2 Deep Sleep — `sleep.cpp` (line ~233–234)

```cpp
#include "SecurityUtils.h"
// ...
frameCounterMgr.saveToNVS();
frameCounterMgr.saveRxToNVS();
```

Dipanggil sebelum `esp_deep_sleep_start()`, setelah `nodeDB->saveToDisk()`.

---

## 12. Konstanta dan Konfigurasi

| Konstanta | Nilai | Deskripsi |
|-----------|-------|-----------|
| `SECURE_FC_SIZE` | 4 | Ukuran frame counter (byte) |
| `SECURE_HMAC_TAG_SIZE` | 8 | Ukuran truncated HMAC tag (byte) |
| `SECURE_OVERHEAD` | 12 | Total overhead per paket (4 + 8) |
| `FRAME_COUNTER_WINDOW` | 16384 | Jendela toleransi FC (standar LoRaWAN) |
| `FC_NVS_GUARD_VALUE` | 16 | Guard value saat load dari NVS |
| `FC_NVS_SAVE_INTERVAL` | 8 | Save TX counter tiap N paket |
| `FC_RX_NVS_SAVE_INTERVAL` | 4 | Save RX counter tiap N paket |
| `SHA256_BLOCK_SIZE` | 64 | Block size SHA-256 |
| `SHA256_DIGEST_SIZE` | 32 | Digest size SHA-256 |
| `MAX_NUM_CHANNELS` | 8 | Maks channel Meshtastic |

**Protobuf Config:**
```protobuf
// config.proto
message SecurityConfig {
    // ... existing fields ...
    bytes hmac_key = 9 [(nanopb).max_size = 32];  // HMAC key, 256-bit
}
```

**Logging:**
```cpp
// Portduino (native simulation): langsung ke stdout
#define SC_LOG(fmt, ...) ::printf("[SC] " fmt "\n", ##__VA_ARGS__)

// ESP32: melalui LOG_WARN (selalu tampil)
#define SC_LOG(fmt, ...) LOG_WARN("[SC] " fmt, ##__VA_ARGS__)
```

---

## 13. Skenario Pengujian

### Pengujian A: Komunikasi Normal (Happy Path)

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Set `hmac_key` yang **sama** pada Node A dan Node B | Key tersimpan di config flash |
| 2 | Kirim pesan teks dari Node A ke Node B | Pesan terkirim dan terenkripsi |
| 3 | Periksa log serial Node A | `SC_LOG "TX: FC=0, HMAC=[xx xx ...], ..."` |
| 4 | Periksa log serial Node B | `SC_LOG "RX OK: FC=0, HMAC=[xx xx ...], ..."` |
| 5 | Kirim beberapa pesan berturut-turut | FC naik monoton: 0, 1, 2, 3, ... |
| 6 | Verifikasi isi pesan di Node B | Pesan teks identik dengan yang dikirim |

**Yang perlu diuji:**
- [ ] FC increment benar di sisi TX
- [ ] HMAC tag matched di sisi RX
- [ ] Pesan protobuf ter-decode dengan benar
- [ ] Log `[SC]` muncul dengan informasi lengkap

### Pengujian B: Deteksi Replay Attack

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Node A kirim pesan (FC=5) | Node B terima, lastFC = 5 |
| 2 | Capture/catat raw bytes dari `p->encrypted.bytes` | — |
| 3 | Kirim ulang paket yang **sama** (FC masih 5) | — |
| 4 | Periksa log Node B | `SC_LOG "REPLAY ATTACK DETECTED: received FC=5, last known FC=5"` |
| 5 | Paket ditolak | `perhapsDecode` return `DECODE_FAILURE` |

**Alasan:** FC=5 <= lastFC=5, validasi `fc > lastFC` gagal.

**Yang perlu diuji:**
- [ ] Paket dengan FC ≤ lastFC ditolak
- [ ] Paket dengan FC > lastFC + FRAME_COUNTER_WINDOW (16384) ditolak
- [ ] Paket dengan FC = lastFC + 1 diterima (normal advance)
- [ ] Paket dengan FC = lastFC + 100 diterima (gap, masih dalam window)

### Pengujian C: HMAC Key Berbeda (Tamper Detection)

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Set `hmac_key = "KeyA"` pada Node A | — |
| 2 | Set `hmac_key = "KeyB"` pada Node B (berbeda!) | — |
| 3 | Kirim pesan dari Node A ke Node B | — |
| 4 | Periksa log Node B | `SC_LOG "HMAC FAILED pkt=0x... from=0x... — DROPPING PACKET"` |
| 5 | Log detail | `received HMAC: [xx xx ...]` vs `computed HMAC: [xx xx ...]` |
| 6 | Paket di-drop | `perhapsDecode` return `DECODE_FATAL` |

**Yang perlu diuji:**
- [ ] Paket dengan HMAC key berbeda selalu ditolak
- [ ] Log menampilkan **received** dan **computed** HMAC untuk debug
- [ ] Return value `DECODE_FATAL` (bukan `DECODE_FAILURE`) — paket tidak di-forward

### Pengujian D: Modifikasi Paket (Integrity Check)

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Set `hmac_key` yang sama pada kedua node | — |
| 2 | Di `perhapsDecode()`, tambahkan kode test sebelum HMAC verify: flip 1 bit ciphertext | — |
| 3 | Kirim pesan normal | — |
| 4 | Periksa log Node B | `HMAC FAILED` — ciphertext berubah jadi HMAC tidak cocok |
| 5 | Hapus kode test setelah selesai | — |

**Yang perlu diuji:**
- [ ] Flip 1 bit pada ciphertext → HMAC gagal
- [ ] Flip 1 bit pada FC → HMAC gagal
- [ ] Modifikasi `from` field → HMAC gagal
- [ ] Modifikasi `to` field → HMAC gagal
- [ ] Modifikasi `packet_id` → HMAC gagal

### Pengujian E: Persistence Setelah Reboot (ESP32 Only)

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Kirim 20 pesan dari Node A (FC: 0..19) | Node B lastFC = 19 |
| 2 | Reboot Node A (power cycle atau reset) | — |
| 3 | Periksa log boot Node A | `SC_LOG "TX counters loaded from NVS (with guard +16)"` |
| 4 | Kirim 1 pesan dari Node A | FC ≈ 36 (20 + guard 16) |
| 5 | Node B menerima pesan | FC=36 > lastFC=19, valid dalam window |

**Yang perlu diuji:**
- [ ] TX counter setelah reboot = last_saved + guard_value (16)
- [ ] RX counter di-restore dari NVS
- [ ] Node penerima menerima FC yang lebih tinggi setelah reboot pengirim
- [ ] Multiple reboot berturut-turut: counter selalu naik (tidak pernah mundur)
- [ ] Deep sleep + wake: counter tersimpan dengan benar

### Pengujian F: Write-Only Key

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Set `hmac_key` via CLI: `meshtastic --set security.hmac_key <key>` | Key tersimpan |
| 2 | Baca config: `meshtastic --get security` | `hmac_key` ditampilkan **kosong/nol** |
| 3 | Kirim pesan | Tetap berhasil (key ada di flash meski tidak tampil di API) |

**Yang perlu diuji:**
- [ ] Set key → getConfig mengembalikan key kosong
- [ ] Set key → komunikasi SC tetap berfungsi
- [ ] Set field security lain (misal admin_channel_enabled) → hmac_key tidak ikut terhapus
- [ ] Set hmac_key baru → key lama tergantikan dengan key baru

### Pengujian G: Backward Compatibility (Tanpa HMAC Key)

| # | Langkah | Expected Result |
|---|---------|-----------------|
| 1 | Jangan set `hmac_key` (atau set ke nol) pada kedua node | — |
| 2 | Kirim pesan | Komunikasi normal **tanpa** Secure Channel |
| 3 | Periksa log | Tidak ada log `[SC]`, format paket identik Meshtastic asli |

**Yang perlu diuji:**
- [ ] `getHmacKey()` return `nullptr` saat key tidak di-set
- [ ] `getHmacKey()` return `nullptr` saat key semua nol
- [ ] Tidak ada overhead 12 byte pada paket
- [ ] Node tanpa key TIDAK bisa berkomunikasi dengan node ber-key (dan sebaliknya)

### Pengujian H: Unit Test — HMAC-SHA256

| # | Test Case | Input | Expected Output |
|---|-----------|-------|-----------------|
| 1 | RFC 4231 Test Vector 1 | key=0x0b×20, data="Hi" | Bandingkan dengan output standar |
| 2 | Key > 64 byte | Key panjang, data apapun | Verifikasi output konsisten |
| 3 | Key = 32 byte (normal) | Key 256-bit, data apapun | Verifikasi output konsisten |
| 4 | Empty data | Key valid, data length = 0 | Tidak crash, output valid |
| 5 | Constant-time compare sama | a == b | Return `true` |
| 6 | Constant-time compare beda | a != b (1 bit flip) | Return `false` |

### Pengujian I: Unit Test — Frame Counter

| # | Test Case | Expected Result |
|---|-----------|-----------------|
| 1 | `getAndIncrementTx(0)` 3× berturut | Return 0, 1, 2 |
| 2 | `getAndIncrementTx(8)` (invalid channel) | Return 0, log error |
| 3 | `validateAndUpdateRx(nodeA, ch0, 100)` pertama kali | `true` (bootstrap) |
| 4 | `validateAndUpdateRx(nodeA, ch0, 101)` | `true` (fc > lastFC) |
| 5 | `validateAndUpdateRx(nodeA, ch0, 101)` lagi | `false` (replay: fc == lastFC) |
| 6 | `validateAndUpdateRx(nodeA, ch0, 100)` | `false` (replay: fc < lastFC) |
| 7 | `validateAndUpdateRx(nodeA, ch0, 101+16384)` | `true` (masih dalam window) |
| 8 | `validateAndUpdateRx(nodeA, ch0, 101+16385)` | `false` (di luar window) |
| 9 | `validateAndUpdateRx(nodeB, ch0, 1)` | `true` (node berbeda, bootstrap baru) |

### Pengujian J: Unit Test — Encode/Decode Payload

| # | Test Case | Expected Result |
|---|-----------|-----------------|
| 1 | Encode FC=42, ciphertext 10 byte, hmac 8 byte | Output = 22 byte, format benar |
| 2 | Decode output dari test 1 | FC=42, ctLen=10, pointer ciphertext & hmac benar |
| 3 | Decode input terlalu kecil (< 12 byte) | Return `false` |
| 4 | Decode input persis 12 byte | ctLen=0, FC dan HMAC tag valid |

### Pengujian K: Stress Test

| # | Test Case | Expected Result |
|---|-----------|-----------------|
| 1 | Kirim 1000 pesan berturut-turut | Semua diterima, FC increment benar, NVS save berkala |
| 2 | NVS write count | saveToNVS dipanggil setiap ~8 paket (125× dari 1000 paket) |
| 3 | Memory usage | `rxCounters` map tidak membengkak tak terbatas |
| 4 | Timing | HMAC computation overhead per-paket (ukur latensi tambahan) |

---

## 14. Batasan dan Catatan

### 14.1 Keamanan Hop-by-Hop

- Meshtastic menggunakan **flood routing** (decode di setiap hop)
- Setiap relay node: decode → re-encode → **HMAC baru**
- Keamanan bersifat **hop-by-hop**, bukan end-to-end
- Node relay yang compromised (punya PSK + HMAC key) bisa memodifikasi isi
- Untuk end-to-end integrity, gunakan PKI (sudah ada di Meshtastic)

### 14.2 RX Counter Bootstrap

- Setelah reboot, RX counter di-load dari NVS
- Jika NVS kosong (pertama kali), terima FC apapun dari node baru (**bootstrap mode**)
- Jika NVS ada data RX, counter dilanjutkan dari nilai tersimpan
- Window kecil untuk replay attack mungkin ada tepat setelah reboot jika NVS belum ter-save

### 14.3 Overhead

- Penambahan **12 byte** per paket (4 FC + 8 HMAC)
- Payload efektif: `255 - 16 (header) - 12 (SC) = 227 byte` (dari 239 byte asli)
- Pengurangan kapasitas payload ~5%
- `computeHmacSha256()` membutuhkan 2× SHA-256 hash (inner + outer)

### 14.4 Kompatibilitas

- Jika `hmac_key` tidak di-set → SC bypass, format paket identik dengan asli
- Node **dengan** hmac_key **tidak bisa** berkomunikasi dengan node **tanpa** hmac_key
- Semua node dalam jaringan **harus** punya `hmac_key` yang **sama**

### 14.5 Library yang Digunakan

| Library | Fungsi | Status |
|---------|--------|--------|
| rweather/Crypto@0.4.0 | SHA256 untuk HMAC | Sudah ada di `esp32.ini` |
| mbedTLS (ESP-IDF) | AES-CTR (existing) | Built-in ESP32 |
| nanopb | Protobuf encode/decode | Sudah ada |
| Preferences (ESP-IDF) | NVS read/write | Built-in ESP32 |

**Tidak ada library tambahan yang perlu diinstal.**

### 14.6 Batasan Platform

- NVS persistence hanya aktif di ESP32 — platform lain menggunakan no-op
- C++11 pada ESP32 (bukan C++17): `std::optional` tidak tersedia, diganti pointer + `nullptr`
- `std::unordered_map` tersedia di C++11 ✓
