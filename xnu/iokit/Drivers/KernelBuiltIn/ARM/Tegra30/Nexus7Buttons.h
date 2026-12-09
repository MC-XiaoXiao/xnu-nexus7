/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_BUTTONS_H
#define NEXUS7_BUTTONS_H
#include <stdint.h>
#include "Tegra30GPIOHardware.h"
namespace NexusButtons {
enum { Count=3, PollMS=5, DebounceNS=10000000, ConsumerPage=12 };
// Grouper: PV0, PQ2, PQ3. AppleM68Buttons iOS6 consumer usages.
static const unsigned Pins[Count]={168,130,131};
static const unsigned Pads[Count]={0x40,0x304,0x308};
static const unsigned Usages[Count]={0x30,0xe9,0xea};
// Preserve pad lock and unrelated fields. GPIO overrides the mux function.
inline uint32_t inputPad(uint32_t value) {return (value&~0x3cU)|0x38U;}
template<class GPIO> bool prepare(GPIO &gpio,const void *owner) {
    for (unsigned i=0;i<Count;++i) {
        unsigned p=NexusGPIO::port(Pins[i]),b=NexusGPIO::bit(Pins[i]);
        // Never drive a key: disable output before enabling GPIO function.
        if (!gpio.writeMasked(owner,p+0x90,b<<8) ||
            !gpio.writeMasked(owner,p+0x80,(b<<8)|b)) return false;
    }
    return true;
}
class State {
    bool candidate[Count],reported[Count],valid[Count];
    uint64_t since[Count];
public:
    State() {for(unsigned i=0;i<Count;++i) {candidate[i]=reported[i]=valid[i]=false;since[i]=0;}}
    bool down(unsigned i) const {return i<Count && reported[i];}
    template<class Sink> void sample(Sink &sink,unsigned pressed,uint64_t now) {
        for (unsigned i=0;i<Count;++i) {
            bool level=(pressed&(1U<<i))!=0;
            if (!valid[i] || candidate[i]!=level) {candidate[i]=level;since[i]=now;valid[i]=true;}
            if (level!=reported[i] && now-since[i]>=DebounceNS) {
                bool old=reported[i];reported[i]=level;
                if (!sink.report(i,level)) reported[i]=old;
            }
        }
    }
    template<class Sink> void release(Sink &sink) {
        for(unsigned i=0;i<Count;++i) {
            valid[i]=false;
            if (reported[i]) {reported[i]=false;if (!sink.report(i,false)) reported[i]=true;}
        }
    }
};
}
#endif
