# Catatan Implementasi Perubahan TX RX Benchmark

## 1. Konteks
Dokumen ini merangkum perubahan terakhir pada branch compute-standard-firmware yang berasal dari firmware Meshtastic v2.6.11.

Tujuan perubahan:
- Menambahkan perhitungan komputasi TX dan RX pada level firmware.
- Menambahkan mekanisme report otomatis setelah 5 sampel.
- Menjaga agar paket report tidak ikut dihitung sebagai sampel benchmark.

Ruang lingkup dokumen:
- Fokus pada file yang berubah, bagian fungsi yang ditambahkan, dan dampaknya ke project.
- Tidak membahas desain algoritma kriptografi baru. Dokumen ini disiapkan agar pola benchmark TX RX dapat dipindahkan ke workspace lain (termasuk workspace fitur keamanan baru).

## 2. Ringkasan Commit Terakhir
Commit terakhir pada branch ini:
- Commit ID: 16657f0abcd3ecbee27dfcdea0307202e06e06eb
- Message: compute execution time standard firmware

File yang berubah pada commit tersebut:
- M .vscode/settings.json
- A src/mesh/BenchmarkStats.cpp
- A src/mesh/BenchmarkStats.h
- M src/mesh/MeshService.cpp
- M src/mesh/RadioLibInterface.cpp

## 3. Perubahan Per File

### 3.1 src/mesh/BenchmarkStats.h (file baru)
Tujuan:
- Menyediakan antarmuka benchmark yang bisa dipanggil dari jalur TX/RX firmware.

Tambahan utama:
- Enum role benchmark:
  - BENCH_ROLE_OFF
  - BENCH_ROLE_TX_ONLY
  - BENCH_ROLE_RX_ONLY
  - BENCH_ROLE_BOTH
- Deklarasi hook:
  - onTxAcceptedFromClient
  - onTxEnqueued
  - onRxLoraReceived
  - onRxQueuedToPhone
- Helper deteksi report packet: isReportPacket

Dampak:
- Seluruh pipeline benchmark dipusatkan pada satu API yang rapi dan konsisten.

### 3.2 src/mesh/BenchmarkStats.cpp (file baru)
Tujuan:
- Mengimplementasikan seluruh state dan logika benchmark TX/RX.

Tambahan utama:
1) Konfigurasi role benchmark
- Default role BENCH_ROLE_BOTH jika tidak ada define khusus.
- Mendukung define opsional TX_ONLY atau RX_ONLY.

2) Filter traffic benchmark
- Prefix report: [BENCH_REPORT].
- Hanya menghitung traffic TEXT_MESSAGE_APP non-report.

3) Penyimpanan timestamp in-flight berbasis packet id
- Struktur PendingTimestamp untuk txPending dan rxPending.
- Slot tetap (fixed-size) untuk menghindari alokasi dinamis di jalur hot path.

4) Agregasi statistik
- count, totalUs, minUs, maxUs.
- Trigger report saat count mencapai 5.

5) Pengiriman report
- Report dikirim sebagai TEXT_MESSAGE_APP di channel 0.
- Format payload: [BENCH_REPORT] KIND count avg min max total node.

6) Aturan reset yang aman
- Counter reset hanya jika report berhasil dikirim.
- Jika pengiriman report gagal, data batch dipertahankan untuk retry.

7) Hook implementasi
- TX start: onTxAcceptedFromClient
- TX end: onTxEnqueued
- RX start: onRxLoraReceived
- RX end: onRxQueuedToPhone

8) Perbaikan penting TX-end
- Finalisasi TX sample berdasarkan packet id yang sudah ditandai saat TX-start.
- Tidak lagi bergantung pada bentuk payload saat tahap enqueue radio.
- Ini mencegah kehilangan sampel TX karena state payload dapat berubah sepanjang pipeline.

9) Logging observability
- Log sample: BENCHMARK TX sample / BENCHMARK RX sample.
- Log report sukses: BENCHMARK TX or RX report sent.
- Log report diterima di RX path: BENCHMARK report received.

Dampak:
- Node bisa menghasilkan metrik benchmark yang repeatable untuk skenario 5 paket.
- Pengujian tidak bergantung pada serial monitor di kedua sisi sekaligus jika report dibaca dari channel.

### 3.3 src/mesh/MeshService.cpp (file modifikasi)
Tujuan:
- Menambah hook benchmark pada batas logis pipeline yang dekat dengan client interface.

