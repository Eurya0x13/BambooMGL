// MobileGL - MobileGL/MG_Backend/DirectGLES/Managers.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"

namespace MobileGL::MG_Backend::DirectGLES {
    Uint g_backendContextGeneration = 1;
    constexpr const char* BASE_INSTANCE_LOWERED_NAME = "mg_BaseInstanceLowered";
    constexpr const char* ZERO_BASED_INSTANCE_ID_NAME = "mg_ZeroBasedInstanceID";

    // See the block comment on ForEachViewportRoutingPass in Managers.h. Auto is ON, including on
    // a driver that advertises GL_OES_viewport_array: that extension gives the shader a name, not
    // the driver fifteen more rectangles to rasterize against, and nothing in MobileGL has ever
    // programmed the indexed state it would need.
    Bool ViewportArrayEmulationEnabled() {
        return MG_Config::Features.EsprytViewportArrayEmulation != MG_Config::QuirkOverride::ForceOff;
    }

    Bool g_anyProgramRoutesViewportIndex = false;

    GLenum ResolveBackendMinFilter(const SamplerParameters& samplerParams, Bool avoidMipmapMinFilter) {
        GLenum filter = MG_Util::ConvertSamplerFilterModeToGLEnum(samplerParams.minFilter, samplerParams.mipmapMode);
        if (!avoidMipmapMinFilter) {
            return filter;
        }
        switch (filter) {
        case GL_NEAREST_MIPMAP_NEAREST:
        case GL_NEAREST_MIPMAP_LINEAR:
            return GL_NEAREST;
        case GL_LINEAR_MIPMAP_NEAREST:
        case GL_LINEAR_MIPMAP_LINEAR:
            return GL_LINEAR;
        default:
            return filter;
        }
    }

    String ReplaceIdentifier(String source, const String& from, const String& to) {
        SizeT pos = 0;
        while ((pos = source.find(from, pos)) != String::npos) {
            const Bool leftIsIdent =
                pos > 0 && (std::isalnum(static_cast<unsigned char>(source[pos - 1])) || source[pos - 1] == '_');
            const SizeT end = pos + from.size();
            const Bool rightIsIdent =
                end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_');
            if (!leftIsIdent && !rightIsIdent) {
                source.replace(pos, from.size(), to);
                pos += to.size();
            } else {
                pos = end;
            }
        }
        return source;
    }

    String InjectUniformAfterVersion(String source, const String& declaration) {
        const SizeT versionPos = source.find("#version");
        if (versionPos == String::npos) {
            return declaration + "\n" + source;
        }

        const SizeT lineEnd = source.find('\n', versionPos);
        if (lineEnd == String::npos) {
            return source + "\n" + declaration + "\n";
        }
        source.insert(lineEnd + 1, declaration + "\n");
        return source;
    }

    namespace {
        Bool g_processTeardown = false;
        std::once_flag g_teardownSentinelOnce;

    } // namespace

    Bool InProcessTeardown() {
        return g_processTeardown;
    }
    Bool InProcessExit() {
        return g_processTeardown;
    }
    void EnsureProcessTeardownSentinel() {
        std::call_once(g_teardownSentinelOnce, [] { std::atexit(+[] { g_processTeardown = true; }); });
    }

    Bool VertexStageStorageBlockUsable(Int maxVertexShaderStorageBlocks) {
        // One block is all the indirect-params view needs, so this is a >= 1 test and not a
        // budget calculation. Negative is treated as unusable rather than clamped: a driver
        // that leaves the out-param untouched is telling us nothing, and guessing "yes" here
        // is what produces an unlinkable program.
        return maxVertexShaderStorageBlocks >= 1;
    }

    static Bool CanUseVertexStageStorageBlock() {
        return VertexStageStorageBlockUsable(g_GLESCapabilities.MaxVertexShaderStorageBlocks);
    }

