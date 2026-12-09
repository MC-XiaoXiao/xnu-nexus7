/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_PP_H
#define TEGRA30_GLD_PP_H
#include <stdint.h>
#include <stddef.h>
namespace TegraGLDPP {
// Decoded Apple PP is not Tegra executable code. Instruction flags/precision
// remain explicit so the backend cannot silently discard their semantics.
enum Status { Decoded=0, InvalidStream=1, UnsupportedStream=2 };
enum Bank { Attribute=0, Temporary=1, Parameter=2, Output=3 };
enum DataType { Float=0,Boolean=1,Integer=2,UnsignedInteger=3,Double=4 };
enum Opcode { Move=0, AbsoluteValue=2, Ceiling=3, Fraction=4, Floor=5, Sign=7,Any=8,All=9,LogicalNot=10,
              SquareRoot=12, ReciprocalSquareRoot=13, Reciprocal=14, Exp2=16, Log2=19,
              Add=31, Subtract=32, Multiply=34,LogicalAnd=36,LogicalOr=37,LogicalXor=38,Dot=39,Dot3=40, Dot4=41,HomogeneousDot=42, Minimum=44, Maximum=45,Cross=46,
              Equal=49,GreaterEqual=50,GreaterThan=51,LessEqual=52,LessThan=53,NotEqual=54,Power=56, Divide=58,
              Interpolate=60, Clamp=61, Compare=62, MultiplyAdd=63, Texture=66, Return=77,Kill=79,
              If=85,Else=88,EndIf=89,Convert=109,Noop=111,
              SelectValue=250,GuardedKill=251 };
// SelectValue/GuardedKill are private lowering operations, never decoded from
// caller-supplied PP bytes. The original SEL57 is an indexed vector operation.
enum { MaxBindings=256, MaxOperations=256, MaxConstants=256 };
struct Binding {
    uint32_t raw[2];
    uint16_t index;
    uint8_t components, precision, type;
    bool constant;
};
struct Operand {
    uint32_t raw[2];
    uint16_t index;
    uint8_t bank, components, swizzle[4], writeMask;
    bool negate, absolute;
};
struct Operation {
    uint32_t raw[2], textureConfig[2];
    // type is the native OpPrimitiveType, independent of the destination's
    // ReturnPrimitiveType (in particular, float comparisons return booleans).
    uint8_t opcode, precision, components, type, sourceCount;
    bool saturate;
    Operand destination, source[3];
};
struct Program {
    uint32_t header[36];
    uint32_t stage, tokenCount;
    uint32_t temporaryCount, attributeCount, parameterCount, outputCount;
    uint32_t operationCount, constantCount;
    bool allPathsDiscard,controlFlowLowered;
    Binding temporaries[MaxBindings], attributes[MaxBindings];
    Binding parameters[MaxBindings], outputs[MaxBindings];
    uint32_t constants[MaxConstants][4];
    Operation operations[MaxOperations];
};
// Requires a readable caller-owned byte range. No borrowed pointers survive.
// Failure leaves output unchanged. Source-form structured IF/ELSE/ENDIF and
// NOOP are decoded alongside bounded GLES2 PP. Other flow/array/address
// formats return UnsupportedStream.
Status decode(const void *bytes,size_t length,Program &output);
// Native MOV destinations map packed result components to enabled vector
// lanes (for example res.__xy). Rebase those reads before backend lowering.
// Decoding itself retains the exact native operand tokens.
Status lowerPackedMoves(Program &);
// Convert nested source-form Boolean IFs to owned temporary versions and
// typed selections; only fragment KIL has an externally visible side effect
// and is guarded by the complete active path. No loops/conditional returns.
// Track no-source and exact negative-unit KIL as terminating the active path,
// including straight-line discard-only programs with no declared color.
// Bounded at eight nesting levels and the existing binding/operation limits.
// Failure preserves input. Stream header/offsets remain original evidence;
// the returned operation/binding members are an internal lowered program.
Status lowerControlFlow(Program &);
bool comparison(uint8_t opcode);
unsigned reductionWidth(const Operation &);
// Generic DOT uses source0's declared width. The scalar form is componentwise
// MUL in the native VM, so zero here means no reduction (including DOT1).
unsigned dotWidth(const Operation &);
// Logical lanes before each operand's swizzle. DPH consumes source1.w in
// addition to XYZ; XPD consumes only the two axes needed by each result lane.
unsigned sourceReadMask(const Operation &,unsigned source);
// Backends represent private boolean temporaries/constants as float0/1. Keep
// those values typed: ordinary float math must never reinterpret VM masks.
// No integer arithmetic or boolean attribute/varying/export path. Boolean
// parameters require backend normalization before their values reach the GPU.
bool operationTypes(const Program &,const Operation &);
}
#endif
