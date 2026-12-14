//
// Copyright (c) 2026, AstolfoEFI contributors.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

ASM_FUNC (Arm64MaskInterrupts)
  msr   daifset, #0xf
  dsb   sy
  isb
  ret

// x0 = physical kernel Image entry (code0); x1 = physical DTB address.
ASM_FUNC (Arm64LinuxBoot)
  mov   x9, x0
  mov   x0, x1
  mov   x1, xzr
  mov   x2, xzr
  mov   x3, xzr

  msr   daifset, #0xf
  dsb   sy
  ic    iallu
  dsb   sy
  isb

  mrs   x4, CurrentEL
  cmp   x4, #0x8
  b.eq  .Ldisable_el2
  cmp   x4, #0x4
  b.eq  .Ldisable_el1
  b     .Lhalt

.Ldisable_el2:
  mrs   x4, sctlr_el2
  mov   x5, #0x1005
  bic   x4, x4, x5
  msr   sctlr_el2, x4
  dsb   sy
  isb
  br    x9

.Ldisable_el1:
  mrs   x4, sctlr_el1
  mov   x5, #0x1005
  bic   x4, x4, x5
  msr   sctlr_el1, x4
  dsb   sy
  isb
  br    x9

.Lhalt:
  wfe
  b     .Lhalt
