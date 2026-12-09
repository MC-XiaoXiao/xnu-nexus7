/*
 * Copyright (c) 2012, 2013 Erik Faye-Lund
 * Copyright (c) 2013 Thierry Reding
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

// Premultiplied source-over for an affine quad. tex0 uses source UV (TRAM0),
// tex1 uses screen UV (TRAM1). u0.l is exact Q8 opacity in [0,256].
// RT1 is separate storage. Pixels outside coverage/scissor are untouched.
pseq_to_dw_exec_nb = 3
alu_buffer_size = 1
.asm
EXEC
 MFU: sfu: rcp r4
      mul0: bar, sfu, bar0
      mul1: bar, sfu, bar1
      ipl: t0.fp20, t0.fp20, NOP, NOP
;
EXEC
 TEX: tex r2, r3, tex0, r0, r1, r2
 ALU:
  ALU0: MAD r2.l*, r2.l, u0.l, #0
  ALU1: MAD r2.*h, r2.h, u0.l, #0
  ALU2: MAD r3.l*, r3.l, u0.l, #0
  ALU3: MAD r3.*h, r3.h, u0.l, #0
;
EXEC
 MFU: sfu: rcp r4
      mul0: bar, sfu, bar0
      mul1: bar, sfu, bar1
      ipl: t1.fp20, t1.fp20, NOP, NOP
 ALU:
  ALU0: MAD g0.lh, -r3.h, #1, #1
;
EXEC
 TEX: tex r0, r1, tex1, r0, r1, r2
 ALU:
  ALU0: MAD r2.l*, r0.l, g0, r2.l (sat)
  ALU1: MAD r2.*h, r0.h, g0, r2.h (sat)
  ALU2: MAD r3.l*, r1.l, g0, r3.l (sat)
  ALU3: MAD r3.*h, r1.h, g0, r3.h (sat)
 DW: store rt1, r2, r3
;
