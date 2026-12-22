# MediaTek MT6789/MT6631 Wi-Fi Driver (Windows 11 ARM64) — Latest Source Code

- **Author / Provider / Manufacturer:** `RennsProject`
- **Release Version:** `0.1.0.38` (`MtkWifi6631`, `12/13/2026`)
- **License:** `BSD-2-Clause-Patent`

## Source Layout (Plain Hardware Naming — Zero Board Prefix)

- `Driver.c` — Windows 11 ARM64 KMDF 1.33 + NetAdapterCx 2.3 + WiFiCx 1.0 driver (`MtkWifi6631.sys`), NAPI-style WPDMA RX0+RX1 IRQ (`0x03`), split TX/RX locks, zero-drop NetAdapterCx TX backpressure, dual-band manual/background scan trigger (`WDI_TLV_SCAN_MODE`), 802.11ac VHT80 association & `WDI_PHY_TYPE_VHT` reporting.
- `MtkWifiWdiTlv.c` / `MtkWifiWdiTlv.h` — Freestanding WiFiCx / WDI wire TLV encoder & parser (incl. `WDI_PHY_TYPE_HT` / `WDI_PHY_TYPE_VHT`).
- `ControlStatus.c` / `MtkWifiIoctl.h` — User-mode diagnostic CLI (`mtkwifistat.exe`) over `\\.\MtkWifi6631`.
- `MtkWifi6631.inf` — Plain hardware-named INF (`Provider = RennsProject`, `DeviceDesc = MediaTek MT6789/MT6631 Wi-Fi Adapter`, `Service = MtkWifi6631`, `ACPI\SANI0007`).
- `ConnSysCore/MtkWifiGen4m.c` / `ConnSysCore/MtkWifiGen4m.h` / `ConnSysCore/MtkConnSysRegs.h` — Freestanding C99 MT6789/MT6631 Gen4m engine (`CMD 0x0F` dual-band domain info, `CMD_SCAN_REQ_V2` 38-ch primary + `arChannelListExt`, `CMD 0x12`/`0x13` HT/VHT80 STA setup, 64-slot SW RX Block Ack reorder, 1-to-1 `TX_FREE_DONE` Cut-Through token tracking + 500 ms watchdog, 64-bit EMI burst copy).

## Build & Verify (Standalone or from Repository Root)

```powershell
powershell -ExecutionPolicy Bypass -File Tools\build_mt6789_windows_wifi.ps1 -Revision <REV>
powershell -ExecutionPolicy Bypass -File Tools\package_mt6789_windows_wifi.ps1 -Revision <REV>
```
