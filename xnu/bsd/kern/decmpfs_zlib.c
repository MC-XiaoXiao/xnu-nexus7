/* Built-in AppleFSCompression Type 3/4 reader for the Nexus7 rootfs.
 * Callback behavior checked against the symbol-bearing iOS 6.0 10A316
 * NonUI AppleFSCompressionTypeZlib; disk layout also checked against the
 * iOS 7.1.2 prelinked kext and xpwn. No proprietary code is linked.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/vnode_internal.h>
#include <sys/xattr.h>
#include <sys/uio_internal.h>
#include <sys/decmpfs.h>
#include <libkern/OSByteOrder.h>
#include <libkern/zlib.h>

#if HFS_COMPRESSION && defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#define ZBLOCK 65536U
#define ZPACKED (ZBLOCK * 2U)
static voidpf zalloc(__unused voidpf opaque,unsigned items,unsigned size)
{
    void *p=NULL;
    if (size && items>~0U/size) return NULL;
    MALLOC(p,void *,items*size,M_TEMP,M_WAITOK|M_ZERO);
    return p;
}
static void zrelease(__unused voidpf opaque,voidpf p) {if(p) FREE(p,M_TEMP);}
static int zdecode(const unsigned char *src, size_t n, unsigned char *dst, size_t expected)
{
    if (!n || expected>ZBLOCK) return EINVAL;
    if (src[0]==0xff) {
        if (n-1!=expected) return EINVAL;
        memcpy(dst,src+1,expected);return 0;
    }
    /* Kernel zlib is built with NO_ZCFUNCS; callers must supply allocators. */
    z_stream stream;memset(&stream,0,sizeof(stream));
    stream.zalloc=zalloc;stream.zfree=zrelease;
    stream.next_in=(Bytef *)src;stream.avail_in=n;
    stream.next_out=dst;stream.avail_out=expected?expected:1;
    int err=inflateInit(&stream);
    if(err!=Z_OK) return err==Z_MEM_ERROR?ENOMEM:EINVAL;
    err=inflate(&stream,Z_FINISH);
    int okay=err==Z_STREAM_END && stream.total_out==expected;
    inflateEnd(&stream);return okay?0:EINVAL;
}

static int zread(vnode_t vp,vfs_context_t ctx,uint64_t offset,void *dst,size_t n)
{
    char storage[UIO_SIZEOF(1)];size_t attrsize=0;
    uio_t uio=uio_createwithbuffer(1,offset,UIO_SYSSPACE,UIO_READ,storage,sizeof(storage));
    int err=uio_addiov(uio,CAST_USER_ADDR_T(dst),n);
    if (!err) err=vn_getxattr(vp,XATTR_RESOURCEFORK_NAME,uio,&attrsize,
                             XATTR_NOSECURITY|XATTR_SHOWCOMPRESSION,ctx);
    if (!err && uio_resid(uio)) err=EIO;
    return err;
}

