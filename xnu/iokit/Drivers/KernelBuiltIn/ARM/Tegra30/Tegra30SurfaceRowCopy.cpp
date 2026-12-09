/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceRowCopy.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#include <strings.h>
#endif
namespace TegraSurfaceRowCopy {
bool copy(void *destination,uint32_t destinationBytes,uint32_t destinationRow,
          const void *source,uint32_t sourceBytes,uint32_t sourceRow,
          uint32_t logicalRowBytes,uint32_t rows) {
    if(!destination || !source || !rows || !logicalRowBytes ||
       logicalRowBytes>destinationRow || logicalRowBytes>sourceRow)return false;
    const uint64_t output=(uint64_t)destinationRow*rows;
    const uint64_t input=(uint64_t)sourceRow*(rows-1)+logicalRowBytes;
    if(output>destinationBytes || input>sourceBytes)return false;
    const uintptr_t a=(uintptr_t)destination,b=(uintptr_t)source,maximum=~uintptr_t(0);
    if(a>maximum-destinationBytes || input>maximum || b>maximum-(uintptr_t)input ||
       (a<b+(uintptr_t)input && b<a+destinationBytes))return false;
    unsigned char *out=(unsigned char *)destination;
    const unsigned char *in=(const unsigned char *)source;
    if(destinationRow==logicalRowBytes && sourceRow==logicalRowBytes) {
        memcpy(out,in,(uint32_t)output);
    }else for(uint32_t y=0;y<rows;++y) {
        memcpy(out+y*destinationRow,in+y*sourceRow,logicalRowBytes);
        if(destinationRow>logicalRowBytes)
            bzero(out+y*destinationRow+logicalRowBytes,destinationRow-logicalRowBytes);
    }
    if(output<destinationBytes)bzero(out+(uint32_t)output,destinationBytes-(uint32_t)output);
    return true;
}
}
