/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal boundary for the unmodified BearSSL AES-ct source files.
 */
#ifndef NEXUS7_AES_CT_INNER_H
#define NEXUS7_AES_CT_INNER_H
#ifdef KERNEL
#include <sys/types.h>
#else
#include <stdint.h>
#include <stddef.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif
static inline uint32_t br_dec32le(const void *source) {
    const unsigned char *p=(const unsigned char *)source;
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static inline void br_enc32le(void *destination,uint32_t value) {
    unsigned char *p=(unsigned char *)destination;
    p[0]=(unsigned char)value;p[1]=(unsigned char)(value>>8);
    p[2]=(unsigned char)(value>>16);p[3]=(unsigned char)(value>>24);
}
void br_aes_ct_bitslice_Sbox(uint32_t *);
void br_aes_ct_bitslice_invSbox(uint32_t *);
void br_aes_ct_ortho(uint32_t *);
unsigned br_aes_ct_keysched(uint32_t *,const void *,size_t);
void br_aes_ct_skey_expand(uint32_t *,unsigned,const uint32_t *);
void br_aes_ct_bitslice_encrypt(unsigned,const uint32_t *,uint32_t *);
void br_aes_ct_bitslice_decrypt(unsigned,const uint32_t *,uint32_t *);
#ifdef __cplusplus
}
#endif
#endif