static int zvalidate(vnode_t vp,vfs_context_t ctx,decmpfs_header *hdr)
{
    if (hdr->compression_magic!=DECMPFS_MAGIC || hdr->attr_size<sizeof(decmpfs_disk_header)) return EINVAL;
    if (hdr->uncompressed_size>0x7fffffffffffffffULL) return EINVAL;
    if (hdr->compression_type==3 &&
        (hdr->uncompressed_size>ZBLOCK || hdr->attr_size==sizeof(decmpfs_disk_header))) return EINVAL;
    if (hdr->compression_type==4 && hdr->attr_size!=sizeof(decmpfs_disk_header) &&
        hdr->attr_size<sizeof(decmpfs_disk_header)+8) return EINVAL;
    if (hdr->compression_type==4) {
        unsigned char head[16],tail[50],blocks[8];size_t length=0;
        int err=vn_getxattr(vp,XATTR_RESOURCEFORK_NAME,NULL,&length,
                           XATTR_NOSECURITY|XATTR_SHOWCOMPRESSION,ctx);
        if (err) return err;
        if (length<sizeof(head)+sizeof(tail)) return EINVAL;
        if ((err=zread(vp,ctx,0,head,sizeof(head)))) return err;
        uint64_t base=OSReadBigInt32(head,0),end=OSReadBigInt32(head,4);
        if (base>length || length-base<sizeof(blocks) || end>length-sizeof(tail)) return EINVAL;
        if ((err=zread(vp,ctx,base,blocks,sizeof(blocks)))) return err;
        uint64_t count=(hdr->uncompressed_size+ZBLOCK-1)/ZBLOCK;
        if (count!=OSReadLittleInt32(blocks,4) || count>(length-base-8)/8) return EINVAL;
        if ((err=zread(vp,ctx,end,tail,sizeof(tail)))) return err;
        if (OSReadBigInt32(tail,30)!=DECMPFS_MAGIC) return EINVAL;
    } else if (hdr->compression_type!=3) return ENOTSUP;
    return 0;
}

static int zfetch(vnode_t vp,vfs_context_t ctx,decmpfs_header *hdr,off_t offset,
                  user_ssize_t size,int nvec,decmpfs_vector *vec,uint64_t *bytes_read)
{
    unsigned char *plain=NULL,*packed=NULL;uint64_t done=0,rsrcsize=0,base=0;
    unsigned vi=0;size_t vo=0;int err=zvalidate(vp,ctx,hdr);
    if (bytes_read) *bytes_read=0;
    if (err) return err;
    if (offset<0 || size<0 || (uint64_t)offset>hdr->uncompressed_size || nvec<0) return EINVAL;
    if ((uint64_t)size>hdr->uncompressed_size-offset) size=hdr->uncompressed_size-offset;
    if (!size) return 0;
    if (!vec || !nvec) return EINVAL;
    static unsigned seen_types;
    if ((hdr->compression_type==3 || hdr->compression_type==4) &&
        !(seen_types&(1U<<hdr->compression_type))) {
        seen_types|=1U<<hdr->compression_type;
        printf("[decmpfs-zlib] fetch type=%u\n",hdr->compression_type);
    }
    MALLOC(plain,unsigned char *,ZBLOCK,M_TEMP,M_WAITOK);
    if (!plain) return ENOMEM;
    if (hdr->compression_type==3) {
        err=zdecode(hdr->attr_bytes,hdr->attr_size-sizeof(decmpfs_disk_header),plain,hdr->uncompressed_size);
        if (err) goto out;
    } else if (hdr->compression_type==4) {
        unsigned char head[16],bh[8];size_t length=0;
        err=vn_getxattr(vp,XATTR_RESOURCEFORK_NAME,NULL,&length,XATTR_NOSECURITY|XATTR_SHOWCOMPRESSION,ctx);
        rsrcsize=length;if (err) goto out;
        if (rsrcsize<sizeof(head)) {err=EINVAL;goto out;}
        if ((err=zread(vp,ctx,0,head,sizeof(head)))) goto out;
        base=OSReadBigInt32(head,0);
        if (base>rsrcsize || rsrcsize-base<8) {err=EINVAL;goto out;}
        if ((err=zread(vp,ctx,base,bh,sizeof(bh)))) goto out;
        uint64_t count=(hdr->uncompressed_size+ZBLOCK-1)/ZBLOCK;
        if (count!=OSReadLittleInt32(bh,4) || count>(rsrcsize-base-8)/8) {err=EINVAL;goto out;}
        unsigned char tail[50];
        if (rsrcsize<sizeof(tail) || OSReadBigInt32(head,4)>rsrcsize-sizeof(tail)) {err=EINVAL;goto out;}
        if ((err=zread(vp,ctx,OSReadBigInt32(head,4),tail,sizeof(tail)))) goto out;
        if (OSReadBigInt32(tail,30)!=DECMPFS_MAGIC) {err=EINVAL;goto out;}
        MALLOC(packed,unsigned char *,ZPACKED,M_TEMP,M_WAITOK);
        if (!packed) {err=ENOMEM;goto out;}
    } else {err=ENOTSUP;goto out;}
    while (done<(uint64_t)size) {
        uint64_t at=offset+done,block=at/ZBLOCK;
        size_t within=at%ZBLOCK,decoded=MIN((uint64_t)ZBLOCK,hdr->uncompressed_size-block*ZBLOCK);
        if (hdr->compression_type==4) {
            unsigned char entry[8];
            if ((err=zread(vp,ctx,base+8+block*8,entry,sizeof(entry)))) goto out;
            uint64_t pos=base+4+OSReadLittleInt32(entry,0);
            size_t n=OSReadLittleInt32(entry,4);
            uint64_t table_end=base+8+8*((hdr->uncompressed_size+ZBLOCK-1)/ZBLOCK);
            if (!n || n>ZPACKED || pos<table_end || pos>rsrcsize || n>rsrcsize-pos) {err=EINVAL;goto out;}
            if ((err=zread(vp,ctx,pos,packed,n)) || (err=zdecode(packed,n,plain,decoded))) goto out;
        }
        size_t available=MIN((uint64_t)(decoded-within),(uint64_t)size-done);
        while (available) {
            while (vi<(unsigned)nvec && vo==(size_t)vec[vi].size) {vi++;vo=0;}
            if (vi>=(unsigned)nvec || vec[vi].size<0 || vo>(size_t)vec[vi].size) {err=EINVAL;goto out;}
            size_t n=MIN(available,(size_t)vec[vi].size-vo);
            if (!vec[vi].buf) {err=EINVAL;goto out;}
            memcpy((char *)vec[vi].buf+vo,plain+within,n);
            vo+=n;within+=n;done+=n;available-=n;
        }
    }
out:
    if (packed) FREE(packed,M_TEMP);
    FREE(plain,M_TEMP);
    if (!err && bytes_read) *bytes_read=done;
    return err;
}

