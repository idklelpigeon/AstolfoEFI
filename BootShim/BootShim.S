_Head:
  adr   x1, _Payload    /* Set _Entry address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
_StackBase:
  .quad FD_BASE         /* Text Offset */

_StackSize:
  .quad FD_SIZE         /* Image Size */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#endif

_Start:
  /* Initialize debug log at 0x9DE40000 and write "BOOTSHIM\n" */
  ldr   x7, =0x9DE40000
  ldr   w8, =0x43474244
  str   w8, [x7, #0]
  str   wzr, [x7, #4]
  mov   w8, #9
  str   w8, [x7, #8]
  ldr   w8, =0x544F4F42
  str   w8, [x7, #12]
  ldr   w8, =0x4D494853
  str   w8, [x7, #16]
  mov   w8, #0x0A
  strb  w8, [x7, #20]
  dc    cvac, x7
  dsb   sy

  mov   x4, x1
  ldr   x5, =FD_BASE
  cmp   x4, x5
  beq   _CacheFlush
  ldr   x6, =FD_SIZE

_CopyLoop:
  ldp   x2, x3, [x4], #16
  stp   x2, x3, [x5], #16
  subs  x6, x6, #16
  b.ne  _CopyLoop

_CacheFlush:
  /* Clean D-cache to PoC for [FD_BASE, FD_BASE + FD_SIZE) */
  ldr   x7, =FD_BASE
  ldr   x8, =FD_SIZE
  add   x8, x7, x8

_CacheCleanLoop:
  dc    cvac, x7
  add   x7, x7, #64
  cmp   x7, x8
  b.lo  _CacheCleanLoop

  dsb   sy
  ic    iallu
  dsb   sy
  isb

  ldr   x5, =FD_BASE

_Entry:
  br    x5

_Dead:
  b     _Dead

.text
.align 4

_Payload:
