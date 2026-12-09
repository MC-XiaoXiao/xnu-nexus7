/* SPDX-License-Identifier: BSD-2-Clause
 * Software key-store boundary for the unprotected Nexus 7 development volume.
 * Class keys are provisioned from the host OS RNG and never derived from IDs.
 */
#ifndef NEXUS7_KEY_STORE_PROTOCOL_H
#define NEXUS7_KEY_STORE_PROTOCOL_H
#include "Nexus7KeyWrap.h"
namespace NexusKeyStore {
enum {HeaderBytes=8,UUIDBytes=16,ClassCount=6,ClassKeyBytes=32,
      KeysOffset=HeaderBytes+UUIDBytes,FileBytes=KeysOffset+ClassCount*ClassKeyBytes};
enum Result {Success,NotPrivileged,BadArgument,NotReady,IntegrityFailure};
inline bool validClass(uint64_t keyClass){return keyClass>=6 && keyClass<=11;}
inline bool validBag(uint64_t bag){return bag<=1;}
inline bool validFile(const unsigned char *file,size_t bytes) {
    static const unsigned char header[HeaderBytes]={'N','7','K','S',1,0,0,0};
    if(!file || bytes!=FileBytes)return false;
    unsigned bad=0,uuid=0;
    for(unsigned i=0;i<HeaderBytes;++i)bad|=file[i]^header[i];
    for(unsigned i=HeaderBytes;i<KeysOffset;++i)uuid|=file[i];
    if(bad || !uuid)return false;
    for(unsigned i=0;i<ClassCount;++i) {
        unsigned nonzero=0;
        for(unsigned k=0;k<ClassKeyBytes;++k)nonzero|=file[KeysOffset+i*ClassKeyBytes+k];
        if(!nonzero)return false;
        for(unsigned j=0;j<i;++j) {
            unsigned diff=0;
            for(unsigned k=0;k<ClassKeyBytes;++k)
                diff|=file[KeysOffset+i*ClassKeyBytes+k]^file[KeysOffset+j*ClassKeyBytes+k];
            if(!diff)return false;
        }
    }
    return true;
}
inline bool validSize(bool wrapping,size_t inputBytes,size_t outputBytes) {
    if(wrapping)return inputBytes<=32 && NexusKeyWrap::sizeValid((unsigned)inputBytes) && outputBytes>=inputBytes+8;
    return inputBytes>=24 && inputBytes<=40 && NexusKeyWrap::sizeValid((unsigned)inputBytes-8) && outputBytes>=inputBytes-8;
}
inline Result operation(bool permitted,bool wrapping,uint64_t bag,uint64_t keyClass,
                        const unsigned char *file,const void *input,size_t inputBytes,
                        void *output,size_t capacity,size_t &written) {
    written=0;
    if(!permitted)return NotPrivileged;
    if(!validBag(bag) || !validClass(keyClass) || !input || !output || !validSize(wrapping,inputBytes,capacity))return BadArgument;
    if(!validFile(file,FileBytes))return NotReady;
    const unsigned char *key=file+KeysOffset+((unsigned)keyClass-6)*ClassKeyBytes;
    bool ok=wrapping?NexusKeyWrap::wrap(key,ClassKeyBytes,(const unsigned char *)input,(unsigned)inputBytes,
                                     (unsigned char *)output,(unsigned)(inputBytes+8)):
                     NexusKeyWrap::unwrap(key,ClassKeyBytes,(const unsigned char *)input,(unsigned)inputBytes,
                                         (unsigned char *)output,(unsigned)(inputBytes-8));
    if(!ok)return IntegrityFailure;
    written=wrapping?inputBytes+8:inputBytes-8;return Success;
}
}
#endif