Perubahan utama:
1) Pada fungsi handleToRadio
- Setelah packet id dipastikan ada, dipanggil onTxAcceptedFromClient.
- Ini menjadi titik awal metrik TX.

2) Pada fungsi sendToPhone
- Setelah perhapsDecode, dipanggil onRxQueuedToPhone.
- Ini menjadi titik akhir metrik RX sebelum data masuk queue ke client/CLI.

Dampak:
- Definisi endpoint benchmark TX/RX menjadi jelas dan konsisten dengan skenario pengujian COM10 COM11.

### 3.4 src/mesh/RadioLibInterface.cpp (file modifikasi)
Tujuan:
- Menambah hook benchmark pada batas radio path.

Perubahan utama:
1) Pada fungsi send
- Setelah enqueue TX berhasil, dipanggil onTxEnqueued.
- Ini menjadi titik akhir metrik TX.

2) Pada fungsi handleReceiveInterrupt
- Setelah MeshPacket RX dibentuk dan metadata terisi, dipanggil onRxLoraReceived.
- Ini menjadi titik awal metrik RX.

Dampak:
- RX dan TX benchmark menangkap transisi pada boundary radio secara langsung.

### 3.5 .vscode/settings.json (file modifikasi)
Tujuan:
- Perubahan tooling/editor level workspace.

Dampak:
- Tidak berdampak pada runtime firmware benchmark.

## 4. Dampak ke Project

### 4.1 Dampak Fungsional
- Firmware sekarang punya benchmark TX RX bawaan untuk traffic teks.
- Report otomatis dikirim tiap 5 sampel ke channel 0.
- Paket report tidak dihitung sebagai sampel, sehingga tidak terjadi loop report.

### 4.2 Dampak Operasional Pengujian
- Skenario COM10 kirim dan COM11 monitor menjadi lebih praktis.
- Tidak perlu membuka serial monitor di COM10 saat kirim jika cukup observasi report dari channel pada COM11.

### 4.3 Dampak Arsitektur dan Risiko
- Ada tambahan overhead kecil untuk logging dan lock di jalur benchmark.
- Kualitas metrik bergantung pada konsistensi packet id di TX-start dan TX-end.
- Traffic relay/duplikat tetap bisa menambah noise pengamatan jika filter test case tidak dijaga.

## 5. Checklist Porting ke Workspace Fitur Keamanan Baru
1. Salin dan adaptasi modul benchmark:
- src/mesh/BenchmarkStats.h
- src/mesh/BenchmarkStats.cpp

2. Pasang hook di titik yang sama:
- TX start di MeshService::handleToRadio
- TX end di RadioLibInterface::send sesudah enqueue sukses
- RX start di RadioLibInterface::handleReceiveInterrupt
- RX end di MeshService::sendToPhone

3. Pertahankan aturan inti:
- Prefix report [BENCH_REPORT]
- Batch size 5
- Reset hanya setelah report sukses
- Exclude report packet dari counting

4. Verifikasi endpoint metrik:
- TX diukur sampai enqueue radio, bukan airtime transmit selesai.
- RX diukur sampai queue ke phone/CLI, bukan waktu parsing di aplikasi host.

5. Jika fitur keamanan baru menambah tahapan kriptografi:
- Tambah sub-metrik terpisah di titik crypto (encrypt/decrypt stage),
- Tetapi jangan mengubah definisi metrik TX/RX end-to-end di atas agar hasil tetap comparable.

## 6. Checklist Validasi Cepat
1. Kirim 5 pesan text non-report dari node TX.
2. Pastikan muncul 5 baris BENCHMARK TX sample di node TX.
3. Pastikan muncul 5 baris BENCHMARK RX sample di node RX.
4. Pastikan muncul BENCHMARK RX report sent setelah sampel ke-5.
5. Pastikan report TX bisa terobservasi dari channel (melalui RX monitor) tanpa membuka serial TX.
6. Ulangi 5 pesan lagi dan pastikan batch baru dihitung dari nol.

## 7. Known Limits
- Metrik TX bukan airtime radio penuh, hanya sampai enqueue ke radio queue.
- Metrik RX bukan waktu end-to-end hingga aplikasi host selesai proses, hanya sampai queue ke phone.
- Untuk benchmarking kriptografi tingkat lanjut, tetap perlu metrik tambahan di jalur encrypt/decrypt spesifik.
