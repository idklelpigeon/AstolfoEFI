//
// Copyright (c) 2026, AstolfoEFI contributors.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

// Enabled for the next o1s diagnostic boot. Framebuffer mode/base are passed
// from the exact SimpleFbDxe memory-map and PCD configuration.
#define LINUX_BOOT_DEBUG_FRAMEBUFFER 1

ASM_FUNC (Arm64MaskInterrupts)
  msr   daifset, #0xf
  dsb   sy
  isb
  ret

// x0 = kernel Image entry; x1 = DTB; x2 = framebuffer base;
// x3 = width; x4 = height; x5 = bits-per-pixel.
ASM_FUNC (Arm64LinuxBoot)
  // Keep the kernel entry and DTB in scratch registers until final handoff.
  mov   x9, x0
  mov   x8, x1
  mov   x10, x2
  mov   x11, x3
  mov   x12, x4
  mov   x13, x5

  msr   daifset, #0xf
  dsb   sy
  isb

  // LinuxLoader cleans image_size, initrd, DTB, and framebuffer cache lines.
  ic    iallu
  dsb   sy
  isb

  // CurrentEL[3:2] is the exception-level number. At EL1 (1 after the
  // shift), control flow must never execute an EL2 system-register access.
  mrs   x10, CurrentEL
  lsr   x10, x10, #2
  cmp   x10, #2
  b.eq  .Ldisable_el2
  cmp   x10, #1
  b.eq  .Ldisable_el1
  b     .Lhalt

.Ldisable_el2:
  // Hand Linux a clean AArch64 EL2 context. Allow EL1 physical/virtual
  // counter access, zero the virtual offset, set the Linux coprocessor-trap
  // baseline, and advertise AArch64 EL1 through HCR_EL2.RW.
  mov   x6, #3
  msr   cnthctl_el2, x6
  msr   cntvoff_el2, xzr
  mov   x6, #0x33ff
  msr   cptr_el2, x6
  movz  x6, #0x8000, lsl #16
  msr   hcr_el2, x6
  isb

  mrs   x5, sctlr_el2
  mov   x6, #0x1005
  bic   x5, x5, x6
  dsb   sy
  msr   sctlr_el2, x5
  dsb   sy
  isb
  ic    iallu
  dsb   sy
  isb
  b     .Lhandoff

.Ldisable_el1:
  mrs   x5, sctlr_el1
  mov   x6, #0x1005
  bic   x5, x5, x6
  dsb   sy
  msr   sctlr_el1, x5
  dsb   sy
  isb
  ic    iallu
  dsb   sy
  isb

.Lhandoff:
  // Restore framebuffer base after x10 was used to inspect CurrentEL.
  mov   x10, x2

  // The o1s display buffer is reserved DRAM marked WRITE_THROUGH in the map.
  // With SCTLR.M=0 and SCTLR.C=0 these are direct physical, uncached stores.
#if LINUX_BOOT_DEBUG_FRAMEBUFFER
  cbz   x10, .Lskip_framebuffer
  cmp   x13, #32
  b.ne  .Lskip_framebuffer
  cbz   x11, .Lskip_framebuffer

  // Full-width 8-row bright green bar at y=120 (32bpp byte stride).
  // Skip if the framebuffer cannot contain rows 120 through 127.
  cmp   x12, #128
  b.lo  .Lskip_framebuffer
  mov   x14, #120
  mul   x15, x11, x14
  lsl   x15, x15, #2
  add   x10, x10, x15
  mov   x14, #8
  mov   x12, x14
  mul   x11, x11, x12
  movz  w14, #0xFF00
  movk  w14, #0xFF00, lsl #16
.Lpaint_framebuffer:
  str   w14, [x10], #4
  subs  x11, x11, #1
  b.ne  .Lpaint_framebuffer
  dsb   sy
.Lskip_framebuffer:
#endif

  // Final Linux AArch64 boot protocol registers. D-cache payload ranges were
  // cleaned/invalidated in LinuxLoader.c; the EL-specific path above disables
  // the MMU and data/instruction caches. Invalidate I-cache once more here.
  // Re-mask DAIF immediately before the final handoff. This is deliberately
  // repeated after EL-specific MMU/cache shutdown and framebuffer writes.
  msr   daifset, #0xf
  isb
  mov   x0, x8
  mov   x1, xzr
  mov   x2, xzr
  mov   x3, xzr
  dsb   sy
  ic    iallu
  dsb   sy
  isb
  br    x9

.Lhalt:
  wfe
  b     .Lhalt
