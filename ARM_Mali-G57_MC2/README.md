# ARM Mali-G57 MC2 GPU Driver (Dedicated Repository)

To avoid source duplication and keep GPU updates easy to maintain in a single place, the **ARM Mali-G57 MC2** Windows 11 ARM64 driver (**WDDM 2.9, Full Native Direct3D 9/9Ex/10/11 & Native D3D12 UMD [non-DXVK], Direct Native ARM64 OpenGL/EGL/GLES 3.2, Direct Native ARM64 OpenCL 3.0, and Native Vulkan 1.3 PanVK**) is maintained in its dedicated upstream repository:

- **Repository:** [https://github.com/ahsanihlwn/mt6789-mali-winarm64](https://github.com/ahsanihlwn/mt6789-mali-winarm64)
- **Download Archive (`.zip`):** [mt6789-mali-winarm64-main.zip](https://github.com/ahsanihlwn/mt6789-mali-winarm64/archive/refs/heads/main.zip)
- **Changelog:** [CHANGELOG.md](https://github.com/ahsanihlwn/mt6789-mali-winarm64/blob/main/CHANGELOG.md)

```bash
git clone https://github.com/ahsanihlwn/mt6789-mali-winarm64.git
```

Pair with the matching `GPU0` ACPI definitions (`ACPI\SANI0004` / `ACPI\SANI0062`) from [`MT6789_ACPI`](https://github.com/ahsanihlwn/MT6789_ACPI).
