/* SPDX-License-Identifier: MIT
 * Copyright (c) Dmitry Osipenko 2018
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Source-over scheduling/target fetch reference:
 * grate-driver/xf86-video-opentegra 9be4b4aa7c81b9b43496e8621954a0f4b343f3b1
 * src/exa/shaders/blend_over/blend_over_solid_src_empty_mask_dst_alpha/fragment.asm
 * (Dmitry Osipenko 2018). Original PSEQ 0081000A reads rt1 into r2/r3;
 * original MAD computes (-dst)*(srcAlpha-1)+src and stores r0/r1.
 * Here a packed constant-color EXEC precedes the same blend epilogue.
 */
pseq_to_dw_exec_nb = 2
alu_buffer_size = 1
.uniforms
    [0] = "red";
    [1] = "green";
    [2] = "blue";
    [3] = "alpha";
.asm
EXEC
    ALU:
        ALU0: MAD r0.l, u0, #1, #0 (sat)
        ALU1: MAD r0.h, u1, #1, #0 (sat)
        ALU2: MAD r1.l, u2, #1, #0 (sat)
        ALU3: MAD r1.h, u3, #1, #0 (sat)
;
EXEC
    PSEQ: 0x0081000A
    ALU:
        ALU0: MAD r0.l, -r2.l, r1.h-1, r0.l (sat)
        ALU1: MAD r0.h, -r2.h, r1.h-1, r0.h (sat)
        ALU2: MAD r1.l, -r3.l, r1.h-1, r1.l (sat)
        ALU3: MAD r1.h, -r3.h, r1.h-1, r1.h (sat)
    DW: store rt1, r0, r1
;
