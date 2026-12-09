/* SPDX-License-Identifier: BSD-2-Clause
 * Per-backing IOSurface attachments shared by authorized CA/GLES clients.
 * Metadata is opaque: it never changes geometry, DMA addresses or pixel seeds.
 */
#include "Tegra30Surface.h"
#include "Tegra30SurfaceValues.h"
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSUnserialize.h>

namespace TegraDisplay {
namespace {
class Input {
public:
    char *bytes;
    uint32_t count;
    Input():bytes(0),count(0){}
    ~Input() {if(bytes)IOFree(bytes,count);}
    IOReturn copy(IOExternalMethodArguments *a) {
        const uint64_t length=a->structureInputDescriptor?
            a->structureInputDescriptor->getLength():a->structureInputSize;
        if(length<5 || length>MaxSurfaceValuesBytes+4)return kIOReturnBadArgument;
        count=(uint32_t)length;bytes=(char *)IOMalloc(count);
        if(!bytes)return kIOReturnNoMemory;
        if(a->structureInputDescriptor) {
            IOMemoryDescriptor *memory=a->structureInputDescriptor;
            IOReturn result=memory->prepare();if(result!=kIOReturnSuccess)return result;
            const bool copied=memory->readBytes(0,bytes,count)==count;
            result=memory->complete();
            if(result!=kIOReturnSuccess)return result;
            if(!copied)return kIOReturnVMError;
        }else memcpy(bytes,a->structureInput,count);
        return bytes[count-1]?kIOReturnBadArgument:kIOReturnSuccess;
    }
};
IOReturn serialize(OSObject *value,OSSerialize *&output) {
    output=OSSerialize::withCapacity(4096);
    if(!output)return kIOReturnNoMemory;
    if(!value->serialize(output))return kIOReturnNoMemory;
    return output->getLength()<=MaxSurfaceValuesBytes?kIOReturnSuccess:kIOReturnNoSpace;
}
IOReturn commit(Surface *surface,OSDictionary *next) {
    if(next->getCount()>MaxSurfaceValuesKeys)return kIOReturnNoSpace;
    OSSerialize *encoded=0;
    IOReturn result=serialize(next,encoded);
    uint32_t bytes=next->getCount() && encoded?encoded->getLength():0;
    if(encoded)encoded->release();
    if(result!=kIOReturnSuccess)return result;
    if(surface->valuesBytes>surfaceState.valuesHeap)return kIOReturnError;
    uint32_t other=surfaceState.valuesHeap-surface->valuesBytes;
    if(other>SurfaceValuesHeapBytes || bytes>SurfaceValuesHeapBytes-other)return kIOReturnNoResources;
    // Commit only after cloning, merging and serialization all succeeded.
    // The next dictionary still belongs to the caller, so retain our own ref.
    if(bytes)next->retain();
    if(surface->values)surface->values->release();
    surface->values=bytes?next:0;surface->valuesBytes=bytes;surfaceState.valuesHeap=other+bytes;
    // Original CopyValue/CopyAllValues first read control+0x14. Zero means
    // no attachments; a positive value is their initial output-size hint.
    ((uint32_t *)surface->control->getBytesNoCopy())[5]=bytes;OSSynchronizeIO();
    return kIOReturnSuccess;
}
IOReturn copyValue(OSObject *value,IOExternalMethodArguments *a) {
    if(!value) {
        a->structureOutputSize=0;a->structureOutputDescriptorSize=0;return kIOReturnSuccess;
    }
    OSSerialize *encoded=0;IOReturn result=serialize(value,encoded);
    if(result!=kIOReturnSuccess) {if(encoded)encoded->release();return result;}
    const uint32_t bytes=encoded->getLength();
    const uint64_t capacity=a->structureOutputDescriptor?
        a->structureOutputDescriptorSize:a->structureOutputSize;
    if(bytes>capacity) {
        encoded->release();
        // Native clients retry NoSpace using the shared length hint. Never
        // publish an inline byte count larger than MIG's actual allocation.
        a->structureOutputSize=0;a->structureOutputDescriptorSize=bytes;return kIOReturnNoSpace;
    }
    if(a->structureOutputDescriptor) {
        IOMemoryDescriptor *memory=a->structureOutputDescriptor;
        if(capacity>memory->getLength())result=kIOReturnBadArgument;
        else {
            result=memory->prepare();
            if(result==kIOReturnSuccess) {
                bool copied=memory->writeBytes(0,encoded->text(),bytes)==bytes;
                result=memory->complete();
                if(result==kIOReturnSuccess && !copied)result=kIOReturnVMError;
            }
        }
        if(result==kIOReturnSuccess)a->structureOutputDescriptorSize=bytes;
    }else {
        memcpy(a->structureOutput,encoded->text(),bytes);a->structureOutputSize=bytes;
    }
    encoded->release();return result;
}
}
IOReturn surfaceValuesMethod(uintptr_t owner,uint32_t selector,IOExternalMethodArguments *a) {
    if(!owner || !a || a->asyncWakePort || a->asyncReferenceCount ||
       a->scalarInputCount || a->scalarOutputCount ||
       (a->structureInputDescriptor?a->structureInputSize!=0:
            (!a->structureInput || !a->structureInputSize)))return kIOReturnBadArgument;
    const bool copying=selector==CopyValuesSelector;
    if(!copying && selector!=SetValuesSelector && selector!=RemoveValuesSelector)return kIOReturnUnsupported;
    if(a->structureOutputDescriptor) {
        if(!copying || a->structureOutputSize)return kIOReturnBadArgument;
    }else if(a->structureOutputDescriptorSize ||
       (copying?(a->structureOutputSize && !a->structureOutput):a->structureOutputSize!=0))return kIOReturnBadArgument;
    Input input;IOReturn result=input.copy(a);if(result!=kIOReturnSuccess)return result;
    uint32_t id;memcpy(&id,input.bytes,4);
    Surface *surface=surfaceState.find(id);
    if(!surface)return kIOReturnNotFound;
    if(!surfaceState.access.allows(owner,id))return kIOReturnNotPermitted;
    const char *payload=input.bytes+4;
    if(copying || selector==RemoveValuesSelector) {
        // No embedded nul bytes: an explicit empty key is the all-values ABI.
        if(strlen(payload)!=input.count-5)return kIOReturnBadArgument;
        if(copying)return copyValue(surface->values?
            (*payload?surface->values->getObject(payload):(OSObject *)surface->values):0,a);
    }
    OSDictionary *next=surface->values?OSDictionary::withDictionary(surface->values):OSDictionary::withCapacity(2);
    if(!next)return kIOReturnNoMemory;
    if(selector==RemoveValuesSelector) {
        if(*payload)next->removeObject(payload);else next->flushCollection();
    }else {
        OSObject *object=OSUnserializeXML(payload,0);
        OSArray *array=OSDynamicCast(OSArray,object);
        result=kIOReturnBadArgument;
        if(array && array->getCount()==2) {
            OSString *key=OSDynamicCast(OSString,array->getObject(1));
            if(key && key->getLength())
                result=next->setObject(key,array->getObject(0))?kIOReturnSuccess:kIOReturnNoMemory;
        }else if(array && array->getCount()==1) {
            OSDictionary *values=OSDynamicCast(OSDictionary,array->getObject(0));
            if(values)result=next->merge(values)?kIOReturnSuccess:kIOReturnNoMemory;
        }
        if(object)object->release();
    }
    if(result==kIOReturnSuccess)result=commit(surface,next);
    next->release();return result;
}
}
