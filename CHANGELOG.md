# Changelog

All notable changes to the **MT6789_Windows_Drivers** common MediaTek MT6789 Windows 11 ARM64 driver collection are documented in this file.

## [2026-12-30] - Display Backlight Sleep & Power-Off Fix (`MT6789_DISP_PWM_Buttons` `0.1.0.14`)

- **`MT6789_DISP_PWM_Buttons` (`Driver.c`, `MtkDispPwm.inf`, `0.1.0.14`):**
  - Prevented the panel backlight from re-igniting after pressing Power once or entering Modern Standby (`S0ix`) when brightness updates arrive while the display is OFF (including WDDM `0% -> 2%` clamped requests), preserving the user's pre-sleep brightness for wake.
  - Blocked WDDM display power-ON transitions while Windows console display state is explicitly OFF, and immediately snapped `DISP_PWM0` to OFF in `MtkDispD0Exit` if a fade-to-OFF ramp is interrupted during low-power entry.
  - Live-verified on physical MediaTek MT6789 hardware running Windows 11 ARM64 (Build 26100).

## [2026-12-30] - Warm-Reboot Shutdown Deadlock Fix & Plain-MT6789 Packaging Cleanup

- **`MT6789_MUSB20_Host` (`Driver.c`, `MtkMusb20Host.inf`, `0.1.0.22`):**
  - Replaced unbounded synchronous `IoBuildDeviceIoControlRequest` + `KeWaitForSingleObject(..., NULL)` cross-driver IOCTLs to the PMIC/Battery power-managed queue (`CallBatteryOtgIoctl`, `CallAudioAw35615Xfer`, `CallBtUsbDrvbus`) with cancel-safe `IoAllocateIrp` + `ExAllocatePool2` + completion routine (`150–750 ms` bounded timeout + `IoCancelIrp`).
  - Stopped periodic Type-C polling timers before acquiring `HwLock` in `EvtDeviceD0Exit`, and skipped redundant OTG-disable IOCTLs during `D3Final` when host OTG was already idle.
- **`MT6789_DISP_PWM_Buttons` (`Driver.c`, `PmicKeyClient.c`, `MtkDispPwm.inf`, `0.1.0.13`):**
  - Replaced unbounded synchronous PMIC key poll IOCTL (`IOCTL_MTK_BAT_READ_PMIC_KEYS`) with cancel-safe `IoAllocateIrp` + `150 ms` bounded timeout and non-blocking `WdfTimerStop(..., FALSE)` before acquiring `PollLock` in `MtkDispD0Exit`.
  - **Live verification (paired with `MT6366_AW87391_Audio 0.1.0.13`):** Eliminated the `328 s` (`5.5 min`) `PowerSystemShutdown` `WatchdogSleepTimeout` hang across warm restarts and Windows Update reboots — warm reboot gap dropped from `327.7 s` to **`20.4–22.2 s`** (`2/2` back-to-back unattended cycles, `0` Event 41/6008).
- **`MT6789_Vcodec` (`MtkVcodec.inf`, `0.1.0.7`):**
  - Standardized INF `ProviderName` / `ManufacturerName` to `"RennsProject"` and cleaned generic MT6789 documentation/headers.

## [2026-12-30] - UFS Storage SSD & BusType Reporting (`MtkUfshciDisk` `0.0.0.62`)

- **`MT6789_UFSHCI_Storage` (`Shared/RamScsi.c`, `Child/MtkUfshciDisk.inf`, `0.0.0.62`):**
  - Added SBC-3 **VPD Page `0xB1`** (`Block Device Characteristics`, 64 bytes, `Medium Rotation Rate = 0x0001` non-rotating solid-state media) and advertised `0xB1` in VPD Page `0x00` (`0x00, 0x80, 0x83, 0xB1`).
  - Fixed SPC-4 16-bit INQUIRY Allocation Length (`B16(C+3)`) so 256-byte INQUIRY buffers do not truncate to 0 bytes.
  - Set `HKR, "Parameters", "BusType", 0x00010001, 0x00000013` (`BusTypeUfs = 19`) in `MtkUfshciDisk.inf`, replacing the default StorPort virtual miniport `Fibre Channel` bus type.
  - **Live tablet verification (`oem59.inf`):** Booted cleanly with zero `0x7B`; `Get-PhysicalDisk` reports **`MediaType = SSD`** and **`BusType = UFS`** (`IOCTL_STORAGE_QUERY_PROPERTY` `IncursSeekPenalty = False`), Task Manager shows **`SSD (UFS)`**, with both `C:` and `D:` healthy.

## [2026-12-30] - MediaTek MT6789 Hardware Video Codec (`MT6789_Vcodec` `0.1.0.6` + H.264 Media Foundation MFT)

Live-verified on physical MediaTek MT6789 hardware (Windows 11 ARM64 Build 26100) paired with `MT6789_ACPI/MT6789_Vcodec` (`ACPI\SANI0010`, GICv3 GSIV `490` VDEC & `374` VENC, direct MMIO with zero GCE/VCP dependency):

