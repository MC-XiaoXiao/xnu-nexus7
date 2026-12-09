/* SPDX-License-Identifier: BSD-2-Clause
 * ARM32 IOAccelerator.framework device/context boundary, verified with the
 * original iPad3,4 10B329 transport code. These are wire records, not host1x
 * command words. Addresses are task mappings produced by the kernel.
 */
#ifndef TEGRA30_GRAPHICS_ABI_H
#define TEGRA30_GRAPHICS_ABI_H
#include <stdint.h>
namespace TegraGraphics {
enum { GLContextType=0, DeviceType=1, SharedType=2,
       DeviceConfigSelector=0, DeviceNameSelector=1, DeviceInfoSelector=2,
       SidebandMemory=0, FenceMemory=1, FenceReadbackMemory=2,
       DeviceInfoBytes=0x160, DeviceNameBytes=64, DeviceConfigCount=5,
       GLDDispatchSlots=122 };
// Original IOAccelContextSubmitDataBuffers copies context+0x40..+0xa7.
// Each used byte count is uint64_t. This requests command/resource buffers;
// it is not an array of physical GPU addresses or host1x opcodes.
enum { FinishSelector=0, SubmitSelector=2, SubmitBytes=0x68, MaxDataBufferClasses=12 };
enum { RequestDataBufferSelector=3, DataBufferRecordBytes=0x28,
       SubmitReplyHeaderBytes=16, MaxResourcePrivateBytes=4096 };
struct RequestDataBuffer { uint32_t bufferClass,bytes; };
// Original CreateDataBuffer copies the low words into resource+0x10..0x1c,
// then atomically retains clientShared+0x18. These are task mappings, NOT DMA.
struct DataBufferRecord {
    uint64_t dataAddress,dataBytes,resourceSysMemAddress,clientSharedAddress;
    uint64_t opaque20;
};
struct SubmitReplyHeader { uint32_t classCount,opaque04,opaque08,opaque0c; };
// Partial task-visible structures: remaining fields are intentionally unnamed.
// They are writable by user code; the kernel must use its owned resource table
// and real DMA fences to decide reclamation, never trust these reference counts.
struct ResourceClientShared { uint32_t opaque00[6]; int32_t references; };
struct ResourceSysMem { uint32_t opaque00[16]; uint32_t identifier; };
typedef char SharedReferencesOffset[__builtin_offsetof(ResourceClientShared,references)==0x18?1:-1];
typedef char SysMemIdentifierOffset[__builtin_offsetof(ResourceSysMem,identifier)==0x40?1:-1];
typedef char DataBufferRecordSize[sizeof(DataBufferRecord)==DataBufferRecordBytes?1:-1];
typedef char RequestDataBufferSize[sizeof(RequestDataBuffer)==8?1:-1];
typedef char SubmitReplyHeaderSize[sizeof(SubmitReplyHeader)==SubmitReplyHeaderBytes?1:-1];
// Reply has count records followed by count private payloads. Apple obtains
// privateBytes from DeviceInfo+0x18; it is not a renderer feature mask.
inline bool submitReplySize(uint32_t count,uint32_t privateBytes,uint32_t &bytes) {
    if(count>MaxDataBufferClasses || privateBytes>MaxResourcePrivateBytes)return false;
    bytes=SubmitReplyHeaderBytes+count*(DataBufferRecordBytes+privateBytes);return true;
}
struct SubmitRequest {
    uint32_t options,classCount;
    uint64_t usedBytes[MaxDataBufferClasses];
};
typedef char SubmitRequestSize[sizeof(SubmitRequest)==SubmitBytes?1:-1];
typedef char SubmitUsedOffset[__builtin_offsetof(SubmitRequest,usedBytes)==8?1:-1];
struct Event {
    uint32_t opaque[2];
    uint32_t value;
    int32_t index;
};
/* The first 32 bytes are copied by IOAccelDeviceCreate into its CF object.
 * Offsets 0x10/0x14 remain unnamed. Offset0x18 is the per-resource private
 * payload size, established by SubmitDataBuffers/CreateDataBuffer code.
 */
struct DeviceInfo {
    uint64_t countersAddress;
    uint64_t eventsAddress;
    uint32_t opaque10,opaque14,resourcePrivateBytes,counterCount;
    char eventTestSymbol[64];
    uint32_t counterOffsets[64];
};
typedef char DeviceInfoSize[sizeof(DeviceInfo)==DeviceInfoBytes?1:-1];
typedef char DeviceInfoSymbolOffset[__builtin_offsetof(DeviceInfo,eventTestSymbol)==0x20?1:-1];
typedef char DeviceInfoCountersOffset[__builtin_offsetof(DeviceInfo,counterOffsets)==0x60?1:-1];
typedef char EventSize[sizeof(Event)==16?1:-1];
/* Single-counter mode uses Apple's own IOAccelDeviceTestEventSingle routine.
 * It reads a read-only completed counter. The kernel advances it ONLY after a
 * real host1x completion fence; submitting bytes is never completion.
 * No trusted code should use this record to advertise an absent GPU backend.
 */
inline bool singleCounterInfo(DeviceInfo &out,uint32_t counters,uint32_t events) {
    if(!counters || (counters&4095) || counters>0x3ffff000U ||
       !events || (events&4095) || events>0x3ffff000U)return false;
    DeviceInfo value={0,0,0,0,0,0,{0},{0}};
    value.countersAddress=counters;value.eventsAddress=events;value.counterCount=1;
    const char symbol[]="IOAccelDeviceTestEventSingle";
    for(unsigned i=0;i<sizeof(symbol);++i)value.eventTestSymbol[i]=symbol[i];
    out=value;return true;
}
}
#endif
