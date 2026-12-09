/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_SHADER_H
#define TEGRA30_GLD_SHADER_H
#include "Tegra30GLDVertex.h"
#include "Tegra30GLDFragment.h"
#ifdef KERNEL
#include <sys/types.h>
#else
#include <stddef.h>
#endif
namespace TegraGLDShader {
enum Status { Compiled=0,InvalidDescriptor=1,InvalidPP=2,UnsupportedPP=3,ResourceLimit=4,NoMemory=5,InvalidUniforms=6 };
// Native GLEngine descriptor prefix: type at0, stage at2, raw PP pointer at8.
// The descriptor and its PP are borrowed, readable engine-owned storage for
// the duration of compile. Later descriptor fields are neither owned nor read.
struct Descriptor { uint16_t type;uint8_t stage,flags;uint32_t opaque;const void *rawPP; };
typedef char DescriptorPPAt8[__builtin_offsetof(Descriptor,rawPP)==8?1:-1];
#ifdef __arm__
typedef char DescriptorARMBytes[sizeof(Descriptor)==12?1:-1];
#endif
struct Runtime {
    void *(*linearize)(const void *,uint32_t,const uint32_t *);
    void (*release)(void *);
};
// Caller supplies a readable current native vector range. Copy only declared
// bindings, respecting their original external indices and component counts.
// Constants need no storage. No pointer survives, failure preserves output.
// activeOnly is for initialized private draw storage: shader counts bound
// the active arrays, and inactive arrays retain their previous bytes.
Status bindUniforms(const Program &,const void *vectors,size_t bytes,UniformBindings &,bool activeOnly=false);
// Copy bounded active code/bindings from an owned compiled stage. Unused
// destination array tails retain their old bytes. Consumers must honor active
// counts; compact wire encoding normalizes tails. This is not ISA validation.
bool copyActiveProgram(const Program &,Program &);
// Runtime callbacks implement the native PP linearization boundary, not a
// replacement shader compiler. Output owns every instruction/binding; temporary
// native linear PP is released on both backend success and backend failure.
// No partial output survives failure. No resource/GPU submission occurs.
// Validate the descriptor and bounded readable raw PP envelope. Byte length
// is preserved on rejection; neither the native linearizer nor GPU runs.
Status sourceSize(const Descriptor &,size_t &);
Status compile(const Descriptor &,const Runtime &,Program &);
// Calls original iOS GLProgrammability entry points on Apple builds. Host
// callers use compile with explicit callbacks; no host GLSL replacement exists.
Status compileNative(const Descriptor &,Program &);
// Fixed internal clear shaders: attribute0 is clip-space position, uniform0
// is RGBA color. No current GLES program, sampler or borrowed PP is consumed.
void initializeClearPrograms(Program &vertex,Program &fragment);
}
#endif