    String EmulateBaseInstanceInVertexShader(String source, GLenum shaderType) {
        if (shaderType != GL_VERTEX_SHADER || source.find("gl_BaseInstance") == String::npos) {
            return source;
        }
        String replaced = ReplaceIdentifier(source, "gl_BaseInstance", BASE_INSTANCE_UNIFORM_NAME);
        if (replaced == source) {
            // Only a substring hit (e.g. gl_BaseInstanceARB inside a SPIRV-Cross #ifdef
            // fallback); nothing was rewritten, so nothing must be declared either.
            return source;
        }
        return InjectUniformAfterVersion(std::move(replaced),
                                         String("uniform highp int ") + BASE_INSTANCE_UNIFORM_NAME + ";");
    }

    // The LowerDrawParametersPass demotes gl_DrawID / gl_BaseInstance / gl_BaseVertex to plain
    // Private globals (mg_DrawID / mg_BaseInstanceLowered / mg_BaseVertex); SPIRV-Cross then
    // emits them as ordinary global declarations. mg_DrawID / mg_BaseVertex become uniforms fed
    // per (sub-)draw. gl_BaseInstance is special: for indirect draws its value lives in the
    // (possibly GPU-written) indirect command buffer, so its declaration expands into a
    // std430 SSBO view of that buffer indexed by a CPU-computed word index, with the plain
    // mg_BaseInstance uniform as the fallback for non-indirect draws.
    //
    // The word index is stored ONE-BASED, so that zero - the value every GLSL uniform starts
    // at - is the "not an indirect draw" sentinel. Nothing seeds this uniform before a
    // program's first draw, and the non-indirect draw entry points never write it at all, so a
    // zero-based index with a negative sentinel would leave every such draw reading
    // mg_indirectWords[0] out of a storage buffer no one bound. That is not a silent zero on a
    // real driver: it returned garbage on Adreno, and a garbage gl_BaseInstance pushed the CTS
    // shader_draw_parameters geometry clean off screen.
    String PromoteDrawParameterGlobalsToUniforms(String source, GLenum shaderType) {
        if (shaderType != GL_VERTEX_SHADER) {
            return source;
        }
        source = PromoteNarrowIntegerWidthGlobals(std::move(source));
        for (const char* name : {DRAW_ID_UNIFORM_NAME, BASE_VERTEX_UNIFORM_NAME}) {
            for (const char* declPrefix :
                 {"highp int ", "mediump int ", "lowp int ", "int ", "highp uint ", "mediump uint ", "uint "}) {
                const String declaration = String(declPrefix) + name + ";";
                const SizeT pos = source.find(declaration);
                if (pos == String::npos) {
                    continue;
                }
                // Only promote a standalone global declaration, not a uniform we already emitted.
                const Bool alreadyUniform = pos >= 8 && source.compare(pos - 8, 8, "uniform ") == 0;
                if (!alreadyUniform) {
                    const Bool hasPrecision =
                        std::strncmp(declPrefix, "int ", 4) != 0 && std::strncmp(declPrefix, "uint ", 5) != 0;
                    const String qualifier = hasPrecision ? "uniform " : "uniform highp ";
                    source.replace(pos, declaration.size(), qualifier + declaration);
                }
                break;
            }
        }
        for (const char* declPrefix : {"highp int ", "mediump int ", "lowp int ", "int "}) {
            const String declaration = String(declPrefix) + BASE_INSTANCE_LOWERED_NAME + ";";
            SizeT pos = source.find(declaration);
            if (pos == String::npos) {
                continue;
            }
            // On drivers where native indirect draws leak the command's baseInstance into
            // gl_InstanceID (ANGLE-on-Vulkan; IndirectDrawInstanceIdIncludesBaseInstance),
            // rebase gl_InstanceID back to zero during those draws so shaders computing
            // gl_BaseInstance + gl_InstanceID don't add the base twice. Scoped to shaders
            // using gl_BaseInstance: only they take the native indirect SSBO machinery.
            const Bool rebaseInstanceId = g_GLESCapabilities.IndirectDrawInstanceIdIncludesBaseInstance &&
                                          source.find("gl_InstanceID") != String::npos;
            if (rebaseInstanceId) {
                source = ReplaceIdentifier(source, "gl_InstanceID", ZERO_BASED_INSTANCE_ID_NAME);
                pos = source.find(declaration); // the declaration contains no gl_InstanceID
            }
            const Int paramsBinding = g_GLESCapabilities.MaxShaderStorageBufferBindings > 0
                                          ? g_GLESCapabilities.MaxShaderStorageBufferBindings - 1
                                          : 0;
            // The whole indirect half of this machinery is a storage block read from the VERTEX
            // stage, and a storage block in the vertex stage is optional in both APIs: the
            // minimum for GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS is 0 (GL 4.6 table 23.64, ES 3.2
            // table 21.44) and ARM's GLES driver takes that allowance - a Mali-G925 reports 0.
            // Emitting the block anyway does not make it work; it makes the program UNLINKABLE
            // ("The number of vertex shader storage blocks (1) is greater than the maximum
            // number allowed (0)"), and because the frontend's LINK_STATUS is glslang's and not
            // the driver's, the application never learns: every draw with that program silently
            // renders nothing. Dropping just the indirect half costs strictly less.
            const Bool canReadIndirectParamsFromVertexStage = CanUseVertexStageStorageBlock();
            String machinery;
            if (source.find(String("uniform highp int ") + BASE_INSTANCE_UNIFORM_NAME + ";") == String::npos) {
                machinery += String("uniform highp int ") + BASE_INSTANCE_UNIFORM_NAME + ";\n";
            }
            if (!canReadIndirectParamsFromVertexStage) {
                // Degraded, but contained and loud. gl_BaseInstance collapses to the plain
                // mg_BaseInstance uniform, which the non-indirect draw entry points do set
                // correctly - so ordinary instanced draws are unaffected. What is lost is the
                // per-command baseInstance of an INDIRECT draw, which lives in the (possibly
                // GPU-written) command buffer and can only be read through this block: those
                // draws now see the last uniform value rather than their own command's. No
                // alternative path is attempted, deliberately - there is nowhere else in the
                // vertex stage to read a GPU-written buffer from.
                //
                // MGLOG_E_ONCE, not _D: this silently changes rendering for exactly the
                // workloads (Create/Flywheel indirect instancing) whose bug reports are
                // impossible to read without it, and once per process is bounded.
                MGLOG_E_ONCE("gl_BaseInstance: this driver reports GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS = %d, so the "
                             "%s storage block an indirect draw's baseInstance must be read through cannot be "
                             "declared in the vertex stage. Dropping indirect baseInstance support: non-indirect "
                             "draws are correct, indirect draws will see a stale per-command baseInstance.",
                             g_GLESCapabilities.MaxVertexShaderStorageBlocks, INDIRECT_PARAMS_BLOCK_NAME);
                if (rebaseInstanceId) {
                    // Without the block there is no per-command baseInstance to subtract, and
                    // the uniform is the same value the define below resolves to, so rebasing
                    // by it would cancel the base out of gl_InstanceID twice.
                    machinery += String("#define ") + ZERO_BASED_INSTANCE_ID_NAME + " gl_InstanceID\n";
                }
                machinery += String("#define ") + BASE_INSTANCE_LOWERED_NAME + " (" + BASE_INSTANCE_UNIFORM_NAME + ")";
                source.replace(pos, declaration.size(), machinery);
                break;
            }
            machinery += String("uniform highp int ") + BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME + ";\n";
            machinery += String("layout(std430, binding = ") + std::to_string(paramsBinding) + ") readonly buffer " +
                         INDIRECT_PARAMS_BLOCK_NAME + " { highp uint mg_indirectWords[]; };\n";
            if (rebaseInstanceId) {
                machinery += String("#define ") + ZERO_BASED_INSTANCE_ID_NAME + " (gl_InstanceID - ((" +
                             BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME + " > 0) ? int(mg_indirectWords[uint(" +
                             BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME + " - 1)]) : 0))\n";
            }
            machinery += String("#define ") + BASE_INSTANCE_LOWERED_NAME + " ((" +
                         BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME + " > 0) ? int(mg_indirectWords[uint(" +
                         BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME + " - 1)]) : " + BASE_INSTANCE_UNIFORM_NAME + ")";
            source.replace(pos, declaration.size(), machinery);
            break;
        }
        return source;
    }

