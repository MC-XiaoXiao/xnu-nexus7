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

/* Tegra30/common subset of Grate ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d.
 * Tegra114-only resets omitted. Included inside CommandWriter::reset(). */
/* Tegra30 specific stuff */
	emit( immediate(0x907, 0x0000));
	emit( immediate(0x908, 0x0000));
	emit( immediate(0x909, 0x0000));
	emit( immediate(0x90a, 0x0000));
	emit( immediate(0x90b, 0x0000));
	emit( immediate(0xb00, 0x0003));

	/*
	 * 0x75x should be written after 0xb00, otherwise non-pow2
	 * textures are corrupted. Reason is unknown. Looks like
	 * combination of 0x75x register bits affects the texture size.
	 *
	 * The 0x75x registers contain garbage after machine's power-off,
	 * but values are retained on soft reboot.
	 */
	emit( increment(0x750, 0x0010));
	for (i = 0; i < 16; i++)
		emit( 0x00000000);

	emit( immediate(0x7e0, 0x0001));
	emit( immediate(0x7e1, 0x0000));

	emit( immediate(0xb01, 0x0000));
	emit( immediate(0xb04, 0x0000));
	emit( immediate(0xb06, 0x0000));
	emit( immediate(0xb07, 0x0000));
	emit( immediate(0xb08, 0x0000));
	emit( immediate(0xb09, 0x0000));
	emit( immediate(0xb0a, 0x0000));
	emit( immediate(0xb0b, 0x0000));
	emit( immediate(0xb0c, 0x0000));
	emit( immediate(0xb0d, 0x0000));
	emit( immediate(0xb0e, 0x0000));
	emit( immediate(0xb0f, 0x0000));
	emit( immediate(0xb10, 0x0000));
	emit( immediate(0xb11, 0x0000));
	emit( immediate(0xb12, 0x0000));
	emit( immediate(0xb14, 0x0000));
	emit( immediate(0xe40, 0x0000));
	emit( immediate(0xe41, 0x0000));

	/* Common stuff */
	emit( immediate(0x00d, 0x0000));
	emit( immediate(0x00e, 0x0000));
	emit( immediate(0x00f, 0x0000));
	emit( immediate(0x010, 0x0000));
	emit( immediate(0x011, 0x0000));
	emit( immediate(0x012, 0x0000));
	emit( immediate(0x013, 0x0000));
	emit( immediate(0x014, 0x0000));
	emit( immediate(0x015, 0x0000));
	emit( immediate(0x120, 0x0000));
	emit( immediate(0x122, 0x0000));
	emit( immediate(0x124, 0x0007));
	emit( immediate(0x125, 0x0000));
	emit( immediate(0x126, 0x0000));

	emit( increment(0x200, 0x0005));
	emit( 0x00000011);
	emit( 0x0000ffff);
	emit( 0x00ff0000);
	emit( 0x00000000);
	emit( 0x00000000);

	emit( immediate(0x209, 0x0000));
	emit( immediate(0x20a, 0x0000));
	emit( immediate(0x20b, 0x0003));
	emit( immediate(0x300, 0x0000));
	emit( immediate(0x301, 0x0000));

	emit( increment(0x343, 0x0019));
	emit( 0xb8e00000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000105);
	emit( 0x3f000000);
	emit( 0x3f800000);
	emit( 0x3f800000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x3f000000);
	emit( 0x3f800000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000205);

	emit( mask(0x354, 0x0009));
	emit( 0x3efffff0);
	emit( 0x3efffff0);

	emit( increment(0x358, 0x0003));
	emit( 0x3f800000);
	emit( 0x3f800000);
	emit( 0x3f800000);

	emit( immediate(0x363, 0x0000));
	emit( immediate(0x364, 0x0000));

	emit( immediate(0x400, 0x07ff));
	emit( immediate(0x401, 0x07ff));

	emit( increment(0x402, 0x0012));
	emit( 0x00000040);
	emit( 0x00000310);
	emit( 0x00000000);
	emit( 0x000fffff);
	emit( 0x00000001);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x1fff1fff);
	emit( 0x00000000);
	emit( 0x00000006);
	emit( 0x00000000);
	emit( 0x00000008);
	emit( 0x00000048);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);

	emit( immediate(0x500, 0x0000));
	emit( immediate(0x501, 0x0007));
	emit( immediate(0x502, 0x0000));
	emit( immediate(0x503, 0x0000));

	emit( increment(0x520, 0x0020));
	for (i = 0; i < 32; i++)
		emit( 0x00000000);

	emit( immediate(0x540, 0x0000));
	emit( immediate(0x542, 0x0000));
	emit( immediate(0x543, 0x0000));
	emit( immediate(0x544, 0x0000));
	emit( immediate(0x545, 0x0000));
	emit( immediate(0x546, 0x0000));
	emit( immediate(0x60e, 0x0000));
	emit( immediate(0x702, 0x0000));
	emit( immediate(0x740, 0x0001));
	emit( immediate(0x741, 0x0000));
	emit( immediate(0x742, 0x0000));
	emit( immediate(0x902, 0x0000));
	emit( immediate(0x903, 0x0000));

	emit( increment(0xa00, 0x000d));
	emit( 0x00000e00);
	emit( 0x00000000);
	emit( 0x000001ff);
	emit( 0x000001ff);
	emit( 0x000001ff);
	emit( 0x00000030);
	emit( 0x00000020);
	emit( 0x000001ff);
	emit( 0x00000100);
	emit( 0x0f0f0f0f);
	emit( 0x00000000);
	emit( 0x00000000);
	emit( 0x00000000);

	emit( immediate(0xe20, 0x0000));
	emit( immediate(0xe21, 0x0000));
	emit( immediate(0xe22, 0x0000));
	emit( immediate(0xe25, 0x0000));
	emit( immediate(0xe26, 0x0000));
	emit( immediate(0xe27, 0x0000));
	emit( immediate(0xe28, 0x0000));
	emit( immediate(0xe29, 0x0000));

	