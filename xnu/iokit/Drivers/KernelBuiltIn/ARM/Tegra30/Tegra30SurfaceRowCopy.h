/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_ROW_COPY_H
#define TEGRA30_SURFACE_ROW_COPY_H
#include <stdint.h>
namespace TegraSurfaceRowCopy {
// Copy the logical pixels, zero every destination padding byte, and never
// read caller row padding or bytes beyond the final logical row. All shape,
// extent and overlap checks precede the first write. No cache/ownership change.
bool copy(void *destination,uint32_t destinationBytes,uint32_t destinationRow,
          const void *source,uint32_t sourceBytes,uint32_t sourceRow,
          uint32_t logicalRowBytes,uint32_t rows);
}
#endif
