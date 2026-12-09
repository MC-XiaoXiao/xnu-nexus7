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

/* Generated with Grate ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d assembler, Tegra30.
 * Sources in Shaders/. Fixed internal upload packets, never user packets. */
static const uint32_t quadVertex[]={
0x42050000,
0x22060008,
0x401f806c,
0x0040000d,
0x8106c003,
0x6001e000,
0x401f806c,
0x0040010d,
0x8106c003,
0x6001801d,
};
static const uint32_t copyFragment[]={
0x25410002,
0x00000000,
0x00000000,
0x45000000,
0x26010002,
0x00000001,
0x00000000,
0x26040002,
0x104e51ba,
0x00000102,
0x27010002,
0x00000000,
0x00000420,
0x28010002,
0x00000000,
0x00000000,
0x28040000,
0x28060002,
0x00000000,
0x00000000,
0x29010002,
0x00000000,
0x00028005,
};
static const uint32_t quadLinker[]={
0x13000002,
0x00000008,
0x000032dc,
};

// Shaders/source-over.fs; three EXEC batches, two ALU packets.
static const uint32_t sourceOverFragment[]={
0x25410003,
0x00000000,
0x00000000,
0x00000000,
0x45000000,
0x26010003,
0x00000001,
0x00000000,
0x00000000,
0x26040002,
0x104e51ba,
0x00000102,
0x27010003,
0x00000000,
0x00000420,
0x00000401,
0x28010003,
0x00000000,
0x00000001,
0x00000005,
0x28040010,
0x000860ea,
0x3f41fa00,
0x000fe7e8,
0x3e41f200,
0x000fe7e8,
0x3e41f200,
0x000fe7e8,
0x3e41f200,
0x01012008,
0x20002200,
0x01014028,
0x20002a00,
0x0101a048,
0x20003200,
0x0101c068,
0x20003a00,
0x28060003,
0x00000000,
0x00000000,
0x00000000,
0x29010003,
0x00000000,
0x00000000,
0x00028005,
};
