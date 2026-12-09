/* SPDX-License-Identifier: BSD-2-Clause
 * RFC 3394 AES key wrap. Keys and payloads are never diagnostic output.
 */
#ifndef NEXUS7_KEY_WRAP_H
#define NEXUS7_KEY_WRAP_H
#include "KeyStoreCrypto/inner.h"
namespace NexusKeyWrap {
inline void clear(void *data,size_t size) {
    volatile unsigned char *p=(volatile unsigned char *)data;
    while(size--)*p++=0;
}
struct AES {
    uint32_t expanded[120];unsigned rounds;
    AES(const unsigned char *key,unsigned bytes) {
        uint32_t compact[60];rounds=br_aes_ct_keysched(compact,key,bytes);
        if(rounds)br_aes_ct_skey_expand(expanded,rounds,compact);
        clear(compact,sizeof(compact));
    }
    ~AES(){clear(expanded,sizeof(expanded));rounds=0;}
    void block(bool encrypt,const unsigned char *input,unsigned char *output) const {
        uint32_t q[8];
        for(unsigned i=0;i<4;++i){q[2*i]=br_dec32le(input+4*i);q[2*i+1]=0;}
        br_aes_ct_ortho(q);
        if(encrypt)br_aes_ct_bitslice_encrypt(rounds,expanded,q);
        else br_aes_ct_bitslice_decrypt(rounds,expanded,q);
        br_aes_ct_ortho(q);
        for(unsigned i=0;i<4;++i)br_enc32le(output+4*i,q[2*i]);
        clear(q,sizeof(q));
    }
private:
    AES(const AES &);AES &operator=(const AES &);
};
inline bool sizeValid(unsigned bytes){return bytes>=16 && bytes<=32 && !(bytes&7);}
// Failure never exposes partially unwrapped data to the caller.
inline bool wrap(const unsigned char *key,unsigned keyBytes,const unsigned char *input,unsigned bytes,
                 unsigned char *output,unsigned capacity) {
    if(!key || !input || !output || !sizeValid(bytes) || capacity<bytes+8 ||
       (keyBytes!=16 && keyBytes!=24 && keyBytes!=32))return false;
    unsigned char buffer[40],block[16];unsigned n=bytes/8;
    for(unsigned i=0;i<8;++i)buffer[i]=0xa6;
    for(unsigned i=0;i<bytes;++i)buffer[i+8]=input[i];
    AES aes(key,keyBytes);
    for(unsigned j=0;j<6;++j)for(unsigned i=1;i<=n;++i) {
        for(unsigned k=0;k<8;++k){block[k]=buffer[k];block[k+8]=buffer[i*8+k];}
        aes.block(true,block,block);unsigned t=n*j+i;
        for(unsigned k=0;k<8;++k){buffer[k]=block[k];buffer[i*8+k]=block[k+8];}
        // The big-endian 64-bit RFC counter is at most 24 for these key sizes.
        buffer[7]^=(unsigned char)t;
    }
    for(unsigned i=0;i<bytes+8;++i)output[i]=buffer[i];
    clear(buffer,sizeof(buffer));clear(block,sizeof(block));return true;
}
inline bool unwrap(const unsigned char *key,unsigned keyBytes,const unsigned char *input,unsigned bytes,
                   unsigned char *output,unsigned capacity) {
    if(!key || !input || !output || bytes<8 || !sizeValid(bytes-8) || capacity<bytes-8 ||
       (keyBytes!=16 && keyBytes!=24 && keyBytes!=32))return false;
    unsigned char buffer[40],block[16];unsigned n=bytes/8-1;
    for(unsigned i=0;i<bytes;++i)buffer[i]=input[i];
    AES aes(key,keyBytes);
    for(unsigned j=6;j--;)for(unsigned i=n;i>0;--i) {
        for(unsigned k=0;k<8;++k){block[k]=buffer[k];block[k+8]=buffer[i*8+k];}
        block[7]^=(unsigned char)(n*j+i);aes.block(false,block,block);
        for(unsigned k=0;k<8;++k){buffer[k]=block[k];buffer[i*8+k]=block[k+8];}
    }
    unsigned error=0;for(unsigned i=0;i<8;++i)error|=buffer[i]^0xa6;
    if(!error)for(unsigned i=0;i<bytes-8;++i)output[i]=buffer[i+8];
    clear(buffer,sizeof(buffer));clear(block,sizeof(block));return error==0;
}
}
#endif
