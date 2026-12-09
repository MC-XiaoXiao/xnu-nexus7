/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_VPE_H
#define TEGRA30_VPE_H
#include <stdint.h>
namespace TegraGLDVPE {
enum Status { Encoded=0, InvalidInstruction=1, FetchConflict=2 };
enum Bank { Temporary=1, Attribute=2, Uniform=3 };
enum Opcode { Move=1, Multiply=2, Add=3, MultiplyAdd=4, Dot3=5, Dot4=7, Minimum=9, Maximum=10,
              LessThan=11,GreaterEqual=12,Fraction=14,Floor=15,Equal=16,GreaterThan=18,LessEqual=19,NotEqual=20,
              Reciprocal=0x22,ReciprocalSquareRoot=0x24,Log2=0x2d,Exp2=0x2e };
// Software bit5 distinguishes isolated scalar opcodes2/4/13/14 from vector codes.
inline bool isScalarMath(uint32_t opcode) {
    return opcode==Reciprocal || opcode==ReciprocalSquareRoot || opcode==Log2 || opcode==Exp2;
}
enum { Negate=1, Absolute=2, Saturate=1, End=2, WriteCondition=4,
       IfPositive=8,IfZero=16,NoExport=31,Discard=63 };
struct Source {
    uint32_t bank, index;
    // Two bits per lane, x in the least significant pair (xyzw = 0xe4).
    uint32_t swizzle, flags;
};
struct Instruction {
    uint32_t opcode, destination, writeMask, exportIndex, flags;
    Source source[3];
};
// Bounded Tegra30 VPE encoding, in GPU upload word order. Scalar RCP/RSQ/LG2/EX2
// use one splatted C operand and a temporary destination, without export,
// saturation or a simultaneous vector operation.
// A non-null output points to four writable words. Failure preserves them.
// Each instruction has one shared attribute and one shared uniform fetch.
// FetchConflict requires scheduling/spilling; it must never truncate an index.
// This is not PP lowering, a shader upload packet, or permission to submit it.
Status encode(const Instruction &instruction,uint32_t *output);
// Decode only the canonical vector and isolated scalar subset emitted above.
// Re-encoding must match every bit, rejecting combined vector/scalar operations,
// relative addressing, branches and reserved fields. The only condition forms
// are CC0 updates on SLT and CC0 positive/zero predicated temporary MOVs,
// with identity predicate swizzles and no direct conditional exports.
// Four readable upload words are required; failure preserves output.
Status decode(const uint32_t *words,Instruction &output);
}
#endif
