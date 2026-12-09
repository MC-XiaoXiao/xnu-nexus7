/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef IOKIT_LCD_POWER_SEQUENCE_H
#define IOKIT_LCD_POWER_SEQUENCE_H
#include <IOKit/IOReturn.h>
#include <stdint.h>
namespace LCD {
enum PowerState { Off=0, ControllerOn=1, PanelOn=2, PowerFault=3 };
/* AppleCLCD treats controller and panel power independently. The hooks below
 * describe those responsibilities, without Apple's private register layout. */
class PowerHooks {
public:
    virtual IOReturn controllerPower(bool)=0;
    virtual IOReturn initializeController()=0;
    virtual IOReturn panelPower(bool)=0;
    virtual IOReturn scanout(bool)=0;
    virtual IOReturn waitFrame()=0;
    virtual void interrupts(bool)=0;
    virtual IOReturn backlight(uint32_t)=0;
};
class PowerSequence {
    bool controller,panel,scanning,irq,fault,visible;
    uint32_t brightness;
    IOReturn down(PowerHooks &);
public:
    PowerSequence() { reset(); }
    void reset();
    void adopt(uint32_t,bool panelPowered=true);
    PowerState state() const;
    bool scanningActive() const { return scanning && !fault; }
    IOReturn set(PowerHooks &,PowerState);
    IOReturn setBrightness(PowerHooks &,uint32_t);
    // Keep the requested brightness across sleep while scanout is prepared.
    IOReturn setVisible(PowerHooks &,bool);
};
}
#endif