    // ---- gl_ViewportIndex routing emulation, ESSL half ---------------------------------------
    //
    // LowerViewportIndexPass has already turned the BuiltIn ViewportIndex OUTPUT into a plain
    // Private global, so SPIRV-Cross printed `int mg_ViewportIndex;` at file scope and the stage
    // still stores the index the application asked for - it just goes nowhere. The two passes
    // below give it somewhere to go WITHOUT naming a builtin the language does not have: the
    // producing stage's global becomes an ordinary flat varying, and the fragment stage gets a
    // gate that discards every fragment whose primitive routed to a viewport the current replay
    // pass is not drawing. DirectGLES.cpp's ForEachViewportRoutingPass is the other half - it
    // re-issues the draw once per distinct viewport state with the real
    // glViewport/glScissor/glDepthRangef pushed for it and this uniform set to the set of
    // indices that state serves.
    //
    // FLAT is semantics, not performance: GL takes a primitive's viewport index from its
    // PROVOKING VERTEX, which is exactly what flat interpolation delivers, so a primitive whose
    // vertices carry different indices routes the way the spec says with no extra machinery.
    //
    // NO layout(location = N) on either side, deliberately. The two stages are transpiled
    // independently and neither can see the other's location assignment: the producing stage
    // knows its own outputs, the fragment stage only the subset it consumes, and a number derived
    // from either can disagree with the other. Leaving both unqualified hands the assignment to
    // the driver's linker, which then matches them BY NAME - the ordinary GLSL rule, and the only
    // one that needs no cross-stage channel. The cost is one varying slot, which a program
    // already at GL_MAX_VARYING_VECTORS cannot spare.
    constexpr const char* VIEWPORT_INDEX_VARYING_NAME = "mg_ViewportIndex";
    constexpr const char* VIEWPORT_GATED_ENTRY_POINT_NAME = "mg_ViewportGatedMain";
    constexpr const char* ESSL_ENTRY_POINT_SIGNATURE = "void main()";
    static_assert(RenderStateParameters::MAX_VIEWPORTS == 16,
                  "the fragment gate below spells the index clamp as `& 15` and the pass mask as a "
                  "16-bit int; both follow MAX_VIEWPORTS and have to be respelled with it");

