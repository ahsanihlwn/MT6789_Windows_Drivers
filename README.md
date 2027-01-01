# MT6789_Windows_Drivers — Common MediaTek MT6789 Windows 11 ARM64 Driver Sources

Common **Windows 11 ARM64 kernel & user-mode driver source code** for the **MediaTek MT6789 (Helio G99)** ARM64 SoC, maintained as part of the **SAN UEFI I** (**SAN UEFI**, Generation **I** — by **RennsProject**) ecosystem.

> **Hardware Validation & Portability Notice**
> These common MT6789 Windows ARM64 drivers have been **tested on MediaTek MT6789 ARM64 reference hardware** running Windows 11 ARM64 (Build 26100) paired with [`MT6789_ACPI`](https://github.com/ahsanihlwn/MT6789_ACPI). Because individual MT6789 boards vary in GPIOs, PMIC/regulator wiring, display panels, camera sensors, and optional subsystems, **minor board-specific adjustments may be required** on other MediaTek MT6789 phones and tablets.

---

## Repository Scope

- **Pure source code only** (`.c`, `.cpp`, `.h`, `.rs`, `.inf`, build scripts, and documentation).
- **No prebuilt binaries** (`.sys`, `.dll`, `.exe`, `.cat`) and **no signing keys** (`.pfx`, `.pvk`, `.cer`) are distributed here — compile with WDK + Visual Studio / LLVM Clang ARM64 and test-sign with your own local certificate.
- **No board-only discrete peripheral drivers** (such as device-specific touchscreens, external battery fuel gauges / charger ICs, or board-specific audio amps) are bundled here.

---

## Included MT6789 Windows ARM64 Driver Modules

| Module Directory | Subsystem | Matching ACPI `_HID` | Driver INF(s) |
|---|---|---|---|
| `MT6789_UFSHCI_Storage/` | Bounded MediaTek UFSHCI Bus + SCSI Disk (`4Kn` `userdata` window) | `ACPI\MTKU0001` | `MtkUfshciBus.inf`, `MtkUfshciDisk.inf` |
| `MT6789_CPUFreq/` | MediaTek MT6789 big.LITTLE CPU frequency scaling (`6× A55 + 2× A76`) | `ACPI\SANI000D` | `MtkCpuFreq.inf` |
| `MT6789_LVTS_Thermal/` | On-die MT6789 LVTS thermal sensor | `ACPI\SANI0063` | `MtkLvtsThermal.inf` |
| `MT6789_DISP_PWM_Buttons/` | Display PWM backlight & hardware button driver | `ACPI\SANI000B` | `MtkDispPwm.inf` |
| `MT6789_MUSB20_Host/` | MediaTek MUSB 2.0 USB Host / OTG driver | `ACPI\SANI000A` | `MtkMusb20Host.inf` |
| [`ARM_Mali-G57_MC2/`](https://github.com/ahsanihlwn/mt6789-mali-winarm64) *(external repo)* | Native ARM Mali-G57 MC2 WDDM 2.9, Full Native Direct3D 9/9Ex/10/11 (D3D12 in progress, non-DXVK), Direct Native ARM64 OpenGL/EGL/GLES 3.2 & OpenCL 3.0, and Native Vulkan 1.3 GPU driver — maintained separately at [ahsanihlwn/mt6789-mali-winarm64](https://github.com/ahsanihlwn/mt6789-mali-winarm64) | `ACPI\SANI0004`, `ACPI\SANI0062` | *(see dedicated Mali repo)* |
| `RennsProtocol_Display/` | Virtual display protocol & capture helper driver | `Root\` | `RennsDisplay.inf` |
| `MT6789_JpgEnc/` | MediaTek hardware JPEG encoder support | `ACPI\SANI000F` | *(source module)* |
| `MT6789_Vcodec/` | MediaTek MT6789 Hardware Video Codec (`VDEC` + `VENC`, KMDF 1.33 + Zero-CRT H.264 Media Foundation MFT) | `ACPI\SANI0010` | `MtkVcodec.inf` |
| `MT6789_ISP6s_CamSys/` | MediaTek ISP6s Camera Subsystem (`AVStream` front/rear) | `ACPI\SANI000E` | `MtkIsp6sCamSys.inf` |
| `MT6631_WiFi/` | MediaTek ConnSys `MT6631` (`soc2_2`) Wi-Fi driver | `ACPI\SANI0007` | `MtkWifi6631.inf` |
| `MT6631_Bluetooth/` | MediaTek ConnSys `MT6631` (`soc2_2`) Bluetooth driver | `ACPI\SANI0006` | `MtkBt6631.inf` |
| `MT6789_Gen97_Modem/` | MediaTek Gen97 LTE cellular modem (`CCIF` / `DPMAIF` / `MtkFsd`) | `ACPI\SANI0009` | `MtkGen97Modem.inf` |

---

## Building, Test-Signing & Deploying

1. **Install Build Tools:** Windows 10/11 SDK + Windows Driver Kit (**WDK**, ARM64 KMDF 1.33 / WDM) + Visual Studio Build Tools with LLVM/Clang ARM64 (and Rust `aarch64-pc-windows-msvc` if building Rust components).
2. **Pair with Matching ACPI Tables:** Compile and include the corresponding tables from [ahsanihlwn/MT6789_ACPI](https://github.com/ahsanihlwn/MT6789_ACPI) in your `SAN_UEFI` Device Tree.
3. **Test-Sign Locally:** Generate `.cat` files (`inf2cat.exe /os:10_GE_ARM64` for Windows 11 24H2 ARM64, or `10_VB_ARM64` for older builds) and test-sign every `.sys` and `.cat` with your own local `.pfx` certificate (never commit `.pfx` to Git). See [Packaging & Signing Drivers](https://ahsanihlwn.github.io/SAN_UEFI_Utility/04-acpi-and-drivers/winpe-driver-manifest.html).
4. **Deploy Cleanly with `SAN_I_Tools`:** Point [ahsanihlwn/SAN_I_Tools](https://github.com/ahsanihlwn/SAN_I_Tools) (`--drivers-dir`) at your compiled & test-signed driver output folder to audit signatures, inject drivers via `DISM`, and apply Target-Only Test Mode automatically.

---

## Related Documentation & Repositories

- **SAN UEFI Utility (Full Porting & Windows Driver Guide):** [https://ahsanihlwn.github.io/SAN_UEFI_Utility/](https://ahsanihlwn.github.io/SAN_UEFI_Utility/)
- **Windows ARM64 Driver Architecture Guide:** [https://ahsanihlwn.github.io/SAN_UEFI_Utility/04-acpi-and-drivers/windows-driver-architecture.html](https://ahsanihlwn.github.io/SAN_UEFI_Utility/04-acpi-and-drivers/windows-driver-architecture.html)
- **Officially Supported SoCs — MediaTek MT6789:** [https://ahsanihlwn.github.io/SAN_UEFI_Utility/08-supported-socs/mt6789.html](https://ahsanihlwn.github.io/SAN_UEFI_Utility/08-supported-socs/mt6789.html)
- **ARM Mali-G57 MC2 GPU Driver (`mt6789-mali-winarm64`):** [https://github.com/ahsanihlwn/mt6789-mali-winarm64](https://github.com/ahsanihlwn/mt6789-mali-winarm64)
- **Common MT6789 ACPI Source (`MT6789_ACPI`):** [https://github.com/ahsanihlwn/MT6789_ACPI](https://github.com/ahsanihlwn/MT6789_ACPI)
- **Official PC Deployment Toolkit (`SAN_I_Tools`):** [https://github.com/ahsanihlwn/SAN_I_Tools](https://github.com/ahsanihlwn/SAN_I_Tools)

---

## License

Licensed under **BSD-2-Clause-Patent** unless otherwise specified in individual third-party/upstream component headers. See [LICENSE](LICENSE).
