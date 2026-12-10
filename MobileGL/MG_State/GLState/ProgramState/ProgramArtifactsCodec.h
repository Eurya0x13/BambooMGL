// MobileGL - MobileGL/MG_State/GLState/ProgramState/ProgramArtifactsCodec.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include "ProgramArtifacts.h"

// Encodes the reflection and SPIR-V artifacts without the live glslang program.
namespace MobileGL::MG_State::GLState {

    // Bumped whenever the byte format changes in a way a previous reader would misread. A
    // reader that sees a different word REFUSES; it never tries to guess a layout.
    // 3 since P7 wave 2 package C (OQ-8): LinkArtifacts gained `storageBlocks`, so a v2 reader
    // would run out of bytes in the middle of the stream rather than notice. The schema
    // fingerprint beside the version would catch it on its own - it is derived from the
    // VisitFields tables and therefore moved with the new row - but the version is what a
    // reader checks FIRST and what the refusal names, and CONTRACT-P7 §5.3 asks for the bump
    // explicitly. `wireFingerprint` moves with both, which is expected and is what makes a
    // mixed-version pair refuse at the handshake instead of at the first program.
    // 4: LinkArtifacts gained `vsNumViews` (GL_OVR_multiview), for the same reason.
    inline constexpr Uint32 kProgramArtifactsCodecVersion = 4;
    // Derived from the actual VisitFields order/names, container element schemas and scalar
    // representations. No native container size/offset is included. Also checked in Hello.
    Uint64 ProgramArtifactsSchemaFingerprint();

    // Appends the archive to `out` (which is not cleared, so a caller may frame it). Never
    // fails: everything it walks is owned plain data.
    void EncodeProgramArtifacts(const LinkArtifacts& link, const SpirvArtifacts& spirv, Vector<Uint8>& out);

    // Replaces `link` and `spirv` with what `bytes` describes. Returns false - with both
    // outputs left in a defined, default state - for a truncated stream, a version mismatch, a
    // wire-schema mismatch (native-size echo for local v1), or trailing bytes. `link.program`
    // is always null on return.
    Bool DecodeProgramArtifacts(const Uint8* bytes, SizeT size, LinkArtifacts& link, SpirvArtifacts& spirv);

    // The archive prefixes the artifact bytes with one stage tag per SPIR-V module.
    // A program can link several modules of the same stage.
    struct ProgramArchive {
        LinkArtifacts Link;
        SpirvArtifacts Spirv;
        // ShaderStage, one per Spirv.generatedSpirv entry, at the same index.
        Vector<Uint32> LinkedStages;
    };

    // Bound the decoded stage list before allocating storage.
    inline constexpr SizeT kProgramArchiveMaxStages = 12;

    // Appends the framed archive to `out` (not cleared, so a caller may frame it further).
    // `linkedStages` must be index-aligned with `spirv.generatedSpirv`.
    void EncodeProgramArchive(const LinkArtifacts& link, const SpirvArtifacts& spirv,
                              const Vector<Uint32>& linkedStages, Vector<Uint8>& out);

    // Replaces `out` with what `bytes` describes. Same refusal terms as
    // DecodeProgramArtifacts, plus: a stage count past kProgramArchiveMaxStages, and a stage
    // count that does not match the decoded module count.
    Bool DecodeProgramArchive(const Uint8* bytes, SizeT size, ProgramArchive& out);

    // How many fields a type's VisitFields table actually visits. The codec walks exactly that
    // table, so this is what pins "the codec did not quietly grow an arm of its own" - most of
    // all for LinkArtifacts, whose 58th member is the live TProgram the table omits. It is a
    // runtime count rather than a static_assert because VisitFields needs an INSTANCE and
    // these structs carry strings, vectors and maps: none of them is a constant expression.
    // ProgramArtifactsCodecTest is where it is asserted.
    template <class T>
    inline SizeT ProgramArtifactsVisitedFieldCount() {
        T probe{};
        SizeT count = 0;
        VisitFields(probe, [&count](const char*, auto&) { ++count; });
        return count;
    }
} // namespace MobileGL::MG_State::GLState