    // Producing stage (vertex / tessellation evaluation / geometry - the three GL lets write the
    // builtin). Returns whether the demoted global was found and promoted, which is also the
    // answer to "does this program route viewports at all".
    Bool PromoteViewportIndexGlobalToVarying(String& source) {
        // The same shape PromoteDrawParameterGlobalsToUniforms matches, and for the same reason:
        // SPIRV-Cross prints the demoted global with or without a precision qualifier depending
        // on what the module carried. Only a declaration that starts its own line may be
        // rewritten - `mg_ViewportIndex = gl_InvocationID;` in the body contains the name too and
        // has to be left exactly as it is.
        const String declared = String(VIEWPORT_INDEX_VARYING_NAME) + ";";
        for (const char* declPrefix : {"highp int ", "mediump int ", "lowp int ", "int "}) {
            const String declaration = String(declPrefix) + declared;
            const SizeT pos = source.find(declaration);
            if (pos == String::npos) {
                continue;
            }
            // Column 0 of its own line is what separates the declaration from the tail of any
            // other declaration or expression that ends in the same name.
            if (pos != 0 && source[pos - 1] != '\n') {
                continue;
            }
            source.replace(pos, declaration.size(), String("flat out highp int ") + VIEWPORT_INDEX_VARYING_NAME + ";");
            return true;
        }
        return false;
    }

