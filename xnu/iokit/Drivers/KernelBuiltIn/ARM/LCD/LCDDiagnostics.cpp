/* SPDX-License-Identifier: BSD-2-Clause
 * Opt-in kernel workload: real IRQ delivery, panel-only off, full off and resume.
 * A timer releases the workloop between steps so IRQ actions can make progress.
 */
#include "IOLCDController.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
void IOLCDController::startDiagnostics() {
    if(!powerActive || !online)return;
    diagnosticTimer=IOTimerEventSource::timerEventSource(this,diagnosticTick);
    if(!diagnosticTimer || loop->addEventSource(diagnosticTimer)!=kIOReturnSuccess) {
        IOLog("[lcd-test] FAIL timer\n");return;
    }
    diagnosticAdded=true;diagnosticPhase=0;
    diagnosticTimer->setTimeoutMS(1000);
}
void IOLCDController::stopDiagnostics() {
    if(diagnosticTimer)diagnosticTimer->cancelTimeout();
    if(diagnosticAdded)loop->removeEventSource(diagnosticTimer);
    diagnosticAdded=false;
    if(diagnosticTimer)diagnosticTimer->release();diagnosticTimer=0;
}
void IOLCDController::diagnosticTick(OSObject *owner,IOTimerEventSource *timer) {
    IOLCDController *c=(IOLCDController *)owner;
    if(!c->online)return;
    LCD::VBlank v;LCD::PowerState state;
    IOReturn error=c->getVBlank(&v);
    if(!error)error=c->getDisplayPowerState(&state);
    if(error)goto failed;
    switch(c->diagnosticPhase) {
    case 0:
        if(state!=LCD::PanelOn || !v.sequence) {error=kIOReturnNotReady;break;}
        error=c->paint_test_pattern();
        if(!error)error=c->setBacklight(8192);
        // Emit the protocol start after the first timer interval, rather than
        // amid early SMP boot output that can interleave individual characters.
        if(!error)IOLog("[lcd-test] BEGIN\n[lcd-test] ON seq=%llu\n",(unsigned long long)v.sequence);
        break;
    case 1:
        error=c->setBacklight(32768);
        if(!error)IOLog("[lcd-test] BACKLIGHT\n");
        break;
    case 2:
        error=c->setDisplayPowerState(LCD::ControllerOn);
        c->diagnosticSequence=v.sequence;
        break;
    case 3:
        if(state!=LCD::ControllerOn || v.sequence<=c->diagnosticSequence) {error=kIOReturnNotReady;break;}
        IOLog("[lcd-test] PANEL_OFF seq=%llu\n",(unsigned long long)v.sequence);
        error=c->setDisplayPowerState(LCD::Off);
        // Snapshot after the transition; a queued IRQ action must be suppressed.
        if(!error)error=c->getVBlank(&v);
        c->diagnosticSequence=v.sequence;
        break;
    case 4:
        if(state!=LCD::Off || v.sequence!=c->diagnosticSequence) {error=kIOReturnNotReady;break;}
        IOLog("[lcd-test] OFF seq=%llu\n",(unsigned long long)v.sequence);
        error=c->setDisplayPowerState(LCD::PanelOn);
        break;
    case 5:
        if(state!=LCD::PanelOn || v.sequence<=c->diagnosticSequence) {error=kIOReturnNotReady;break;}
        error=c->program_hardware(c->nativeMode); // verify restored active bank and clock
        if(!error) {
            c->interrupts(false);
            error=c->finish_test_pattern();
            c->interrupts(true);
        }
        if(!error)error=c->program_hardware(c->nativeMode);
        if(!error) {
            IOLog("[lcd-test] SCANOUT_RESTORED\n");
            IOLog("[lcd-test] RESUME seq=%llu cold=%u\n[lcd-test] PASS\n",(unsigned long long)v.sequence,c->forceColdStart);
            c->diagnosticPhase=6;return;
        }
        break;
    default:return;
    }
    if(error)goto failed;
    ++c->diagnosticPhase;timer->setTimeoutMS(1000);return;
failed:
    IOLog("[lcd-test] FAIL phase=%u error=0x%x\n",c->diagnosticPhase,error);
    c->setDisplayPowerState(LCD::Off);
}
