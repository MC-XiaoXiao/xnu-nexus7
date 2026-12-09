/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GPU_CONTROL_H
#define TEGRA30_GPU_CONTROL_H
#include "Tegra30DMA.h"
namespace TegraGPU {
enum Block { CAR,PMC,MC,Host1x,AHB,BlockCount };
enum { Channel=7,Syncpoint=31,HostASID=1,GraphicsASID=2 };
struct Operations {
    void *context;
    uint32_t (*read)(void *,Block,uint32_t);
    void (*write)(void *,Block,uint32_t,uint32_t);
    void (*barrier)(void *);
    void (*delayUS)(void *,uint32_t);
    // Reserve the board's Host1x/GR3D/MC GPU ownership under one platform lock.
    // No other OS driver may use channels or these ASIDs while held. The
    // hardware checks below cannot replace this software ownership contract.
    bool (*reserve)(void *);
    void (*release)(void *);
};
// Cold handoff only. Refuses live firmware GPU state, foreign ASIDs, active
// host channels and unpowered Host1x. Preserves DC clocks/reset/MC groups and
// every foreign group. Failure after writes retains the reservation and state
// until a platform reset/detach; a caller must keep this object and MMIO alive.
class Control {
    Operations io;
    bool held,modified,ready;
    uint32_t clockSource,clockRate;
    bool channelsIdle() const;
    bool groupsAvailable() const;
    bool preflight() const;
    bool powerOn(uint32_t);
    bool set(Block,uint32_t,uint32_t,uint32_t);
    Control(const Control &);Control &operator=(const Control &);
public:
    Control();
    bool initialize(const Operations &,uint32_t qualifiedClockHz=102000000U);
    uint32_t clockFrequency() const {return clockRate;}
    // May be called before domain installation/channel binding. Checks idle
    // consumers plus the reserved ASID and stable power/clock/reset state.
    bool owns(Tegra30DMA::Domain,uint32_t asid) const;
    bool reserved() const { return held; }
    bool touched() const { return modified; }
    bool initialized() const { return ready; }
};
}
#endif
