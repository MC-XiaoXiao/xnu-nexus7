/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_BATTERY_HARDWARE_H
#define TEGRA30_BATTERY_HARDWARE_H
#include "Nexus7BatteryData.h"
#include "Tegra30I2CPacket.h"
namespace NexusBattery {
enum {I2C=NexusI2C5::I2C,CAR=NexusI2C5::CAR,GPIO=NexusI2C5::GPIO,Pinmux=NexusI2C5::Pinmux};
template<class IO> void reset(IO &io) {NexusI2C5::reset(io);}
template<class IO> bool prepare(IO &io) {return NexusI2C5::prepare(io);}
template<class IO> bool readRegister(IO &io,unsigned slave,uint8_t reg,uint8_t *bytes,unsigned count) {
    if (slave!=Gauge && slave!=Charger) return false;
    return NexusI2C5::readRegister(io,slave,reg,bytes,count);
}
}
#endif
