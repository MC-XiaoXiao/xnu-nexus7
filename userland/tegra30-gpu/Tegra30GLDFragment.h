/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_FRAGMENT_H
#define TEGRA30_GLD_FRAGMENT_H
#include <stdint.h>
#ifdef KERNEL
#include <sys/types.h>
#else
#include <stddef.h>
#endif
#include "Tegra30GLDVertex.h"
namespace TegraGLDRaster {struct BlendState;}
namespace TegraGLDFragment {
enum Status { Compiled=0, InvalidPP=1, UnsupportedPP=2, ResourceLimit=3 };
// FP20 normal finite conversion. Signed zero is canonicalized; values outside
// the supported normal range fail without changing output. No FP instructions.
bool encodeFP20(uint32_t float32Bits,uint32_t &output);
// GLES2 mediump/lowp float straight-line PP. FP20 arithmetic, FX10 sampled
// colors/output, bounded scalar register allocation and separate pipeline
// streams. Arithmetic supports multiple interpolants and in-place swizzles
// through reusable FP20 scratch storage. F32 varying declarations use FP20
// interpolation; highp fragment arithmetic, loops, derivatives and MRT
// are rejected.
// Typed boolean constants/uniforms and private temporaries use exactFP20
// zero/one. MOV, NOT/ANL/ORL/XRL, Boolean EQ/NE and Boolean-to-float MTC
// preserve that representation. Float-to-Boolean MTC uses hardware zero
// classification followed by complement. Float comparisons classify an ALU
// difference directly with zero/positive/nonnegative conditions, without an
// intermediate difference store; SNE complements the equality flag. This
// retains the existing FP20 precision/exceptional-value limits. Boolean
// varyings are rejected.
// ANY/ALL read the complete declared source operand width, preserve aliased
// input components, fold exact truth values and broadcast the scalar result.
// Generic DOT preserves native width1 componentwise multiplication and
// reduces widths2..4. DPH adds the modified/swizzled second operand's w after
// its XYZ sum. XPD writes only XYZ, snapshotting in-place input components
// before either product/difference batch. Only final results are saturated.
// Straight-line KIL accepts a zero condition token and zero/one float source;
// source form discards on any negative component. Unconditional discard may
// omit color outputs. Bounded source-form Boolean IF/ELSE/ENDIF is converted
// to copy-on-write versions and typed CMP result joins. Nested path guards
// gate KIL side effects; only genuinely surviving paths require color writes.
// Condition-register flow/KIL, loops and early returns remain unsupported.
// Both branches' side-effect-free arithmetic/texture reads are scheduled;
// undefined input components remain rejected independently in each branch.
// A complete lowered final color version shares the reserved output rows,
// avoiding a second four-scalar allocation before its final identity export.
// Failure preserves output; no command packets or borrowed pointers survive.
Status compileGLES2(const void *bytes,size_t length,Program &output);
// Internal constant-color clear stage, with vec4 uniform0 and no samplers or
// interpolants. The unified check compares it with freshly compiled Apple PP.
void initializeColorProgram(Program &output);
// Append an rt1 PSEQ read and premultiplied source-over epilogue. The original
// output pack clamps source to FX10 before blending. No added sampler/uniform
// or temporary is needed. Failure preserves the entire input program.
Status sourceOver(Program &program);
// SRC_ALPHA / ONE_MINUS_SRC_ALPHA. Separate alpha uses ONE for the source
// alpha lane; ordinary glBlendFunc applies SRC_ALPHA to that lane as well.
Status sourceAlphaOver(Program &program,bool separateAlpha);
// ONE/ONE, optionally SRC_ALPHA/ONE for RGB (and alpha unless separate).
Status additive(Program &program,bool sourceAlpha,bool separateAlpha);
enum SubtractAlpha { SubtractSame,SubtractOpposite,SubtractAdd,SubtractSource,SubtractDestination,SubtractOver };
// ONE/ONE RGB subtraction, source-destination or destination-source. Alpha
// independently selects the same/opposite subtraction, sum, copy or over.
Status subtract(Program &program,bool reverse,SubtractAlpha alpha);
// Independent RGB/alpha equations and standard color/alpha/constant factors.
// SRC_ALPHA_SATURATE uses a bounded factor/product prefix and final output
// batch. Constants are appended only when consumed; failure preserves output.
Status generalBlend(Program &program,const TegraGLDRaster::BlendState &state);
// ONE/ONE_MINUS_SRC_COLOR; alpha uses the equivalent source-alpha factor.
Status screen(Program &program);
Status clearBlend(Program &program);
Status keepDestination(Program &program);
enum MultiplyAlpha { MultiplyProduct,MultiplySourceAlpha,MultiplyDestinationAlpha,MultiplyOverAlpha };
// Color product, with the independently selected native alpha equation.
Status multiply(Program &program,MultiplyAlpha alpha);
// DST_COLOR / ONE_MINUS_SRC_ALPHA, alpha either Da or source-over.
Status multiplyOver(Program &program,bool sourceOverAlpha);
enum ExtremaAlpha { ExtremaSame,ExtremaOpposite,ExtremaSource,ExtremaDestination,ExtremaOver };
// MIN/MAX ignore blend factors. RGB and alpha equations remain independent.
Status extrema(Program &program,bool maximum,ExtremaAlpha alpha);
enum PorterDuff { DestinationOver,SourceIn,SourceOut,DestinationIn,DestinationOut,
                  SourceAtop,DestinationAtop,ExclusiveOr };
Status porterDuff(Program &program,PorterDuff mode);
// Preserve disabled RGBA lanes through the authorized current-target read.
// Reuse an existing source-over epilogue, or append a masked copy epilogue.
// No extra sampler/uniform/temporary is introduced. Failure preserves input.
Status colorMask(Program &program,uint32_t enabledChannels);
// Final RGB-target storage step, after blending and colorMask. Write opaque
// alpha only in the final DW group, retaining original source alpha for RGB
// blend factors. No extra streams/resources; failure preserves the program.
// This does not itself admit a new framebuffer format.
Status opaqueAlpha(Program &program);
// Matches Apple external varying indices and computes the compressed export
// rank from the WHOLE vertex output mask, including unused/sparse exports.
// Failure preserves output. No-varying programs get one no-write LINK.
Status linkVaryings(const TegraGLDVertex::Program &vertex,const Program &fragment,Linkage &output);
}
#endif
