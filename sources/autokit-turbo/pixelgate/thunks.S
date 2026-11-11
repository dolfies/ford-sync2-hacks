@ Export thunks: tail-jump to the vendor NEON routine. r0-r3, sp and lr are
@ untouched, so stack-passed arguments arrive exactly as the caller left them.
        .text
        .align  2

.macro  thunk name, idx
        .global \name
\name:
        ldr     ip, =akt_pixel_fn
        ldr     pc, [ip, #\idx * 4]
.endm

thunk   MixPixel, 0
thunk   MixPixel_Font, 1
thunk   CopyPixel, 2
thunk   MixColor, 3
        .ltorg