static int zfree(vnode_t vp,vfs_context_t ctx,decmpfs_header *hdr)
{
    int err=0;
    if (hdr->compression_type==4)
        err=vn_removexattr(vp,XATTR_RESOURCEFORK_NAME,XATTR_NOSECURITY|XATTR_SHOWCOMPRESSION,ctx);
    printf("[decmpfs-zlib] release type=%u result=%d\n",hdr->compression_type,err);
    return err;
}
static void zadjust(__unused vnode_t vp,__unused vfs_context_t ctx,decmpfs_header *hdr,
                    off_t *offset,user_ssize_t *size)
{
    if (hdr->compression_type==3) {*offset=0;*size=hdr->uncompressed_size;}
    else {
        uint64_t end=(uint64_t)*offset+*size;
        *offset&=~(off_t)(ZBLOCK-1);
        *size=((end+ZBLOCK-1)&~(uint64_t)(ZBLOCK-1))-*offset;
    }
}
static uint64_t zflags(__unused vnode_t vp,__unused vfs_context_t ctx,decmpfs_header *hdr)
{
    if (hdr->compression_type==4 && hdr->attr_size>=sizeof(decmpfs_disk_header)+8)
        return OSReadLittleInt64(hdr->attr_bytes,0)&DECMPFS_FLAGS_FORCE_FLUSH_ON_DECOMPRESS;
    return 0;
}
static decmpfs_registration zreg={DECMPFS_REGISTRATION_VERSION,zvalidate,zadjust,zfetch,zfree,zflags};
void decmpfs_zlib_init(void)
{
    if (register_decmpfs_decompressor(3,&zreg) || register_decmpfs_decompressor(4,&zreg))
        panic("decmpfs: cannot register built-in zlib handlers");
    printf("[decmpfs-zlib] registered types 3 and 4\n");
}
#endif
