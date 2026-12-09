/* SPDX-License-Identifier: BSD-2-Clause
 * Temporary startup diagnostics, selected only by kernel conf/files.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include "../LCD/LCDPixels.h"

void tegra30CaptureStartupFrame(IOService *service,const LCD::Pixels &pixels,
                               uint64_t frame,uint64_t ticks) {
    // The first 31 frames of the measured boot still show the logo. Keep the
    // following contiguous window so the first UI composition is observable.
    if(frame<32 || frame>=96 || !pixels.address || !pixels.width || !pixels.height)return;
    struct Capture {
        uint32_t version,width,height,frame;
        uint64_t ticks;
        uint8_t pixels[80*128*4];
    };
    Capture *capture=(Capture *)IOMalloc(sizeof(Capture));if(!capture)return;
    capture->version=1;capture->width=80;capture->height=128;
    capture->frame=(uint32_t)frame;capture->ticks=ticks;
    for(unsigned y=0;y<128;++y)for(unsigned x=0;x<80;++x) {
        const uint8_t *source=(const uint8_t *)pixels.address+(y*pixels.height/128)*pixels.rowBytes+
            (x*pixels.width/80)*LCD::colorElement(pixels.format);
        for(unsigned c=0;c<4;++c)capture->pixels[(y*80+x)*4+c]=LCD::colorLane(source,pixels.format,c);
    }
    char key[32];snprintf(key,sizeof(key),"IOMFBStartupImage%u",(unsigned)frame);
    service->setProperty(key,capture,sizeof(Capture));
    IOFree(capture,sizeof(Capture));
}
