/* SPDX-License-Identifier: BSD-2-Clause
 * Software wrapping for an unprotected development volume. The file contains
 * independently generated class keys, not hardware UID or passcode material.
 */
#include "Nexus7KeyStore.h"
#include "Nexus7KeyStoreProtocol.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSUnserialize.h>
extern "C" {
#include <kern/task.h>
#include <sys/proc.h>
#include <sys/ubc.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/vnode_if.h>
#include <sys/errno.h>
// Built into XNU; this private declaration is stripped from IOKit exports.
vfs_context_t vfs_context_kernel(void);
}
namespace NexusSoftwareKeyStore {
namespace {
IOLock *keyLock;
unsigned char material[NexusKeyStore::FileBytes];
bool loaded;
bool entropyReady;
const unsigned SeedBytes=64;
// Both files are provisioned once by the host OS RNG. Never follow links or
// accept material readable by another user.
bool privateFile(vnode_t file,vfs_context_t context,size_t size) {
    struct vnode_attr attributes;VATTR_INIT(&attributes);
    VATTR_WANTED(&attributes,va_uid);VATTR_WANTED(&attributes,va_mode);
    VATTR_WANTED(&attributes,va_nlink);VATTR_WANTED(&attributes,va_data_size);
    return !vnode_getattr(file,&attributes,context) && vnode_vtype(file)==VREG &&
        VATTR_IS_SUPPORTED(&attributes,va_uid) && VATTR_IS_SUPPORTED(&attributes,va_mode) &&
        VATTR_IS_SUPPORTED(&attributes,va_nlink) && VATTR_IS_SUPPORTED(&attributes,va_data_size) &&
        attributes.va_uid==0 && (attributes.va_mode&07777)==0600 && attributes.va_nlink==1 &&
        attributes.va_data_size==size;
}
int transfer(enum uio_rw direction,vnode_t file,void *bytes,unsigned count,int flags,vfs_context_t context) {
    int residual=count;
    int error=vn_rdwr(direction,file,(caddr_t)bytes,count,0,UIO_SYSSPACE,flags,
                      vfs_context_ucred(context),&residual,vfs_context_proc(context));
    return error?error:(residual?EIO:0);
}
// Called under keyLock. Never creates, repairs or replaces key material.
IOReturn load() {
    if(loaded)return kIOReturnSuccess;
    vnode_t file=0;vfs_context_t context=vfs_context_kernel();
    int error=vnode_open("/private/var/db/nexus7-keystore-v1",FREAD|O_NOFOLLOW,0,
                         VNODE_LOOKUP_NOFOLLOW,&file,context);
    if(error)return kIOReturnNotReady;
    bool valid=privateFile(file,context,sizeof(material));
    unsigned char candidate[NexusKeyStore::FileBytes];bzero(candidate,sizeof(candidate));
    int residual=sizeof(candidate);
    if(valid)error=vn_rdwr(UIO_READ,file,(caddr_t)candidate,sizeof(candidate),0,UIO_SYSSPACE,0,
                          vfs_context_ucred(context),&residual,vfs_context_proc(context));
    int closeError=vnode_close(file,FREAD,context);
    IOReturn result=kIOReturnNotPermitted;
    if(valid) {
        if(error || closeError || residual)result=kIOReturnIOError;
        else if(!NexusKeyStore::validFile(candidate,sizeof(candidate)))result=kIOReturnBadMedia;
        else {memcpy(material,candidate,sizeof(material));loaded=true;result=kIOReturnSuccess;}
    }
    NexusKeyWrap::clear(candidate,sizeof(candidate));return result;
}
// Called under keyLock before the entitled securityd open can return. Firmware
// SecItemAdd initializes its AppleKeyStore connection before generating a DEK;
// SecRandomCopyBytes reads /dev/random directly (no userland random cache).
IOReturn seedRandom() {
    if(entropyReady)return kIOReturnSuccess;
    vfs_context_t context=vfs_context_kernel();vnode_t seed=0,random=0;
    int error=vnode_open("/private/var/db/nexus7-entropy-v1",FREAD|FWRITE|O_NOFOLLOW,0,
                         VNODE_LOOKUP_NOFOLLOW,&seed,context);
    if(error)return kIOReturnNotReady;
    if(!privateFile(seed,context,SeedBytes)) {
        vnode_close(seed,FREAD|FWRITE,context);return kIOReturnNotPermitted;
    }
    unsigned char next[SeedBytes],discard[20];bzero(next,sizeof(next));bzero(discard,sizeof(discard));
    error=transfer(UIO_READ,seed,next,sizeof(next),0,context);
    unsigned nonzero=0;for(unsigned i=0;i<sizeof(next);++i)nonzero|=next[i];
    if(!nonzero)error=EIO;
    if(!error)error=vnode_open("/dev/random",FREAD|FWRITE|O_NOFOLLOW,0,
                               VNODE_LOOKUP_NOFOLLOW,&random,context);
    if(!error && vnode_vtype(random)!=VCHR)error=EIO;
    // random_write credits these host-generated bits and forces a reseed.
    // Its FIPS layer can still contain at most one old 20-byte block. Drain
    // that block before generating the next seed or releasing securityd.
    if(!error)error=transfer(UIO_WRITE,random,next,sizeof(next),0,context);
    if(!error)error=transfer(UIO_READ,random,discard,sizeof(discard),0,context);
    if(!error)error=transfer(UIO_READ,random,next,sizeof(next),0,context);
    if(random) {int closeError=vnode_close(random,FREAD|FWRITE,context);if(!error)error=closeError;}
    // Persist the successor before permitting keychain writes. A failed write
    // leaves crypto unavailable; neither file is silently recreated.
    if(!error)error=transfer(UIO_WRITE,seed,next,sizeof(next),IO_SYNC,context);
    if(!error)error=VNOP_FSYNC(seed,MNT_WAIT,context);
    int closeError=vnode_close(seed,FREAD|FWRITE,context);if(!error)error=closeError;
    NexusKeyWrap::clear(next,sizeof(next));NexusKeyWrap::clear(discard,sizeof(discard));
    if(error)return kIOReturnIOError;
    entropyReady=true;IOLog("[nexus7-keybag] random seed loaded and rotated; class keys ready\n");
    return kIOReturnSuccess;
}
}
bool initialize() {
    if(!keyLock)keyLock=IOLockAlloc();
    return keyLock!=0;
}
IOReturn prepare() {
    if(!keyLock)return kIOReturnNotReady;
    IOLockLock(keyLock);IOReturn result=load();
    if(result==kIOReturnSuccess)result=seedRandom();
    IOLockUnlock(keyLock);return result;
}
bool taskAuthorized(task_t task) {
    if(!task)return false;
    // Use the validated executing image's entitlement, as with the AMFI client.
    // Original iOS6 securityd runs as _securityd (uid 64), not as root.
    proc_t owner=(proc_t)get_bsdtask_info(task);if(!owner)return false;
    proc_t process=proc_find(proc_pid(owner));if(!process)return false;
    void *blob=0;size_t length=0;bool allowed=false;
    if(proc_pidversion(process)==proc_pidversion(owner) && !cs_entitlements_blob_get(process,&blob,&length) &&
       blob && length>=8 && length<=65536 && OSReadBigInt32(blob,0)==0xfade7171 && OSReadBigInt32(blob,4)==length) {
        char *xml=(char *)IOMalloc(length-8+1);
        if(xml) {
            memcpy(xml,(char *)blob+8,length-8);xml[length-8]=0;
            OSObject *object=OSUnserializeXML(xml,0);
            OSDictionary *dictionary=OSDynamicCast(OSDictionary,object);
            OSString *identifier=dictionary?OSDynamicCast(OSString,dictionary->getObject("application-identifier")):0;
            allowed=dictionary && dictionary->getObject("com.apple.keystore.access-keychain-keys")==kOSBooleanTrue &&
                identifier && identifier->isEqualTo("com.apple.securityd");
            if(object)object->release();IOFree(xml,length-8+1);
        }
    }
    proc_rele(process);return allowed;
}
IOReturn crypt(bool permitted,bool wrapping,IOExternalMethodArguments *a) {
    size_t capacity=a?a->structureOutputSize:0;
    if(a)a->structureOutputSize=0;
    if(!permitted || !taskAuthorized(current_task()))
        return kIOReturnNotPermitted;
    if(!a || !keyLock || a->scalarInputCount!=2 || !a->scalarInput || a->scalarOutputCount ||
       a->structureInputDescriptor || a->structureOutputDescriptor || !a->structureInput || !a->structureOutput ||
       !NexusKeyStore::validBag(a->scalarInput[0]) || !NexusKeyStore::validClass(a->scalarInput[1]) ||
       !NexusKeyStore::validSize(wrapping,a->structureInputSize,capacity))return kIOReturnBadArgument;
    IOLockLock(keyLock);IOReturn result=entropyReady?load():kIOReturnNotReady;size_t written=0;
    if(result==kIOReturnSuccess) {
        NexusKeyStore::Result status=NexusKeyStore::operation(true,wrapping,a->scalarInput[0],a->scalarInput[1],
            material,a->structureInput,a->structureInputSize,a->structureOutput,capacity,written);
        result=status==NexusKeyStore::Success?kIOReturnSuccess:kIOReturnError;
    }
    a->structureOutputSize=written;IOLockUnlock(keyLock);return result;
}
IOReturn uuid(IOExternalMethodArguments *a) {
    size_t capacity=a?a->structureOutputSize:0;
    if(a)a->structureOutputSize=0;
    if(!a || !keyLock || a->scalarInputCount!=1 || !a->scalarInput || !NexusKeyStore::validBag(a->scalarInput[0]) ||
       a->scalarOutputCount || a->structureInputSize || a->structureInputDescriptor ||
       a->structureOutputDescriptor || !a->structureOutput || capacity<NexusKeyStore::UUIDBytes)return kIOReturnBadArgument;
    IOLockLock(keyLock);IOReturn result=load();
    if(result==kIOReturnSuccess){memcpy(a->structureOutput,material+NexusKeyStore::HeaderBytes,NexusKeyStore::UUIDBytes);a->structureOutputSize=NexusKeyStore::UUIDBytes;}
    else a->structureOutputSize=0;
    IOLockUnlock(keyLock);return result;
}
}
