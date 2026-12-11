<img width="2874" height="1457" alt="Untitled67_20261211123237" src="https://github.com/user-attachments/assets/0338fdc3-3820-4759-9bcb-a51d0c6ea914" />
<div align="center">

# AstolfoEFI

**Custom UEFI firmware for the Samsung Exynos 2100**

*Your Galaxy S21, running Windows. Or Linux. Or whatever you want.*

[![License](https://img.shields.io/badge/license-BSD--2--Clause--Patent-blue.svg)](https://opensource.org/licenses/BSD-2-Clause-Patent)
[![GPL](https://img.shields.io/badge/license-GPLv2%2B-red.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html)
[![SoC](https://img.shields.io/badge/SoC-Exynos%202100-green.svg)]()
[![Device](https://img.shields.io/badge/device-SM--G991N%20(o1sks)-orange.svg)]()
[![Status](https://img.shields.io/badge/status-under%20development-yellow.svg)]()

</div>

---

## Overview

**AstolfoEFI** is a focused fork of [Project Silicium (Mu-Silicium)](https://github.com/Project-Silicium/Mu-Silicium), built for the **Samsung Exynos 2100** platform. 

It hijacks the device's boot process and loads a full UEFI environment into RAM — turning the phone into a standard ARM64 computer capable of booting **Windows on ARM**, **Linux**, or any other UEFI-compatible OS.

> **Note:** AstolfoEFI is currently under active development. Expect bugs, missing features, and frequent updates.

## Support

AstolfoEFI is designed for the entire **Exynos 2100 family**. However, only the **Galaxy S21 5G (SM-G991N)** is currently supported. Support for other Exynos 2100 devices is **coming soon**.

| Device | Model | Codename | Status |
| :--- | :--- | :--- | :--- |
| Samsung Galaxy S21 5G | SM-G991N | `o1sks` | **Supported** |
| Other Exynos 2100 devices | TBA | TBA | *Coming Soon* |

> **Warning:** Flashing this on unsupported Exynos 2100 devices (such as the S21+ or S21 Ultra) before official support is added **will brick your phone.**

### Supported Hardware Specs (Current)

| | |
| :--- | :--- |
| **SoC** | Samsung Exynos 2100 (`S5E9840`) |
| **Device** | Samsung Galaxy S21 5G |
| **Model** | SM-G991N (Korean variant) |
| **Codename** | `o1sks` |

---

## How It Works

AstolfoEFI does **not** replace your stock bootloader. It runs *on top of it*.

```
Stock ABL  →  BootShim  →  UEFI (Project Mu)  →  OS Bootloader
```

1. **The Hijack** — The stock bootloader is tricked into loading AstolfoEFI as if it were a kernel. A tiny `BootShim` stub relocates the firmware into RAM and jumps to it.
2. **The UEFI Environment** — Project Mu's DXE drivers initialize the display, storage, USB, and buttons. ACPI tables are generated so the OS can discover the hardware (Windows on ARM requires this — it does not probe).
3. **The Handoff** — The UEFI Boot Manager scans for a bootable EFI application (Windows Boot Manager, GRUB, or the Linux EFI stub) and launches it.

---

## Features

- **Windows on ARM** — Boot Windows 11 / 10 ARM64 (compatible drivers required)
- **Linux** — Mainline or custom kernels via UEFI
- **Project Mu Foundation** — Microsoft's battle-tested UEFI framework
- **Silicium Ecosystem** — Inherits tooling, drivers, and community work from Mu-Silicium

---

## Getting Started

AstolfoEFI is a direct fork of Mu-Silicium — upstream guides apply.

**1. Read the docs**
- [Mu-Silicium Building Guide](https://github.com/Project-Silicium/Mu-Silicium/blob/main/Building.md)
- [Porting Guides](https://github.com/Project-Silicium/Guides/blob/main/README.md)

**2. Check status**
- See the upstream `Status.md` for the current state of Exynos 2100 support.

**3. Build**
- Standard EDK2 / Mu build process with the AArch64 cross-compiler toolchain.

**4. Flash**
- Proceed with **extreme caution** — you are modifying your boot chain.

---

## License & Legal Safety

> **Read this before distributing or reusing any code.**

AstolfoEFI is a fork of Mu-Silicium, which is built on Project Mu. **You cannot relicense the whole repository under a single new license** — doing so violates copyright and can expose you to legal liability.

The licensing structure of upstream is preserved exactly.

### Main codebase — `BSD-2-Clause-Patent`

All original code and modifications (unless explicitly stated otherwise) fall under **BSD-2-Clause-Patent** — the same license used by [Project Mu](https://microsoft.github.io/mu/) and the bulk of Mu-Silicium.

Permissive. Allows modification, redistribution, and commercial use — provided copyright notices are **retained**. Includes a patent grant.

### GPL directories — `GPLv2 or later`

The following directories are licensed under **GPLv2+**:

```
GPLDrivers/
GPLApplications/
GPLLibrary/
```

Modifying or distributing code from these directories requires full GPLv2+ compliance (source availability, etc.).

### You may

- Add your own copyright for new Exynos 2100-specific code
- Keep the project open-source under the same dual-license structure
- Clearly state that *"AstolfoEFI is a fork of Mu-Silicium"*

### You may not

- Relicense the entire repository under MIT, Apache, or any other single license
- Remove or alter original copyright notices from Microsoft, Mu-Silicium contributors, or WOA-Project
- Distribute as a closed-source product

> **Not legal advice.** For wide or commercial distribution, consult a lawyer specializing in open-source software. To stay safe, **mirror the exact `LICENSE` and `LICENSE-GPL` files from Mu-Silicium** into this project's root.

---

## Credits

None of this would exist without:

- **[Microsoft Project Mu](https://microsoft.github.io/mu/)** — the UEFI framework powering everything
- **[Project Silicium / Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)** — the upstream this fork is based on
- **[WOA-Project](https://github.com/WOA-Project/)** — `mu_andromeda_platforms`, the base for this work
- **[Project Aloha](https://github.com/Project-Aloha/)** — reference implementations for Exynos / ARM SoCs
- **[sonic011gamer](https://github.com/sonic011gamer/)** & **[halal-beef](https://github.com/halal-beef/)** — foundational Exynos UEFI work

---

## Disclaimer

**Flash at your own risk.** Modifying firmware can **hard-brick** your device. AstolfoEFI and its contributors are **not responsible** for any damage, data loss, or voided warranties.

This project is **not affiliated with, endorsed by, or sponsored by** Samsung Electronics or Microsoft. *Samsung*, *Galaxy*, and *Exynos* are trademarks of Samsung Electronics. *Windows* is a trademark of Microsoft Corporation.
