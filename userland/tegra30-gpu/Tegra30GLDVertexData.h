/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_VERTEX_DATA_H
#define TEGRA30_GLD_VERTEX_DATA_H
#include <stdint.h>
#include <stddef.h>
namespace TegraGLDVertexData {
enum Status {Decoded=0,InvalidDescriptor=1,InvalidVertices=2,InvalidStorage=3};
// Current 10B329 generic GLES F32 vec4 output: immediate mode2->mode4 or
// native client-array packing with array/U8/U16/U32 source selectors.
// GLE converts BYTE/UBYTE/SHORT/USHORT (including normalized variants),
// FLOAT and FIXED client arrays with their effective source byte strides.
// Semantic24..39 identifies GL attribute0..15 independently of packed order.
// Only its verified F32 vec4 representation is accepted, not other native
// packing modes, fixed-function semantics or arbitrary client pointers.
struct Layout {uint32_t stride,attributeMask,offset[16];};
typedef char LayoutBytes[sizeof(Layout)==72?1:-1];
// Driver-published compact native format (caps+218/+21c): header followed
// by one word per semantic. GLE expands this into its array/immediate keys.
// Full F32 vec4s match the Tegra vertex backend's precision policy.
bool compactFormat(uint32_t attributeMask,uint32_t output[17]);
Status decodeLayout(const void *descriptor,size_t bytes,Layout &);
// Optional serialized cache of owned descriptor bytes. A reused native
// address has no authority: every hit compares all bytes before using layout.
struct LayoutCache {
    struct Entry {uint8_t descriptor[136];size_t bytes;Layout layout;} entries[4];
    unsigned next;
    LayoutCache():next(0){for(unsigned i=0;i<4;++i)entries[i].bytes=0;}
    Status decode(const void *,size_t,Layout &);
};
bool samePackedDescriptor(const void *current,const void *snapshot,size_t bytes,LayoutCache *cache=0);
// Coalesce two adjacent triangles only when their shared edge has identical
// complete attributes and opposite directions. Cyclic rotations preserve
// winding and triangle order. Failure leaves the separate output untouched.
bool trianglePairToStrip(const Layout &,const void *packed,size_t bytes,
                         void *output,size_t outputBytes);
// Three/four already packed vertices, in GLE's submitted order. Active slots
// become F32 vec4s in the backend ProgramFrame layout; unused vertices and
// attributes are zeroed. Inputs must be immutable and separate from output.
// Both failures preserve output. No client array or index buffer is read here.
Status unpackPrimitive(const Layout &,const void *packed,size_t bytes,uint32_t activeMask,
                       uint32_t count,uint32_t output[16][4][4]);
// Six to sixty list vertices; active attributes densely fill at most 1 KiB.
// As with unpackPrimitive, every failure preserves the complete output.
Status unpackList(const Layout &,const void *packed,size_t bytes,uint32_t activeMask,
                  uint32_t count,void *output);
Status unpackQuad(const Layout &,const void *packed,size_t bytes,uint32_t activeMask,
                  uint32_t output[16][4][4]);
}
#endif
