//
// Copyright (c) 2012-2013, ARM Limited. All rights reserved.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

ASM_FUNC (PlatformAssemblyInitialize)
  // Save incoming S-Boot x0 (live DTB pointer) to 0x9DE40000
  mov   x9, x0
  cbz   x9, .Lskip_dtb

  // Check FDT magic 0xd00dfeed (0xedfe0dd0 in little-endian memory)
  ldr   w10, [x9]
  movz  w11, #0x0dd0
  movk  w11, #0xedfe, lsl #16
  cmp   w10, w11
  b.ne  .Lskip_dtb

  // Read big-endian totalsize at [x9 + 4] and byte-swap
  ldr   w10, [x9, #4]
  rev   w10, w10

  // Clamp copy size to 1 MiB (0x100000)
  movz  w11, #0x0000
  movk  w11, #0x0010, lsl #16
  cmp   w10, w11
  csel  w10, w10, w11, ls

  // Align size up to 8 bytes
  add   w10, w10, #7
  bic   w10, w10, #7

  // Destination = 0x9DE40000
  movz  x12, #0x0000
  movk  x12, #0x9de4, lsl #16

.Lcopy_dtb_loop:
  cbz   w10, .Lskip_dtb
  ldr   x13, [x9], #8
  str   x13, [x12], #8
  sub   w10, w10, #8
  b     .Lcopy_dtb_loop

.Lskip_dtb:
  ret
