# MediaTek MT6789/MT6631 Bluetooth Driver (Windows 11 ARM64) — Latest Source Code

- **Author / Provider / Manufacturer:** `RennsProject`
- **Release Version:** `0.1.0.10` (`MtkBt6631`, `12/13/2026`)
- **License:** `BSD-2-Clause-Patent`

## Source Layout (Plain Hardware Naming — Zero Board Prefix)

- `Driver.c` — Windows 11 ARM64 KMDF 1.33 Bluetooth Extensible Transport (`bthxddi.h`) lower filter (`MtkBt6631.sys`) under inbox `bthmini.sys`/`bthport.sys` with parallel HCI TX/RX queues, 2 ms dispatch RX polling, and control device `\\.\MtkBt6631`.
- `ControlStatus.c` / `MtkBtIoctl.h` — User-mode diagnostic CLI (`mtkbtstat.exe`) and shared IOCTL definitions.
- `MtkBt6631.inf` — Plain hardware-named INF (`Provider = RennsProject`, `DeviceDesc = MediaTek MT6789/MT6631 Bluetooth Adapter`, `LowerFilters = MtkBt6631`, `ACPI\SANI0006`).
- `ConnSysCore/MtkConnSysRegs.h`, `MtkConnSysHw.c/.h`, `MtkBtif.c/.h`, `MtkStp.c/.h`, `MtkWmt.c/.h` — Freestanding C99 MT6789 ConnSys + BTIF PIO + Mandatory STP + WMT protocol core.

## Build & Verify (Standalone or from Repository Root)

```powershell
powershell -ExecutionPolicy Bypass -File Tools\build_mt6789_windows_bt.ps1 -Revision <REV>
powershell -ExecutionPolicy Bypass -File Tools\package_mt6789_windows_bt.ps1 -Revision <REV>
```
