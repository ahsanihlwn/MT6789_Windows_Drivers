# Changelog

All notable changes to the **MT6789_Windows_Drivers** common MediaTek MT6789 Windows 11 ARM64 driver collection are documented in this file.

## [2026-12-28] - Modern Standby (S0ix) Driver Hardening & Power Management

Live-verified on the itel VistaTab 30 Pro (`P13001L` / MT6789) running Windows 11 ARM64 (Build 26100) across `>5 min` Modern Standby (`S0ix`) sleep/wake cycles (`Event 506 <-> 507`) and physical power-button wake with `16/16` critical PnP devices `OK`.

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
