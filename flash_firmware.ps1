# flash_firmware.ps1
# Sequential firmware upload for two Meshtastic nodes (TTGO LoRa v2 1.1.6)

Write-Host "========================================" -ForegroundColor Cyan
Write-Host " Flashing Node 1 (COM10)" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

pio run -e tlora-v2-1-1_6 --target upload --upload-port COM10

if ($LASTEXITCODE -ne 0) {
  Write-Host "GAGAL: Flash Node 1 (COM10) gagal. Proses dihentikan." -ForegroundColor Red
  exit 1
}

Write-Host ""
Write-Host "========================================" -ForegroundColor Green
Write-Host " Node 1 (COM10) berhasil di-flash!" -ForegroundColor Green
Write-Host "========================================" -ForegroundColor Green
Write-Host ""

Write-Host "========================================" -ForegroundColor Cyan
Write-Host " Flashing Node 2 (COM11)" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

pio run -e tlora-v2-1-1_6 --target upload --upload-port COM11

if ($LASTEXITCODE -ne 0) {
  Write-Host "GAGAL: Flash Node 2 (COM11) gagal." -ForegroundColor Red
  exit 1
}

Write-Host ""
Write-Host "========================================" -ForegroundColor Green
Write-Host " Node 2 (COM11) berhasil di-flash!" -ForegroundColor Green
Write-Host " Semua node berhasil di-flash." -ForegroundColor Green
Write-Host "========================================" -ForegroundColor Green