/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef IOKIT_LCD_MODE_H
#define IOKIT_LCD_MODE_H
#include <stdint.h>
namespace LCD {
/* Native scanout, not a GPU surface. A zero pixel clock means unmeasured. */
struct Mode {
    uint32_t width,height,rowBytes,depth;
    uint32_t hSync,vSync,hBackPorch,vBackPorch,hFrontPorch,vFrontPorch;
    uint32_t pixelClockHz;
};
// Private read-only diagnostic snapshot of the controller's active scanout.
// The client receives owned pixel bytes, never a physical-memory mapping.
enum { CaptureSelector=0x100, CaptureReadSelector=0x101, CaptureMemoryType=0x100, CaptureChunk=4096 };
struct CaptureInfo {
    uint32_t version,width,height,rowBytes,bytes,depth,options,scanout;
    uint32_t command,pwm,panelSignals,powerState,vblankLow,vblankHigh;
};
inline bool validMode(const Mode &m) {
    return m.width && m.height && m.width<=4096 && m.height<=4096 &&
        (m.depth==16 || m.depth==32) && m.rowBytes>=m.width*(m.depth/8) &&
        !(m.rowBytes&3) && m.rowBytes<=65532 && m.hSync && m.vSync &&
        (uint64_t)m.width+m.hSync+m.hBackPorch+m.hFrontPorch<=65535 &&
        (uint64_t)m.height+m.vSync+m.vBackPorch+m.vFrontPorch<=65535;
}
struct VBlank {
    uint64_t sequence,observedTime,interval;
    void reset() { sequence=observedTime=interval=0; }
    /* Coalesced IRQs increase the sequence, but cannot provide individual
     * timestamps. Never synthesize a refresh period from a nominal 60 Hz. */
    bool record(int count,uint64_t now,bool continuous=true) {
        if(count<=0 || (sequence && now<observedTime))return false;
        interval=continuous && sequence && count==1?now-observedTime:0;
        sequence+=(unsigned)count;observedTime=now;return true;
    }
};
}
#endif
