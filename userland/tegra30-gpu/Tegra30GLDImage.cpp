/* SPDX-License-Identifier: BSD-2-Clause
 * Current 10B329 ARMv7 GLEngine IOSurface descriptor and public IOSurface API.
 * This prepares backing only. Drawing must import the ID through the kernel's
 * authorized surface table, which supplies all DMA geometry and addresses.
 */
#include "Tegra30GLDImage.h"
#include "Tegra30TextureLayout.h"
#include <string.h>
extern "C" {
void *IOSurfaceLookup(uint32_t);
void *IOSurfaceCreate(const void *);
int IOSurfaceLock(void *,uint32_t,uint32_t *);
int IOSurfaceUnlock(void *,uint32_t,uint32_t *);
void *IOSurfaceGetBaseAddress(void *);
uint32_t IOSurfaceGetID(void *);
size_t IOSurfaceGetWidth(void *);
size_t IOSurfaceGetHeight(void *);
size_t IOSurfaceGetBytesPerElement(void *);
size_t IOSurfaceGetBytesPerRow(void *);
size_t IOSurfaceGetAllocSize(void *);
size_t IOSurfaceGetPlaneCount(void *);
uint32_t IOSurfaceGetPixelFormat(void *);
bool IOSurfaceIsTiled(void *);
void CFRelease(const void *);
void *CFNumberCreate(const void *,int,const void *);
void *CFDictionaryCreate(const void *,const void **,const void **,int,
                         const void *,const void *);
extern const void *kIOSurfaceWidth,*kIOSurfaceHeight,*kIOSurfaceBytesPerElement,
    *kIOSurfaceBytesPerRow,*kIOSurfaceAllocSize,*kIOSurfacePixelFormat;
extern const unsigned char kCFTypeDictionaryKeyCallBacks[],kCFTypeDictionaryValueCallBacks[];
}
namespace TegraGLDImage {
namespace {
uint16_t half(const uint8_t *p,unsigned offset) {uint16_t v;memcpy(&v,p+offset,2);return v;}
uint32_t word(const uint8_t *p,unsigned offset) {uint32_t v;memcpy(&v,p+offset,4);return v;}
uint32_t cpuElement(uint32_t format,uint32_t type) {
    if(type==0x8363)return format==0x1907?2U:0U; // UNSIGNED_SHORT_5_6_5
    if(type==0x8033 || type==0x8034)return format==0x1908?2U:0U; // 4_4_4_4 / 5_5_5_1
    if(type!=0x1401)return 0;
    switch(format) {
    case 0x1906:case 0x1909:return 1; // ALPHA / LUMINANCE
    case 0x190a:return 2; // LUMINANCE_ALPHA
    case 0x1907:return 3; // RGB
    case 0x1908:case 0x80e1:return 4; // RGBA / BGRA
    default:return 0;
    }
}
bool cpuInternalFormat(uint32_t format,uint32_t type,uint16_t internal) {
    // Actual 10B329 gleSizedInternalFormat uses RGB5 (8050) for RGB/565;
    // the native level's source type supplies the six-bit green component.
    if(type==0x8363)return format==0x1907 && internal==0x8050;
    if(type==0x8033)return format==0x1908 && internal==0x8056;
    if(type==0x8034)return format==0x1908 && internal==0x8057;
    if(type!=0x1401)return false;
    switch(format) {
    case 0x1906:return internal==0x803c; // ALPHA8
    case 0x1909:return internal==0x8040; // LUMINANCE8
    case 0x190a:return internal==0x8045; // LUMINANCE8_ALPHA8
    case 0x1907:return internal==0x8051; // RGB8
    case 0x1908:case 0x80e1:return internal==0x8058; // RGBA8
    default:return false;
    }
}
uintptr_t nativeLookup(uint32_t id) {return (uintptr_t)IOSurfaceLookup(id);}
bool nativeDescribe(uintptr_t reference,uint32_t id,TegraDisplay::Geometry &out) {
    void *s=(void *)reference;
    if(!s || IOSurfaceGetID(s)!=id || IOSurfaceGetPlaneCount(s) || IOSurfaceIsTiled(s))return false;
    size_t width=IOSurfaceGetWidth(s),height=IOSurfaceGetHeight(s),
        element=IOSurfaceGetBytesPerElement(s),row=IOSurfaceGetBytesPerRow(s),bytes=IOSurfaceGetAllocSize(s);
    const uint32_t format=IOSurfaceGetPixelFormat(s);
    if(width>MaxDimension || height>MaxDimension || !TegraDisplay::clientElement(format) ||
       element!=TegraDisplay::clientElement(format) || row>16384 || bytes>TegraDisplay::MaxBytes)return false;
    TegraDisplay::Geometry g={0,0,(uint32_t)width,(uint32_t)height,format,
        (uint32_t)element,(uint32_t)row,(uint32_t)bytes};
    if(!TegraDisplay::surfaceLayout(g))return false;
    out=g;return true;
}
void nativeRelease(uintptr_t s) {CFRelease((const void *)s);}
const Runtime nativeRuntime={nativeLookup,nativeDescribe,nativeRelease};
void writePixel(uint32_t format,uint32_t type,uint8_t *output,
                uint32_t r,uint32_t g,uint32_t b,uint32_t a) {
    if(type!=0x1401) {
        uint32_t packed;
        if(type==0x8363)packed=(((r*31+127)/255)<<11)|(((g*63+127)/255)<<5)|((b*31+127)/255);
        else if(type==0x8033)packed=(((r*15+127)/255)<<12)|(((g*15+127)/255)<<8)|
            (((b*15+127)/255)<<4)|((a*15+127)/255);
        else packed=(((r*31+127)/255)<<11)|(((g*31+127)/255)<<6)|(((b*31+127)/255)<<1)|(a>=128?1U:0U);
        output[0]=(uint8_t)packed;output[1]=(uint8_t)(packed>>8);
    }else switch(format) {
    case 0x1906:output[0]=(uint8_t)a;break;
    case 0x1909:output[0]=(uint8_t)r;break;
    case 0x190a:output[0]=(uint8_t)r;output[1]=(uint8_t)a;break;
    case 0x1907:output[0]=(uint8_t)r;output[1]=(uint8_t)g;output[2]=(uint8_t)b;break;
    case 0x1908:output[0]=(uint8_t)r;output[1]=(uint8_t)g;output[2]=(uint8_t)b;output[3]=(uint8_t)a;break;
    case 0x80e1:output[0]=(uint8_t)b;output[1]=(uint8_t)g;output[2]=(uint8_t)r;output[3]=(uint8_t)a;break;
    }
}
}
uint32_t pixelBytes(uint32_t format,uint32_t type) {return cpuElement(format,type);}
bool decodeUnpack2D(const void *store,size_t bytes,uint32_t width,uint32_t height,
                    uint32_t format,uint32_t type,Unpack2D &out) {
    if(!store || bytes<32 || !width || !height || width>MaxDimension || height>MaxDimension)return false;
    const uint8_t *p=(const uint8_t *)store;
    uint32_t element=cpuElement(format,type),length=word(p,0),row=word(p,4),
        skipRows=word(p,0x10),skipPixels=word(p,0x14),alignment=word(p,0x1c);
    if(!element || ((length|row|skipRows|skipPixels)&0x80000000U) ||
       (alignment!=1 && alignment!=2 && alignment!=4 && alignment!=8))return false;
    if(!row) {
        if(!length)length=width;
        uint64_t padded=(uint64_t)length*element+alignment-1;
        if(padded>16384U+alignment-1)return false;
        row=(uint32_t)padded&~(alignment-1);
    }
    if(!row || row>16384)return false;
    uint64_t offset=(uint64_t)skipRows*row+(uint64_t)skipPixels*element;
    uint64_t extent=(uint64_t)(height-1)*row+(uint64_t)width*element;
    if(offset>0xffffffffU || extent>0xffffffffU || offset+extent>0xffffffffU)return false;
    Unpack2D pending={row,(uint32_t)offset,(uint32_t)extent};out=pending;return true;
}
bool decodeSurface(const void *descriptor,size_t bytes,Candidate &out) {
    if(!descriptor || bytes<DescriptorBytes)return false;
    const uint8_t *p=(const uint8_t *)descriptor;
    uint16_t type=half(p,0);
    // Only the IOSurface storage class. Target kind is preserved for the
    // future draw validator; this backing helper does not infer a GLES target.
    if((type&0x1c00)!=0x800 || !word(p,0xc) || !word(p,0xf4))return false;
    // One active linear image, plane zero, level zero, depth one, RGBA8 or
    // native RGB565. gliBindViewES requests L565 for internal format8d62;
    // GL_RGB/565 sized storage can carry8050. Backing format must match below.
    // Multi-plane, tiled, float, mipmapped and layered images need separate
    // kernel/texture-state support and must not enter this preparation path.
    // Original CA BGRA native windows carry option10 through gliBindViewES
    // and gliSetInteger38e into all three surface flag words. Bit8 is tiled;
    // bit4 changes view geometry. Neither may enter our linear image path.
    uint32_t flags=word(p,0x44);
    if((flags!=0 && flags!=0x10) || word(p,0x54)!=flags || word(p,0x58)!=flags)return false;
    const uint32_t internal=half(p,0xb0);
    if((internal!=0x8058 && internal!=0x8d62 && internal!=0x8050 && internal!=0x803c && internal!=0x8040 && internal!=0x8057) || half(p,0xb6)!=1 || p[0xc0] ||
       half(p,0xf0) || half(p,0xf2))return false;
    unsigned active=0;
    for(unsigned i=0;i<4;++i) {
        uint32_t slot=word(p,0x34+4*i);
        if(slot) {if(slot!=word(p,0xf4))return false;++active;}
    }
    if(active!=1)return false;
    Candidate pending={word(p,0xc),half(p,0xb2),half(p,0xb4),(uint32_t)(type&15)};
    if(!pending.width || !pending.height || pending.width>MaxDimension || pending.height>MaxDimension)return false;
    out=pending;return true;
}
bool matchesSurface(const void *descriptor,size_t bytes,const TegraDisplay::Geometry &g) {
    Candidate candidate;
    if(!decodeSurface(descriptor,bytes,candidate) || !TegraDisplay::surfaceLayout(g) ||
       g.width!=candidate.width || g.height!=candidate.height)return false;
    const uint8_t *p=(const uint8_t *)descriptor;const uint32_t internal=half(p,0xb0);
    if(internal==0x803c) {if(g.format!=TegraDisplay::Alpha8)return false;}
    else if(internal==0x8040) {if(g.format!=TegraDisplay::Luminance8)return false;}
    else if(internal==0x8057) {if(g.format!=TegraDisplay::RGB555)return false;}
    else if((internal==0x8d62 || internal==0x8050)?g.format!=TegraDisplay::RGB565:
            (g.format!=TegraDisplay::RGBA && g.format!=TegraDisplay::BGRA))return false;
    return word(p,0x44)!=0x10 || g.format==TegraDisplay::BGRA;
}
static bool decodeCpuLevel(const uint8_t *p,const uint8_t *level,uint32_t width,uint32_t height,
                           CpuImage &out,bool requirePixels) {
    uint16_t format=half(level,0x10),storage=half(level,10),pixelType=half(level,0x12);
    // +0xb is native storage flags: 20 geometry, 10 CPU current, 40 GPU
    // current, 01 client storage. NULL TexImage starts at 2000; readback
    // allocates a CPU destination before changing 40 to 10. Layout decoding
    // may inspect these states, but upload decoding requires current CPU data.
    bool storageValid=requirePixels?(storage==0x3000 || storage==0x3100):
        ((storage&0x2000) && !(storage&~0x7100U));
    // Common +b8/+ba may record an operation instead of GL pixel enums:
    // original NULL TexImage stores (2,1), CopyTexSubImage stores (4,1).
    // On the device, a NULL RGBA framebuffer texture carries (5,1), with
    // +d4 zero. This is layout/target metadata,
    // never evidence of current CPU pixels. Keep uploads on the CPU-current
    // path; an allocated GPU-current readback destination is not upload data.
    const bool nativeTarget=!requirePixels && half(p,0xb8)==5 && half(p,0xba)==1;
    // The per-level pair remains the actual bounded bitmap format/type.
    bool commonFormat=(format==half(p,0xb8) && pixelType==half(p,0xba)) ||
        (pixelType==0x1401 && half(p,0xba)==0x1401 &&
         (format==0x1908 || format==0x80e1) && (half(p,0xb8)==0x1908 || half(p,0xb8)==0x80e1)) ||
        ((half(p,0xb8)==2 || half(p,0xb8)==4) && half(p,0xba)==1) || nativeTarget;
    if(half(level,8)!=1 || !storageValid || half(level,4)!=width || half(level,6)!=height ||
       (half(level,14)!=half(level,6) && (requirePixels || word(level,0x14) || half(level,14))) ||
       !commonFormat)return false;
    CpuImage image={half(level,4),half(level,6),format,word(level,0x14),0,0,0,word(level,0),pixelType};
    if(!image.width || !image.height || image.width>MaxDimension || image.height>MaxDimension ||
       (requirePixels && !image.address))return false;
    uint32_t element=cpuElement(format,pixelType);
    // Native DirtyTextureLevelCurrentBindPointsGeom increments GFXShared+4
    // and writes that generation into level+0. It is not a format code:
    // the same uploads produce 3/6/9 or 3/7/11 with intervening SubImages.
    // Snapshot it for residency, including counter wrap. Completed CPU
    // storage state and the actual format/type determine this layout.
    if(!element || !cpuInternalFormat(format,pixelType,half(p,0xb0)))return false;
    image.outputFormat=format==0x80e1?TegraDisplay::BGRA:TegraDisplay::RGBA;
    // Original CA enables APPLE client storage and supplies row bytes.
    // GLE keeps that borrowed pointer with state3100 and a storage width
    // measured in input elements (64 logical pixels, 68 stored for row272).
    // State3000 is the existing tightly copied GLE allocation.
    uint32_t storageWidth=half(level,12);
    if(!requirePixels && !image.address && !storageWidth)storageWidth=image.width;
    if(storageWidth<image.width || (!(storage&0x100) && storageWidth!=image.width))return false;
    image.row=storageWidth*element;
    if(image.row>16384)return false;
    // The final row needs only its logical pixels; no final padding byte
    // belongs to the required caller-memory extent.
    image.bytes=(image.height-1)*image.row+image.width*element;
    if(image.address>0xffffffffU-image.bytes)return false;
    out=image;return true;
}
static bool cpuTextureHeader(const uint8_t *p) {
    const uint16_t type=half(p,0);
    // GL_TEXTURE_2D, base level zero, depth one and native CPU class1000.
    return (type&0x1c0f)==0x1003 && !(type&0x2000) && !p[0xc0] &&
        half(p,0xb6)==1 && !half(p,0xf0) && !half(p,0xf2) && !word(p,0xc) && !word(p,0xf4);
}
static bool decodeCpuImage(const void *descriptor,size_t bytes,CpuImage &out,bool requirePixels) {
    if(!descriptor || bytes<CpuDescriptorBytes)return false;
    const uint8_t *p=(const uint8_t *)descriptor;
    const uint32_t levels=word(p,0xd4);
    const bool nativeTarget=!requirePixels && half(p,0xb8)==5 && half(p,0xba)==1;
    if(!cpuTextureHeader(p) || (levels&~((1U<<MaxMipLevels)-1)) ||
       (!(levels&1U) && !(nativeTarget && !levels)))return false;
    return decodeCpuLevel(p,p+DescriptorBytes,half(p,0xb2),half(p,0xb4),out,requirePixels);
}
bool decodeCpu(const void *descriptor,size_t bytes,CpuImage &out) {return decodeCpuImage(descriptor,bytes,out,true);}
bool decodeCpuLayout(const void *descriptor,size_t bytes,CpuImage &out) {return decodeCpuImage(descriptor,bytes,out,false);}
size_t mipDescriptorBytes(const void *descriptor,size_t bytes) {
    if(!descriptor || bytes<DescriptorBytes)return 0;
    const uint8_t *p=(const uint8_t *)descriptor;
    TegraTexture::MipLayout layout;
    if(!cpuTextureHeader(p) || !TegraTexture::mipLayout(half(p,0xb2),half(p,0xb4),layout))return 0;
    const uint32_t required=(1U<<(layout.maxLevel+1))-1;
    if((word(p,0xd4)&required)!=required || (word(p,0xd4)&~((1U<<MaxMipLevels)-1)))return 0;
    return DescriptorBytes+(layout.maxLevel+1)*CpuLevelBytes;
}
bool decodeMipChain(const void *descriptor,size_t bytes,CpuMipChain &out) {
    const size_t needed=mipDescriptorBytes(descriptor,bytes);
    if(!needed || bytes<needed)return false;
    const uint8_t *p=(const uint8_t *)descriptor;
    uint32_t width=half(p,0xb2),height=half(p,0xb4);
    CpuMipChain chain={};chain.count=(needed-DescriptorBytes)/CpuLevelBytes;
    for(unsigned i=0;i<chain.count;++i) {
        CpuImage &image=chain.levels[i];
        if(!decodeCpuLevel(p,p+DescriptorBytes+i*CpuLevelBytes,width,height,image,true) ||
           image.outputFormat!=chain.levels[0].outputFormat)return false;
        if(width>1)width>>=1;
        if(height>1)height>>=1;
    }
    out=chain;return true;
}
bool decodeColorRenderbuffer(const void *descriptor,size_t bytes,CpuImage &out) {
    if(!descriptor || bytes<CpuDescriptorBytes)return false;
    const uint8_t *p=(const uint8_t *)descriptor,*level=p+DescriptorBytes;
    // gleBindRenderbuffer initializes kind2002. Storage adds class1000;
    // glRenderbufferStorageInline then records operation(5,1) at b8/ba.
    // Accept geometry-only RGBA8/RGB565/RGBA4/RGB5_A1, never multisample storage,
    // depth/stencil, a stale CPU address, or an IOSurface descriptor.
    // The native storage helper retains the requested sized internal format;
    // its per-level source pair stays RGBA/UBYTE for these packed allocations.
    const uint32_t internal=half(p,0xb0);
    if(half(p,0)!=0x3002 || word(p,0xc) || word(p,0xf4) ||
       (internal!=0x8058 && internal!=0x8d62 && internal!=0x8056 && internal!=0x8057) || half(p,0xb6)!=1 ||
       half(p,0xb8)!=5 || half(p,0xba)!=1 || p[0xc0] ||
       (word(p,0xd4)&~1U) || half(p,0xf0) || half(p,0xf2) ||
       half(level,4)!=half(p,0xb2) || half(level,6)!=half(p,0xb4) ||
       half(level,8)!=1 || (half(level,10)!=0x2000 && half(level,10)!=0x6000) ||
       half(level,0x10)!=0x1908 || half(level,0x12)!=0x1401 || word(level,0x14))return false;
    const uint32_t width=half(level,4),height=half(level,6);
    if(!width || !height || width>MaxDimension || height>MaxDimension ||
       (half(level,12) && half(level,12)!=width) ||
       (half(level,14) && half(level,14)!=height))return false;
    const uint32_t outputFormat=internal==0x8d62?TegraDisplay::RGB565:
        internal==0x8056?TegraDisplay::RGBA4444:internal==0x8057?TegraDisplay::RGBA5551:TegraDisplay::RGBA;
    const uint32_t type=internal==0x8d62?0x8363U:internal==0x8056?0x8033U:internal==0x8057?0x8034U:0x1401U;
    const uint32_t element=TegraDisplay::colorElement(outputFormat);
    CpuImage pending={width,height,internal==0x8d62?0x1907U:0x1908U,0,width*element,width*height*element,
                      outputFormat,word(level,0),type};
    out=pending;return true;
}
bool decodeAttachment(const void *descriptor,size_t bytes,Attachment &out) {
    if(!descriptor || bytes<CpuDescriptorBytes)return false;
    const uint8_t *p=(const uint8_t *)descriptor,*level=p+DescriptorBytes;
    uint32_t format=half(p,0xb0);
    if(half(p,0)!=0x3002 || (format!=TegraAttachment::Depth16 && format!=TegraAttachment::Stencil8) ||
       word(p,0xc) || word(p,0xf4) || half(p,0xb6)!=1 || half(p,0xb8)!=5 || half(p,0xba)!=1 ||
       p[0xc0] || (word(p,0xd4)&~1U) || half(p,0xf0) || half(p,0xf2) ||
       half(level,4)!=half(p,0xb2) || half(level,6)!=half(p,0xb4) || half(level,8)!=1 ||
       (half(level,10)!=0x2000 && half(level,10)!=0x6000) ||
       half(level,0x10)!=0x1908 || half(level,0x12)!=0x1401 || word(level,0x14))return false;
    Attachment image={half(level,4),half(level,6),format,word(level,0)};
    TegraAttachment::Allocate allocation={TegraAttachment::Version,format,image.width,image.height};
    if(!TegraAttachment::validate(allocation) || (half(level,12) && half(level,12)!=image.width) ||
       (half(level,14) && half(level,14)!=image.height))return false;
    out=image;return true;
}
bool decodeCpuDestination(const void *descriptor,size_t bytes,CpuImage &out) {
    CpuImage pending;
    if(!decodeCpuImage(descriptor,bytes,pending,false) || !pending.address)return false;
    out=pending;return true;
}
bool levelInfo(const void *descriptor,size_t bytes,LevelInfo &out) {
    if(!descriptor || bytes<DescriptorBytes)return false;
    LevelInfo info={};Candidate surface;
    const uint8_t *p=(const uint8_t *)descriptor;
    Attachment attachment;
    if(decodeAttachment(descriptor,bytes,attachment)) {
        info.width=attachment.width;info.height=attachment.height;info.internalFormat=attachment.format;
        if(attachment.format==TegraAttachment::Depth16)info.depth=16;else info.stencil=8;
        out=info;return true;
    }
    if(decodeSurface(descriptor,bytes,surface)) {
        uint16_t type=half(p,0);
        if((surface.kind!=2 && surface.kind!=3) ||
           (surface.kind==2 && type!=0x2802) || (surface.kind==3 && (type&0x2000)))return false;
        info.width=surface.width;info.height=surface.height;info.internalFormat=half(p,0xb0);
        if(info.internalFormat==0x8d62 || info.internalFormat==0x8050) {
            info.red=info.blue=5;info.green=6;
        }else if(info.internalFormat==0x803c)info.alpha=8;
        else if(info.internalFormat==0x8040)info.luminance=8;
        else if(info.internalFormat==0x8057){info.red=info.green=info.blue=5;info.alpha=1;}
        else info.red=info.green=info.blue=info.alpha=8;
    }else {
        CpuImage image;
        if(!decodeCpuLayout(descriptor,bytes,image) && !decodeColorRenderbuffer(descriptor,bytes,image))return false;
        info.width=image.width;info.height=image.height;info.internalFormat=half(p,0xb0);
        if(image.type==0x8363){info.red=info.blue=5;info.green=6;}
        else if(image.type==0x8033)info.red=info.green=info.blue=info.alpha=4;
        else if(image.type==0x8034){info.red=info.green=info.blue=5;info.alpha=1;}
        else switch(image.format) {
        case 0x1906:info.alpha=8;break;
        case 0x1909:info.luminance=8;break;
        case 0x190a:info.luminance=info.alpha=8;break;
        case 0x1907:info.red=info.green=info.blue=8;break;
        case 0x1908:case 0x80e1:info.red=info.green=info.blue=info.alpha=8;break;
        default:return false;
        }
    }
    out=info;return true;
}
static bool copyPixels(const CpuImage &image,const void *source,size_t sourceBytes,
                       void *destination,size_t destinationBytes,uint32_t row) {
    uint32_t element=cpuElement(image.format,image.type);
    if(!source || !destination || !image.width || !image.height ||
       image.width>MaxDimension || image.height>MaxDimension ||
       !element ||
       image.outputFormat!=(image.format==0x80e1?TegraDisplay::BGRA:TegraDisplay::RGBA) ||
       !image.row || image.row>16384 ||
       image.bytes!=(image.height-1)*image.row+image.width*element ||
       sourceBytes<image.bytes || row<image.width*4 ||
       destinationBytes<(size_t)row*image.height)return false;
    uintptr_t a=(uintptr_t)source,b=(uintptr_t)destination;
    size_t used=(size_t)row*image.height;
    if(a>(uintptr_t)-1-image.bytes || b>(uintptr_t)-1-used ||
       (a<b+used && b<a+image.bytes))return false;
    // Validate the complete source/destination before changing any byte.
    memset(destination,0,used);
    const uint8_t *s=(const uint8_t *)source;uint8_t *d=(uint8_t *)destination;
    for(uint32_t y=0;y<image.height;++y) {
        if(element==4)memcpy(d+y*row,s+y*image.row,image.width*4);
        else for(uint32_t x=0;x<image.width;++x) {
            const uint8_t *pixel=s+y*image.row+x*element;
            uint8_t *rgba=d+y*row+4*x;
            if(image.type!=0x1401) {
                uint32_t packed=(uint32_t)pixel[0]|((uint32_t)pixel[1]<<8);
                if(image.type==0x8363) {
                    rgba[0]=(uint8_t)((((packed>>11)&31U)*255U+15U)/31U);
                    rgba[1]=(uint8_t)((((packed>>5)&63U)*255U+31U)/63U);
                    rgba[2]=(uint8_t)(((packed&31U)*255U+15U)/31U);rgba[3]=255;
                }else if(image.type==0x8033) {
                    rgba[0]=(uint8_t)(((packed>>12)&15U)*17U);
                    rgba[1]=(uint8_t)(((packed>>8)&15U)*17U);
                    rgba[2]=(uint8_t)(((packed>>4)&15U)*17U);rgba[3]=(uint8_t)((packed&15U)*17U);
                }else {
                    rgba[0]=(uint8_t)((((packed>>11)&31U)*255U+15U)/31U);
                    rgba[1]=(uint8_t)((((packed>>6)&31U)*255U+15U)/31U);
                    rgba[2]=(uint8_t)((((packed>>1)&31U)*255U+15U)/31U);rgba[3]=(packed&1U)?255:0;
                }
            }else if(image.format==0x1906)rgba[3]=pixel[0];
            else if(image.format==0x1907) {
                rgba[0]=pixel[0];rgba[1]=pixel[1];rgba[2]=pixel[2];rgba[3]=255;
            }else {
                rgba[0]=rgba[1]=rgba[2]=pixel[0];
                rgba[3]=image.format==0x190a?pixel[1]:255;
            }
        }
    }
    return true;
}
bool copyCpuPixels(const CpuImage &image,const void *source,size_t sourceBytes,
                   void *destination,size_t destinationBytes,uint32_t row) {
    return row==TegraTexture::rgbaRow(image.width) &&
        copyPixels(image,source,sourceBytes,destination,destinationBytes,row);
}
bool restoreCpu(const CpuImage &image,const Binding &binding) {
    uint32_t element=cpuElement(image.format,image.type);
    if(!element || !image.width || !image.height || image.width>MaxDimension || image.height>MaxDimension ||
       !image.address || image.row<image.width*element || image.row>16384 || image.row%element ||
       image.bytes!=(image.height-1)*image.row+image.width*element || image.address>0xffffffffU-image.bytes ||
       !binding.surface || !binding.runtime.describe)return false;
    TegraDisplay::Geometry geometry;
    if(!binding.runtime.describe(binding.surface,binding.image.id,geometry) ||
       !TegraDisplay::geometry(geometry) || geometry.width!=image.width || geometry.height!=image.height ||
       geometry.row!=TegraTexture::colorRow(image.width,geometry.elementBytes))return false;
    return readRegion(binding,0,0,image.width,image.height,image.format,image.type,
                      (void *)(uintptr_t)image.address,image.row);
}
bool readRegion(const Binding &binding,uint32_t x,uint32_t y,uint32_t width,uint32_t height,
                uint32_t format,uint32_t type,void *output,uint32_t row) {
    uint32_t element=cpuElement(format,type);
    if(!output || !element || !width || !height || width>MaxDimension || height>MaxDimension ||
       row<width*element || row>16384 || !binding.surface || !binding.runtime.describe)return false;
    TegraDisplay::Geometry geometry;
    if(!binding.runtime.describe(binding.surface,binding.image.id,geometry) || !TegraDisplay::surfaceLayout(geometry) ||
       x>geometry.width || y>geometry.height || width>geometry.width-x || height>geometry.height-y)return false;
    size_t destinationBytes=(size_t)(height-1)*row+width*element;
    uintptr_t last=(uintptr_t)output;
    if(last>(uintptr_t)-1-destinationBytes)return false;
    void *surface=(void *)binding.surface;uint32_t seed=0;
    if(IOSurfaceLock(surface,1,&seed))return false; // kIOSurfaceLockReadOnly
    const uint8_t *source=(const uint8_t *)IOSurfaceGetBaseAddress(surface);
    uint8_t *destination=(uint8_t *)output;
    const size_t sourceBytes=(size_t)(geometry.height-1)*geometry.row+geometry.width*geometry.elementBytes;
    uintptr_t first=(uintptr_t)source;
    bool copied=source && first<=(uintptr_t)-1-sourceBytes &&
        !(first<last+destinationBytes && last<first+sourceBytes);
    if(copied)for(uint32_t py=0;py<height;++py)for(uint32_t px=0;px<width;++px) {
        const uint8_t *pixel=source+(y+py)*geometry.row+geometry.elementBytes*(x+px);
        const uint32_t r=TegraColor::component(pixel,geometry.format,0),g=TegraColor::component(pixel,geometry.format,1),
            b=TegraColor::component(pixel,geometry.format,2),a=TegraColor::component(pixel,geometry.format,3);
        writePixel(format,type,destination+py*row+px*element,r,g,b,a);
    }
    int unlocked=IOSurfaceUnlock(surface,1,&seed);
    return copied && !unlocked;
}
bool decodeFramebuffer(const void *descriptor,size_t descriptorBytes,
                       const void *state,size_t stateBytes,Attachments &out) {
    if(!descriptor || descriptorBytes<FramebufferDescriptorBytes ||
       !state || stateBytes<FramebufferStateBytes)return false;
    const uint8_t *d=(const uint8_t *)descriptor,*s=(const uint8_t *)state;
    // Native glFramebufferTexture2D maps GL_TEXTURE_2D to kind3 and color0
    // to slot0. Native glFramebufferRenderbuffer uses kind2000 with the same
    // GLD image handles. The owner must also match that kind against the
    // image's current descriptor. Depth8/stencil9 may contain RBOs; their
    // owner resolves format, dimensions, generation and registered identity.
    // Texture depth/stencil, cube faces, mip levels, layers and MRT stay out.
    const uint32_t mask=word(d,0xc8);
    if(!(mask&1U) || (mask&~0x301U))return false;
    for(unsigned i=0;i<10;++i) {
        const uint32_t kind=half(d,16*i),handle=word(s,4*i);
        if(mask&(1U<<i)) {
            if(!handle || (i?(kind!=0x2000):(kind!=3 && kind!=0x2000)))return false;
        }else if(kind || handle)return false;
        for(unsigned j=1;j<4;++j)if(word(d,16*i+4*j))return false;
    }
    Attachments pending={word(s,0),word(s,32),word(s,36)};out=pending;return true;
}
bool decodeFramebuffer(const void *descriptor,size_t descriptorBytes,
                       const void *state,size_t stateBytes,uint32_t &texture) {
    Attachments attachments;
    if(!decodeFramebuffer(descriptor,descriptorBytes,state,stateBytes,attachments))return false;
    texture=attachments.color;return true;
}
void release(Binding &b) {
    if(b.surface && b.runtime.release)b.runtime.release(b.surface);
    memset(&b,0,sizeof(b));
}
static bool prepareCpuImage(const void *descriptor,size_t bytes,Binding &binding,Image &output,bool target) {
    CpuImage cpu;
    if(!decodeCpuLayout(descriptor,bytes,cpu))return false;
    if(target && !renderable(cpu))return false;
    // A nonnull pointer in a GPU-current level is a readback destination,
    // not upload data. Existing rendered textures retain their own backing;
    // a fresh backing may only copy a native CPU-current allocation.
    if(cpu.address) {
        CpuImage source;
        if(!decodeCpu(descriptor,bytes,source))return false;
        cpu=source;
    }else {
        // Only geometry without CPU/GPU-current data may choose undefined
        // initial pixels. A missing pointer does not make existing rendered
        // content disposable, nor validate a broken CPU-current allocation.
        const uint16_t storage=half((const uint8_t *)descriptor+DescriptorBytes,10);
        if(storage!=0x2000 && storage!=0x2100)return false;
    }
    return preparePixels(cpu,binding,output);
}
static bool allocatePixels(uint32_t width,uint32_t height,uint32_t element,uint32_t format,Binding &pending) {
    uint32_t row=TegraTexture::colorRow(width,element),allocation=(row*height+4095)&~4095U;
    int values[6]={(int)width,(int)height,(int)element,(int)row,(int)allocation,(int)format};
    const void *keys[6]={kIOSurfaceWidth,kIOSurfaceHeight,kIOSurfaceBytesPerElement,
        kIOSurfaceBytesPerRow,kIOSurfaceAllocSize,kIOSurfacePixelFormat};
    const void *numbers[6]={};unsigned count=0;
    for(;count<6;++count) {
        numbers[count]=CFNumberCreate(0,9,&values[count]); // ARM32 kCFNumberIntType
        if(!numbers[count])break;
    }
    void *properties=count==6?CFDictionaryCreate(0,keys,numbers,6,
        kCFTypeDictionaryKeyCallBacks,kCFTypeDictionaryValueCallBacks):0;
    for(unsigned i=0;i<count;++i)CFRelease(numbers[i]);
    if(!properties)return false;
    void *surface=IOSurfaceCreate(properties);CFRelease(properties);
    if(!surface)return false;
    pending.runtime=nativeRuntime;pending.surface=(uintptr_t)surface;
    pending.image.id=IOSurfaceGetID(surface);pending.image.kind=element==2?2U:3U;
    TegraDisplay::Geometry &g=pending.image.geometry;
    if(!nativeDescribe(pending.surface,pending.image.id,g) || g.width!=width ||
       g.height!=height || g.row!=row || g.format!=format) {
        release(pending);return false;
    }
    return true;
}
bool preparePixels(const CpuImage &cpu,Binding &binding,Image &output) {
    uint32_t element=cpuElement(cpu.format,cpu.type);
    // Packed target allocation is reserved for geometry-only native color
    // renderbuffers. Ordinary CPU textures/uploads keep canonical RGBA data.
    const bool packedTarget=TegraDisplay::colorElement(cpu.outputFormat)==2;
    const uint32_t packedType=cpu.outputFormat==TegraDisplay::RGB565?0x8363U:
        cpu.outputFormat==TegraDisplay::RGBA4444?0x8033U:cpu.outputFormat==TegraDisplay::RGBA5551?0x8034U:0U;
    if(packedTarget && (cpu.address || !packedType || cpu.type!=packedType ||
       cpu.format!=(cpu.outputFormat==TegraDisplay::RGB565?0x1907U:0x1908U)))return false;
    if(!element || !cpu.width || !cpu.height || cpu.width>MaxDimension || cpu.height>MaxDimension ||
       !cpu.row || cpu.row>16384 ||
       cpu.bytes!=(cpu.height-1)*cpu.row+cpu.width*element || cpu.address>0xffffffffU-cpu.bytes ||
       (!packedTarget && cpu.outputFormat!=(cpu.format==0x80e1?TegraDisplay::BGRA:TegraDisplay::RGBA)))return false;
    Binding pending={};
    if(!allocatePixels(cpu.width,cpu.height,packedTarget?2:4,cpu.outputFormat,pending))return false;
    void *surface=(void *)pending.surface;
    const TegraDisplay::Geometry &g=pending.image.geometry;
    uint32_t seed=0;
    if(IOSurfaceLock(surface,0,&seed)) {release(pending);return false;}
    void *base=IOSurfaceGetBaseAddress(surface);
    bool copied=cpu.address?copyCpuPixels(cpu,(const void *)(uintptr_t)cpu.address,cpu.bytes,base,g.bytes,g.row):base!=0;
    if(copied && !cpu.address) {
        // Choose zero source pixels for undefined NULL TexImage storage.
        // Canonical sampling still needs RGB/L (including RGB565) alpha1;
        // ALPHA/LA/RGBA/BGRA and packed RGBA zero pixels have alpha0.
        memset(base,0,g.bytes);
        if(!packedTarget && (cpu.format==0x1907 || cpu.format==0x1909))
            for(unsigned y=0;y<cpu.height;++y)for(unsigned x=0;x<cpu.width;++x)
                ((uint8_t *)base)[y*g.row+x*4+3]=255;
    }
    int unlocked=IOSurfaceUnlock(surface,0,&seed);
    if(!copied || unlocked) {release(pending);return false;}
    release(binding);binding=pending;output=pending.image;return true;
}
bool prepareMipChain(const CpuMipChain &chain,Binding &binding,Image &output) {
    const CpuImage &first=chain.levels[0];
    TegraTexture::MipLayout layout;
    if(!TegraTexture::mipLayout(first.width,first.height,layout) || chain.count!=layout.maxLevel+1)return false;
    Binding pending={};
    if(!allocatePixels(first.width,TegraTexture::mipSurfaceHeight(first.height),4,first.outputFormat,pending))return false;
    void *surface=(void *)pending.surface;
    const size_t bytes=pending.image.geometry.bytes;
    uint32_t seed=0;
    if(layout.bytes>bytes || IOSurfaceLock(surface,0,&seed)) {release(pending);return false;}
    uint8_t *base=(uint8_t *)IOSurfaceGetBaseAddress(surface);
    bool copied=base!=0;
    if(copied)memset(base,0,bytes);
    size_t offset=0;
    uint32_t width=first.width,height=first.height;
    for(unsigned i=0;copied && i<chain.count;++i) {
        const CpuImage &level=chain.levels[i];
        const uint32_t row=TegraTexture::mipRow(width);
        copied=level.width==width && level.height==height && level.outputFormat==first.outputFormat &&
            level.address && level.address<=0xffffffffU-level.bytes &&
            copyPixels(level,(const void *)(uintptr_t)level.address,level.bytes,base+offset,bytes-offset,row);
        offset+=row*height;
        if(width>1)width>>=1;
        if(height>1)height>>=1;
    }
    const int unlocked=IOSurfaceUnlock(surface,0,&seed);
    if(!copied || unlocked) {release(pending);return false;}
    release(binding);binding=pending;output=pending.image;return true;
}
bool prepareCpu(const void *descriptor,size_t bytes,Binding &binding,Image &output) {
    return prepareCpuImage(descriptor,bytes,binding,output,false);
}
bool prepareCpuTarget(const void *descriptor,size_t bytes,Binding &binding,Image &output) {
    return prepareCpuImage(descriptor,bytes,binding,output,true);
}
bool prepareColorRenderbuffer(const void *descriptor,size_t bytes,Binding &binding,Image &output) {
    CpuImage image;
    if(!decodeColorRenderbuffer(descriptor,bytes,image) ||
       half((const uint8_t *)descriptor+DescriptorBytes,10)!=0x2000)return false;
    Binding pending={};Image result;
    if(!preparePixels(image,pending,result))return false;
    pending.image.kind=result.kind=2;
    release(binding);binding=pending;output=result;return true;
}
bool retain(const Binding &source,Binding &destination) {
    if(&source==&destination || !source.surface || !source.runtime.lookup ||
       !source.runtime.describe || !source.runtime.release)return false;
    Binding pending={};pending.runtime=source.runtime;pending.surface=pending.runtime.lookup(source.image.id);
    pending.image=source.image;
    if(!pending.surface || !pending.runtime.describe(pending.surface,pending.image.id,pending.image.geometry) ||
       memcmp(&pending.image.geometry,&source.image.geometry,sizeof(source.image.geometry))) {
        release(pending);return false;
    }
    release(destination);destination=pending;return true;
}
bool prepare(const void *descriptor,size_t bytes,Binding &binding,Image &output,const Runtime *runtime) {
    Candidate candidate;
    if(!decodeSurface(descriptor,bytes,candidate))return false;
    const Runtime &r=runtime?*runtime:nativeRuntime;
    if(!r.lookup || !r.describe || !r.release)return false;
    Binding pending={};pending.runtime=r;pending.surface=r.lookup(candidate.id);
    if(!pending.surface)return false;
    pending.image.id=candidate.id;pending.image.kind=candidate.kind;
    if(!r.describe(pending.surface,candidate.id,pending.image.geometry) ||
       !matchesSurface(descriptor,bytes,pending.image.geometry)) {
        release(pending);return false;
    }
    // Acquire before releasing: even refreshing the same ID must never drop
    // the last reference between validation and publication. Failure preserves
    // both the previous owned binding and the caller's output.
    release(binding);binding=pending;output=pending.image;return true;
}
}