### Added
- **`MT6789_Vcodec` (`MtkVcodec.inf` `0.1.0.6` — KMDF 1.33 + `VcodecCore` + `H264Core` + `MtkVcodecMft.dll` + `mtkvcodecstat`):**
  - **Kernel Driver (`Driver.c`, `VcodecCore/`):** 4 disjoint MMIO banks (`VDEC` `0x16000000`, `VENC_GCON` `0x17000000`, `SMI_LARB7` `0x17010000`, `VENC_SYS` `0x17020000`), SMI `LARB4` (`0xFFF`) / `LARB7` (`0x1FF`) physical DMA bypass, handle-scoped `<4 GiB` contiguous **`MmCached`** DMA slots with explicit ARM64 EL1 `dc cvac` / `dc civac` + `dsb sy` cache maintenance, S0 idle 3 s auto-clock-gating (`ActiveClocks: 0x00`), and `D0Exit -> D0Entry` recovery.
  - **Zero-CRT ARM64 Media Foundation Transform (`Mft/MtkVcodecMft.c`, `H264Core/`):**
    - `CLSID_MtkH264DecMft`: H.264 8-bit 4:2:0 Baseline/Main/High Profile (CAVLC & CABAC), full I/P/B-frame decode (L0 + L1 + colocated MV), multi-ref DPB with POC Type 0 wrap, `ref_pic_list_modification`, MMCO, VUI reorder, `COMMAND_DRAIN`, AVCC & Annex-B auto-detection, `IMF2DBuffer`, `IMFAttributes`, and 128-bit NEON SIMD MT21→NV12 detiling.
    - `CLSID_MtkH264EncMft`: Hardware fixed-QP H.264 Baseline IDR + P-frame encoding (`VENC` `0x58000000 / 0x626E5FAF / 0x102F8000`, 32-row aligned RecY/RecUv buffers).
  - **Live Silicon Proof:** `100.0000% MAE=0.0000` bit-exact 720p Baseline (`138 FPS`) & 1080p High CABAC (`50 FPS`), `99.90–100.00%` 1080p B-frames (`68 FPS`), real 1080p30 `.mp4` 150-frame `IMFSourceReader` offload (`64–82 FPS`, `875–1,390 ms` CPU vs `16,218–16,937 ms` software = **`12.1×–18.8×` lower CPU**), `HW_VENC -> HW_VDEC` 720p 5/5 loopback (`47–71 FPS`), and 728-frame stress + Display OFF/ON & `D0Exit->D0Entry` recovery with zero faults.

## [2026-12-28] - Modern Standby (S0ix) Driver Hardening & Power Management

Live-verified on physical MediaTek MT6789 hardware running Windows 11 ARM64 (Build 26100) across `>5 min` Modern Standby (`S0ix`) sleep/wake cycles (`Event 506 <-> 507`) and physical power-button wake with `16/16` critical PnP devices `OK`.

### Updated Drivers
- **`MT6789_MUSB20_Host` (`0.1.0.21`):** Modern Standby S0ix `D0Entry`/`D0Exit` hardening, safe idle power state handling, and clean USB resume.
- **`MT6631_WiFi` (`0.1.0.40`):** Modern Standby S0ix suspend/resume reliability and clean ConnSys Wi-Fi recovery across sleep cycles.
- **`MT6631_Bluetooth` (`0.1.0.16`):** Modern Standby S0ix suspend/resume power management updates.
- **`MT6789_Gen97_Modem` (`0.1.0.45`):** Modern Standby S0ix power transition hardening for Gen97 LTE CCIF/DPMAIF paths.
- **`MT6789_CPUFreq` (`0.1.0.8`):** Clean power-state handling and OPP scaling stability across Modern Standby transitions.
- **`MT6789_DISP_PWM_Buttons` (`0.1.0.12`):** Display-off / wake backlight coordination and physical power-button Modern Standby wake support.
- **`MT6789_LVTS_Thermal` (`0.1.0.7`):** S0ix-safe thermal polling park/resume without spurious wakeups.
- **`MT6789_ISP6s_CamSys` (`0.1.0.18`):** Modern Standby power-state coordination for ISP6s camera subsystem.
- **`MT6789_UFSHCI_Storage` (`Shared/UfsAutoHibern8.c`, `Shared/UfsAutoHibern8.h`):** Read-only UFSHCI `CAP` / `AUTOH8` (`0x3587071F`, bit 23 verified on silicon) diagnostic and Auto-Hibern8 helper contract (boot-critical disk driver kept non-intrusive; `StorageD3InModernStandby=0` verified safe against `0x7B`).
- **`ARM_Mali-G57_MC2` (dedicated repo [`mt6789-mali-winarm64`](https://github.com/ahsanihlwn/mt6789-mali-winarm64)):** Updated pointer docs for full native Direct3D (non-DXVK), Direct Native ARM64 OpenGL/EGL/GLES 3.2, Direct Native ARM64 OpenCL 3.0, and Modern Standby S0ix GPU support.

## [2026-12-24] - USB OTG 500mA Rp, Camera WC DMA & Modem First-Boot Gate
- `MT6789_MUSB20_Host` `0.1.0.16`: 500mA Type-C Rp advertisement, OTG drop wedge fix, RootHub queue drain, 6s Bulk NAK patience.
- `MT6789_ISP6s_CamSys` `0.1.0.17`: WC DMA, 8-buffer pipeline, async demosaic.
- `MT6789_Gen97_Modem`: `mtkfsd` first-boot UFS gate and stuck-MD1 watchdog.
