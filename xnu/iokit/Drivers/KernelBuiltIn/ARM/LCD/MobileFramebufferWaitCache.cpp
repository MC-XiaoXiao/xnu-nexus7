/* SPDX-License-Identifier: BSD-2-Clause */
#include "MobileFramebufferWaitCache.h"
namespace MobileFB {
ReleasedWaitCache::ReleasedWaitCache():online(false) {
    for(unsigned i=0;i<32;++i){transactions[i]=0;held[i]=false;}
}
void ReleasedWaitCache::open() {
    for(unsigned i=0;i<32;++i){transactions[i]=0;held[i]=false;}
    online=true;
}
void ReleasedWaitCache::close() {online=false;}
void ReleasedWaitCache::remember(uint32_t transaction) {
    if(online && transaction){transactions[transaction&31U]=transaction;held[transaction&31U]=false;}
}
void ReleasedWaitCache::rememberHeld(uint32_t transaction) {
    if(online && transaction){transactions[transaction&31U]=transaction;held[transaction&31U]=true;}
}
void ReleasedWaitCache::forget(uint32_t transaction) {
    if(transaction && transactions[transaction&31U]==transaction)transactions[transaction&31U]=0;
}
bool ReleasedWaitCache::contains(uint32_t transaction) const {
    return state(transaction)==Released;
}
ReleasedWaitCache::State ReleasedWaitCache::state(uint32_t transaction) const {
    if(!online || !transaction || transactions[transaction&31U]!=transaction)return Unknown;
    return held[transaction&31U]?Held:Released;
}
}
