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

// Source UV is independent of screen position. Background UV follows the
// full-target viewport: (clip.xy + 1) / 2, with affine input W fixed to one.
.exports
 [0] = "position";
 [7] = "sourceUV";
 [8] = "backgroundUV";
.attributes
 [0] = "position";
 [1] = "sourceUV";
.constants
 [0].x = 0.5;
 [0].y = 0.5;
 [0].z = 0.5;
 [0].w = 0.5;
.asm
 EXEC(export[0]=vector) MOVv r63.xyzw, a[0].xyzw;
 EXEC(export[7]=vector) MOVv r63.xy**, a[1].xyzw;
 EXEC(export[8]=vector) MADv r63.xy**, a[0].xyzw, c[0].xxxx, c[0].xxxx;
