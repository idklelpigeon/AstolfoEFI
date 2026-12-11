# ⚡ AstolfoEFI

> **Custom UEFI firmware for the Exynos 2100 — because your Galaxy S21 deserves to boot something other than Android.**

[![License: BSD-2-Clause-Patent](https://img.shields.io/badge/License-BSD--2--Clause--Patent-blue.svg)](https://opensource.org/licenses/BSD-2-Clause-Patent)
[![GPL v2+](https://img.shields.io/badge/License-GPL%20v2%2B-red.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html)
[![Platform: Exynos 2100](https://img.shields.io/badge/Platform-Exynos%202100%20(S5E9840)-green.svg)]()
[![Device: SM-G991N](https://img.shields.io/badge/Device-SM--G991N%20(o1sks)-orange.svg)]()

---

## 📖 What is AstolfoEFI?

**AstolfoEFI** is a focused, no-nonsense fork of [Project Silicium (Mu-Silicium)](https://github.com/Project-Silicium/Mu-Silicium). While Mu-Silicium aims to support a broad range of ARM64 devices, AstolfoEFI is built **exclusively** for the **Samsung Exynos 2100** platform and the **Galaxy S21 5G (SM-G991N / `o1sks`)**.

The goal is simple: replace the stock bootloader with a custom UEFI environment so you can boot **Windows on ARM**, **Linux**, or other operating systems on hardware that was never officially meant to run them.

## 🎯 Supported Hardware

| Component | Specification |
| :--- | :--- |
| **SoC** | Samsung Exynos 2100 (internal ID: `S5E9840`) |
| **Device** | Samsung Galaxy S21 5G |
| **Model** | SM-G991N (Korean variant) |
| **Codename** | `o1sks` |

> **Note:** This project is *strictly* for the `o1sks` platform. Do not attempt to flash it on other Exynos 2100 devices (like the S21+ or S21 Ultra) without extensive porting. You will brick your device.

## ✨ Features

- **Windows on ARM Support** — Boot Windows 11/10 ARM64 builds (requires compatible drivers).
- **Linux Bootability** — Run mainline or custom Linux kernels via UEFI.
- **Project Mu Foundation** — Built on Microsoft's robust [Project Mu](https://microsoft.github.io/mu/) UEFI framework.
- **Mu-Silicium Ecosystem** — Inherits the tooling, drivers, and community knowledge from the Silicium project.

## 🚀 Getting Started

Since AstolfoEFI is a direct fork of Mu-Silicium, the **building and porting guides are largely identical**.

1. **Read the Upstream Guides:** Start with the [Mu-Silicium Building Guide](https://github.com/Project-Silicium/Mu-Silicium/blob/main/Building.md) and the [Porting Guides](https://github.com/Project-Silicium/Guides/blob/main/README.md).
2. **Check Device Status:** Refer to the upstream `Status.md` for the current state of Exynos 2100 support (if available).
3. **Build:** Follow the standard EDK2 / Mu build process. Ensure you have the AArch64 cross-compiler toolchain installed.
4. **Flash:** Proceed with extreme caution. You are modifying your device's bootloader.

## ⚖️ License & Legal Safety

**This is the most important section. Read it carefully.**

Because AstolfoEFI is a fork of Mu-Silicium, which itself is built on Project Mu, **you cannot simply choose a single new license for the entire repository.** Doing so would violate copyright and could expose you to legal liability.

AstolfoEFI **preserves the exact same licensing structure** as its upstream:

### 1. Main Codebase — BSD-2-Clause-Patent

All original code and modifications in this repository (unless otherwise explicitly stated) are licensed under the **BSD-2-Clause-Patent** license. This is the same license used by [Project Mu](https://microsoft.github.io/mu/) and the bulk of Mu-Silicium.

This is a permissive, open-source license that allows modification, redistribution, and commercial use, provided you retain the copyright notice. The "Patent" clause also provides a patent grant, which is good for legal safety.

### 2. GPL Directories — GPLv2 or Later

The following directories contain code licensed under the **GNU General Public License v2.0 (or later)**:

- `GPLDrivers/`
- `GPLApplications/`
- `GPLLibrary/`

If you modify or distribute code from these directories, you **must** comply with the GPLv2+ terms (e.g., making the source code available).

### What You *Can* Do

- **Add your own copyright** for the new Exynos 2100-specific code you write (e.g., "Copyright (c) 2026 [Your Name]").
- **Keep the project open-source** under the same dual-license structure.
- **State** that "AstolfoEFI is a fork of Mu-Silicium" in your documentation.

### What You *Cannot* Do

- **Relicense the entire repository** under MIT, Apache, or any other single license.
- **Remove or alter** the original copyright notices from Microsoft, the Mu-Silicium contributors, or the WOA-Project.
- **Sell** the project as a closed-source product.

> **Disclaimer:** This is not legal advice. If you intend to distribute this firmware widely or commercially, consult a lawyer specializing in open-source software. To be safe, **mirror the exact `LICENSE` and `LICENSE-GPL` files from the Mu-Silicium repository** into your project root.

## 🙏 Credits

AstolfoEFI stands on the shoulders of giants. None of this would be possible without:

- **[Microsoft Project Mu](https://microsoft.github.io/mu/)** — The UEFI framework powering it all.
- **[Project Silicium / Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)** — The upstream project this fork is based on.
- **[WOA-Project](https://github.com/WOA-Project/)** — For `mu_andromeda_platforms`, the base for this work.
- **[Project Aloha](https://github.com/Project-Aloha/)** — Reference implementations for Exynos/ARM SoCs.
- **[sonic011gamer](https://github.com/sonic011gamer/)** & **[halal-beef](https://github.com/halal-beef/)** — For their foundational work on Exynos-related UEFI.

## ⚠️ Disclaimer

**Flash at your own risk.** Modifying firmware can **hard-brick** your device. AstolfoEFI and its contributors are **not responsible** for any damage, data loss, or voided warranties resulting from the use of this software. This project is **not affiliated with, endorsed by, or sponsored by Samsung Electronics or Microsoft.** "Samsung," "Galaxy," and "Exynos" are trademarks of Samsung Electronics. "Windows" is a trademark of Microsoft Corporation.

---

### 💡 A Note on the Name

"Astolfo" is a great choice for a codename—it's memorable and fits the hacker/enthusiast aesthetic perfectly. Just be aware that the character *Astolfo* is from the *Fate* franchise (Type-Moon). Using the name for a free, open-source firmware project is generally fine, but avoid using official artwork or implying endorsement from Type-Moon/Aniplex in your branding. Keep the banner abstract or use original art.
