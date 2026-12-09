/* SPDX-License-Identifier: BSD-2-Clause
 * Attribute meanings and record stores recovered from 10B329 GPUSupport.
 * This is a fixed RGBA8-class target, not SGX's advertised format set.
 */
#include "Tegra30GLDPixelFormat.h"
namespace TegraGLDPixelFormat {
int select(uint32_t mask,uint32_t renderer,const int32_t *attributes,
           Format &output,bool &matched) {
    if(!attributes || !mask)return BadValue;
    uint32_t flags=0x500,selected=mask;
    bool available=true,terminated=false;
    for(unsigned i=0;i<MaxAttributeWords;) {
        int32_t attribute=attributes[i++];
        if(!attribute){terminated=true;break;}
        bool value=false;
        switch(attribute) {
        case 7:case 8:case 11:case 12:case 13:case 14:
        case 55:case 56:case 84:value=true;break;
        // These are the boolean attributes in the original iOS parser, not
        // the desktop CGL attribute set (e.g. desktop attribute70 is absent).
        case 3:case 4:case 5:case 6:case 51:case 52:case 53:case 54:
        case 57:case 58:case 59:case 60:case 61:case 76:case 77:case 80:case 90:break;
        default:return BadAttribute;
        }
        int32_t argument=0;
        if(value) {
            if(i>=MaxAttributeWords)return BadAttribute;
            argument=attributes[i++];
            if(attribute!=84 && argument<0)return BadValue;
        }
        switch(attribute) {
        case 8:if(argument>32)available=false;break;
        case 11:if(argument>8)available=false;break;
        case 7:case 12:case 13:case 14:case 55:case 56:
            if(argument)available=false;break;
        case 84:selected&=(uint32_t)argument;break;
        case 54:flags|=2;break;
        case 80:flags|=1;break;
        case 3:case 5:case 6:case 53:case 57:case 58:case 76:case 77:case 90:
            available=false;break;
        default:break; // policy hints have no effect on this single format
        }
    }
    if(!terminated)return BadAttribute;
    if(!(flags&7))flags|=1;
    matched=available && selected;
    if(matched) {
        // colorModes8000: native 32-bit/8-bit-alpha mode. Bit31 in accumModes
        // and bit0 in depth/stencilModes mean absent buffers, not large ones.
        Format result={0,renderer,flags,0,0x8000,0x80000000U,1,1,0,0,0,0,selected};
        output=result;
    }
    return 0;
}
}
