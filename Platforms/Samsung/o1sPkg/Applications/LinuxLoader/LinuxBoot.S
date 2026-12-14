//
// Copyright (c) 2026, AstolfoEFI contributors.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

// Set to 1 only for a one-off handoff checkpoint on o1s.
#define LINUX_BOOT_DEBUG_FRAMEBUFFER 0

ASM_FUNC (Arm64MaskInterrupts)
  msr   daifset, #0xf
  dsb   sy
  isb
  ret

// x0 = physical kernel Image entry (base + text_offset); x1 = physical DTB address.
ASM_FUNC (Arm64LinuxBoot)
  mov   x9, x0
  mov   x0, x1
  mov   x1, xzr
  mov   x2, xzr
  mov   x3, xzr

  msr   daifset, #0xf
  dsb   sy
  isb

  // LinuxLoader cleaned image_size, the full initrd, and the DTB allocation.
  ic    iallu
  dsb   sy
  isb

  mrs   x5, CurrentEL
  cmp   x5, #0x8
  b.eq  .Ldisable_el2
  cmp   x5, #0x4
  b.eq  .Ldisable_el1
  b     .Lhalt

.Ldisable_el2:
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
  // Register-only sequence from here to BR: no SP accesses and no calls.
  mov   x4, x9

#if LINUX_BOOT_DEBUG_FRAMEBUFFER
  // o1s MemoryMapLib reserves 0xFA000000..0xFA9FFFFF for the display.
  // 1080x2400 = 0x279000 pixels / 0x9E3400 bytes; opaque green is 0xFF00FF00.
  movz  x10, #0xFA00, lsl #16
  movz  w11, #0xFF00
  movk  w11, #0xFF00, lsl #16
  movz  x12, #0x9000
  movk  x12, #0x27, lsl #16
.Lpaint_framebuffer:
  str   w11, [x10], #4
  subs  x12, x12, #1
  b.ne  .Lpaint_framebuffer
  dsb   sy
#endif

  br    x4

.Lhalt:
  wfe
  b     .Lhalt