    // Fragment stage. Returns false when the stage has no entry point to gate onto, which the
    // caller reports: the program still links and still renders, it just renders every index
    // with the first replay pass's state - i.e. it degrades to the pre-emulation behavior
    // rather than to a black screen.
    Bool InjectViewportIndexPassGate(String& source) {
        // Built beside the input and swapped in only on success, so a stage this pass declines
        // reaches the driver exactly as it arrived rather than half-rewritten.
        // A fragment stage that READS gl_ViewportIndex has no ESSL spelling for it either -
        // LowerViewportIndexPass deliberately demotes only OUTPUTS, because a demoted INPUT would
        // answer from an undefined Private global. Now that the routing varying exists and
        // carries the real per-primitive value, that read has somewhere honest to go.
        String gated = ReplaceIdentifier(source, "gl_ViewportIndex", VIEWPORT_INDEX_VARYING_NAME);

        const SizeT entryPos = gated.find(ESSL_ENTRY_POINT_SIGNATURE);
        if (entryPos == String::npos) {
            return false;
        }

        // Declarations go immediately before the entry point rather than after #version: that
        // position is already past every #extension directive (which must precede any other
        // token) and past everything the body can name, so it can invalidate neither.
        //
        // Renaming the entry point rather than splicing a prologue into its body keeps the
        // application's code byte-identical, including an early `return`.
        String preamble = String("flat in highp int ") + VIEWPORT_INDEX_VARYING_NAME + ";\n";
        preamble += String("uniform highp int ") + VIEWPORT_PASS_MASK_UNIFORM_NAME + ";\n";
        preamble += String("void ") + VIEWPORT_GATED_ENTRY_POINT_NAME + "()";
        gated.replace(entryPos, std::strlen(ESSL_ENTRY_POINT_SIGNATURE), preamble);

        // `& 15` clamps the shift operand into range for MAX_VIEWPORTS = 16. GL leaves an index
        // outside [0, MAX_VIEWPORTS) undefined, but an ESSL shift by >= 32 is undefined in a way
        // that can take the whole draw with it, so the emulation picks a defined answer instead.
        //
        // The mask, not an equality test against a pass number: viewport indices whose whole
        // state tuple is identical share ONE replay pass (see BeginViewportRoutingPasses), and
        // the overwhelmingly common case - every index still holding what glViewport broadcast -
        // is then a single pass with every bit set, i.e. a gate that discards nothing and a draw
        // that is issued exactly once.
        //
        // PERFORMANCE NOTE: a fragment shader containing `discard` cannot take the early-Z fast
        // path on a tiler, so a routed draw pays late-Z on top of its N replay passes. Accepted
        // deliberately: this runs only for a program that writes gl_ViewportIndex, and that is
        // why the gate is injected per program rather than into every fragment shader.
        gated += "\n";
        gated += String(ESSL_ENTRY_POINT_SIGNATURE) + "\n";
        gated += "{\n";
        gated += String("    if (((") + VIEWPORT_PASS_MASK_UNIFORM_NAME + " >> (" + VIEWPORT_INDEX_VARYING_NAME +
                 " & 15)) & 1) == 0)\n";
        gated += "    {\n";
        gated += "        discard;\n";
        gated += "    }\n";
        gated += "    else\n";
        gated += "    {\n";
        gated += String("        ") + VIEWPORT_GATED_ENTRY_POINT_NAME + "();\n";
        gated += "    }\n";
        gated += "}\n";
        source = std::move(gated);
        return true;
    }

    Int TextureBackendSampleCount(const MG_State::GLState::ITextureObject* texture) {
        if (!texture || !TextureImpl::IsMultisampleTextureTarget(texture->GetTarget())) return 0;
        const auto target = texture->GetTarget();
        const auto format = texture->GetFormat();
        GLenum glInternal = 0, glFormat = 0, glType = 0;
        TextureImpl::GenerateTextureFormatInfo(format, &glInternal, &glFormat, &glType, target);
        return ClampSamplesToBackendSupport(GetFormatCapabilityTargetIndex(target), format, glFormat,
                                            texture->GetSamples());
    }

} // namespace MobileGL::MG_Backend::DirectGLES
