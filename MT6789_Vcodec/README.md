# MediaTek MT6789 Hardware Video Codec (VDEC + VENC) — Ready-to-Use Package

Target: **itel VistaTab 30 Pro (P13001L / MT6789)** — Windows 11 ARM64 (Build 26100)  
UEFI Firmware Requirement: **SAN_UEFI rev 058+** (`ACPI\SANI0010` / `\_SB.VCD0` via `P13001LVcodecAcpiDxe`)  
Driver Version: **`MtkVcodec.sys 0.1.0.6`** (`MmCached` + ARM64 `DC CVAC`/`DC CIVAC` DMA)  
Media Foundation Transform: **`MtkVcodecMft.dll`** (Zero-CRT native ARM64, `CLSID_MtkH264DecMft` + `CLSID_MtkH264EncMft`)

## Isi Paket
- `driver\MtkVcodec.sys`, `MtkVcodec.inf`, `mtkvcodec.cat` — Driver KMDF 1.33 ARM64 (test-signed)
- `mft\MtkVcodecMft.dll` — Media Foundation H.264 HW Decoder & Encoder MFT (test-signed, zero-CRT)
- `tools\mtkvcodecstat.exe` — CLI pengecekan status VDEC/VENC, clock gate, SMI bypass, dan IRQ counter
- `tools\mtkvcodec_prod_test.exe` — Suite verifikasi VDEC (720p/1080p I/P/B, real MP4) & VENC loopback
- `efi\P13001LVcodecAcpiDxe.efi`, `Vcodec.aml`, `Vcodec.dsl` — Referensi ACPI SSDT & DXE driver untuk firmware SAN_UEFI
- `install_vcodec.ps1` / `uninstall_vcodec.ps1` — Skrip instalasi & pencopotan otomatis (Run as Administrator)

## Cara Instalasi
Pastikan Windows Test Signing aktif (`bcdedit /set testsigning on`) dan sertifikat test P13001L sudah terpasang di Trusted Root / Trusted Publishers, lalu jalankan di PowerShell Administrator:
```powershell
.\install_vcodec.ps1
```
Cek status kapan saja dari terminal:
```powershell
mtkvcodecstat
```

## Kemampuan Terverifikasi Live di Silikon MT6789
- **H.264 Hardware Decode (`VDEC`, GIC GSIV 490):**
  - 720p Baseline & 1080p High Profile CABAC (I + P + B-frames, multi-ref DPB, POC display reordering, `MFT_MESSAGE_COMMAND_DRAIN`, AVCC & Annex-B, `IMF2DBuffer`).
  - Bit-exact `100.0000% (MAE = 0.0000)` pada 720p IDR/P & 1080p High Profile CABAC IDR/P vs `ffmpeg` golden; `99.90–100.00%` pada 1080p High Profile B-frames (`-bf 2 -refs 4`).
  - Real 1080p30 `.mp4` (150 frame I+P+B via `IMFSourceReader`): **64–82 FPS**, **`875–1,390 ms` CPU time** dibanding software CPU decoder (`16,218–16,937 ms` CPU) = **12×–18.8× lebih ringan di CPU (pengurangan beban CPU ~92–94.6%)**.
- **H.264 Hardware Encode (`VENC`, GIC GSIV 374):**
  - 720p NV12 -> H.264 Baseline fixed-QP IDR + P-frame (`40–47 FPS`), lolos loopback `HW_VENC -> HW_VDEC` (`5/5, fail=0`) dan didekode 5/5 frame oleh `ffmpeg`.
- **Power Management / Modern Standby Readiness:**
  - KMDF S0 Idle (`3s`) otomatis memutus clock `VDEC_GCON` & `VENC_GCON` (`ActiveClocks: 0x00`) saat idle.
  - Teruji 728 frame stress-test berkelanjutan + `D0Exit -> D0Entry` device restart + Display OFF/ON recovery dengan `LARB4=0xFFF`, `LARB7=0x1FF`, nol fault.

## Batasan Jujur (Honest Scope)
- **Codec:** Saat ini MFT mendukung **H.264 (AVC) 8-bit 4:2:0** (decode & encode). Silikon MT6789 mendukung HEVC/VP9/VP8/MPEG4 di hardware (dapat ditambah di MFT tahap berikutnya), tetapi **tidak memiliki akselerator AV1 hardware**.
- **Browser (Edge/Chrome) & DXVA2/D3D11:** `MtkVcodecMft.dll` adalah Media Foundation Transform (`IMFTransform`) untuk aplikasi berbasis Media Foundation (Windows Media Player, Movies & TV, `IMFSourceReader` / MF pipelines). Browser berbasis Chromium menggunakan jalur DXVA2/D3D11 Video (`ID3D11VideoDevice`) yang dipegang oleh driver WDDM GPU (terpisah dari driver codec ini).
- **VENC P-frame warning:** Stream VENC H.264 lolos loopback VDEC dan didekode penuh oleh `ffmpeg` (exit 0, 5/5 frame), namun `ffmpeg` masih mencatat warning `illegal short term buffer state detected` pada P-frame RefP marking (tidak memengaruhi kualitas piksel hasil decode).
