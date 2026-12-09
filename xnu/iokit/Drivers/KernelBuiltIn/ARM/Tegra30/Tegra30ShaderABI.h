/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SHADER_ABI_H
#define TEGRA30_SHADER_ABI_H
#include <stdint.h>
#ifdef KERNEL
#include <sys/types.h>
#else
#include <stddef.h>
#endif
// Owned shader snapshots shared by the GLD producer and kernel validator.
// No Apple descriptor, borrowed pointer or userland compiler API crosses here.
namespace TegraGLDVertex {
enum { MaxInstructions=256, MaxParameters=256, MaxOutputs=9 };
// Flags in the existing owned Parameter.constant word. Boolean parameters
// are normalized to F32 zero/one before kernel submission. Constant value[]
// already uses that representation; uniform values come from current GLE data.
enum ParameterFlags { Constant=1U,Boolean=2U,ParameterFlagMask=3U };
struct Parameter {
    uint32_t constant, index, components, minimumPrecision, value[4];
};
struct Output {
    uint32_t semantic, index, components, minimumPrecision, exportIndex;
};
struct Program {
    uint32_t instructionCount, attributeMask, temporaryCount, parameterCount;
    uint32_t outputCount, arithmeticPrecision;
    uint32_t words[MaxInstructions][4];
    Parameter parameters[MaxParameters];
    Output outputs[MaxOutputs];
};
}
namespace TegraGLDFragment {
enum { MaxBatches=64, MaxUniforms=32, MaxSamplers=16, MaxAttributes=8 };
enum UniformFlags { Constant=1U,Boolean=2U,UniformFlagMask=3U };
enum { BooleanOne=0x3e000U }; // exact FP20 representation of1.0
struct Batch { uint32_t pseq, mfuSchedule, texture, aluSchedule, complement, dw; };
struct Uniform { uint32_t index, component, minimumPrecision, constant, bits; };
struct Sampler { uint32_t index, unit; };
// Attribute.tram contains the row plus this checked interpolation layout.
// Four lowp color components occupy Z.low/Z.high/W.low/W.high in that row.
enum { InterpolationFX10ZW=0x100U };
struct Attribute { uint32_t index, components, minimumPrecision, tram; };
struct Program {
    uint32_t batchCount, mfuCount, aluCount, pseqToDW;
    uint32_t uniformCount, samplerCount, attributeCount, temporaryScalars;
    Batch batches[MaxBatches];
    uint32_t mfu[MaxBatches][2], alu[MaxBatches][8];
    Uniform uniforms[MaxUniforms];
    Sampler samplers[MaxSamplers];
    Attribute attributes[MaxAttributes];
};
struct Linkage {
    uint32_t count, tramRows, vertexOutputMask;
    uint32_t words[MaxAttributes][2];
};
}
namespace TegraGLDShader {
struct Program {
    uint32_t stage;
    union { TegraGLDVertex::Program vertex;TegraGLDFragment::Program fragment; } code;
};
// Owned stage bindings in backend parameter order. Vertex words remain IEEE
// F32; fragment scalars are FP20; sampler values are GL texture-unit integers.
// Native 10B329 nonbindable uniform storage uses 16 bytes per external index,
// including each matrix column. This is not a bindable-buffer ABI or GPU IOVA.
struct UniformBindings {
    uint32_t stage,vertexCount,fragmentCount,samplerCount;
    uint32_t vertex[TegraGLDVertex::MaxParameters][4];
    uint32_t fragment[TegraGLDFragment::MaxUniforms];
    uint32_t samplerUnits[TegraGLDFragment::MaxSamplers];
};
}
#endif
