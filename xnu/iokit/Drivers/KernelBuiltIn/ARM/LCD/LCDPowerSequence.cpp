/* SPDX-License-Identifier: BSD-2-Clause */
#include "LCDPowerSequence.h"
namespace LCD {
void PowerSequence::reset() {
    controller=panel=scanning=irq=fault=false;visible=true;brightness=0;
}
void PowerSequence::adopt(uint32_t level,bool panelPowered) {
    controller=scanning=true;panel=panelPowered;irq=fault=false;visible=true;brightness=level;
}
PowerState PowerSequence::state() const {
    return fault?PowerFault:panel?PanelOn:controller?ControllerOn:Off;
}
IOReturn PowerSequence::down(PowerHooks &h) {
    IOReturn error=kIOReturnSuccess,result;
    if(controller || panel) {
        result=h.backlight(0);if(result)error=result;
    }
    if(panel) {
        result=h.panelPower(false);
        if(result)error=result;else panel=false;
    }
    if(irq) {h.interrupts(false);irq=false;}
    if(scanning) {
        result=h.scanout(false);
        if(result)error=result;else scanning=false;
    }
    if(controller) {
        /* A failed graceful stop must still reset/quiesce the controller before
         * gating its clock. Backends report failure if that cannot be confirmed. */
        result=h.controllerPower(false);
        if(result)error=result;else controller=scanning=false;
    }
    fault=controller || panel;
    return error;
}
IOReturn PowerSequence::set(PowerHooks &h,PowerState requested) {
    if(requested>PanelOn)return kIOReturnBadArgument;
    if(requested==Off)return down(h);
    if(fault)return kIOReturnNotReady;
    IOReturn error;
    if(!controller) {
        controller=true; // include partial attempts in rollback
        if((error=h.controllerPower(true)))goto fail;
        if((error=h.backlight(0)))goto fail;
        if((error=h.initializeController()))goto fail;
        scanning=true;
        if((error=h.scanout(true)))goto fail;
        if((error=h.waitFrame()))goto fail;
    }
    if(!irq) {h.interrupts(true);irq=true;}
    if(requested==ControllerOn && panel) {
        if((error=h.backlight(0)))goto fail;
        if((error=h.panelPower(false)))goto fail;
        panel=false;
    } else if(requested==PanelOn && !panel) {
        panel=true;
        if((error=h.panelPower(true)))goto fail;
        /* Poll a new hardware frame with provider IRQs temporarily masked;
         * workloop execution cannot depend on its own queued callback. */
        h.interrupts(false);irq=false;
        if((error=h.waitFrame()))goto fail;
        h.interrupts(true);irq=true;
        if((error=h.backlight(visible?brightness:0)))goto fail;
    }
    return kIOReturnSuccess;
fail:
    (void)down(h);
    return error;
}
IOReturn PowerSequence::setBrightness(PowerHooks &h,uint32_t level) {
    if(level>65535)return kIOReturnBadArgument;
    if(fault)return kIOReturnNotReady;
    if(panel) {
        IOReturn error=h.backlight(visible?level:0);
        if(error)return error;
    }
    brightness=level;return kIOReturnSuccess;
}
IOReturn PowerSequence::setVisible(PowerHooks &h,bool value) {
    if(fault)return kIOReturnNotReady;
    if(visible==value)return kIOReturnSuccess;
    if(panel) {
        IOReturn error=h.backlight(value?brightness:0);
        if(error)return error;
    }
    visible=value;return kIOReturnSuccess;
}
}
