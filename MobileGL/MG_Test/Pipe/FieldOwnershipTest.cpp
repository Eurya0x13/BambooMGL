// MobileGL - MobileGL/MG_Test/Pipe/FieldOwnershipTest.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

// TABLE 2 at runtime (CONTRACT-P5.md section 3, BRIEF-P5 R-7, exit gate E4). Package p1.
//
// The generated table is checked two ways here, and they answer different questions:
//
//   the ARITHMETIC cases run in any push build and say the table PARTITIONS the field set -
//   70 rows, four classes, every BARRIER-PULLED row naming the phase that retires it;
//
//   the BEHAVIOR cases run only in a split build and say the table is LOAD-BEARING - that a
//   server verb stamp makes the record-supplied fields readable and withdraws the rest, that a
//   retired pointer/forward reads are unconditionally named Fatal on the server, and that
//   monolith storage remains readable without ever borrowing a server stamp.
//
// E4's negative control is ARecordSuppliedFieldIsReadableAfterAServerStamp: move one field
// from RECORD-SUPPLIED to FATAL in MG_Pipe/FieldOwnership.def and that case goes red by name.
// The generator's own controls are `gen_pipe_field_ownership.py --self-test`.
//
// Links gtest rather than gtest_main and carries its own main(), like PipeInputsTest: the
// abort cases read the Fatal line back out of a log file this process names before anything
// logs.

#include <gtest/gtest.h>
#include <MG_Util/Debug/Log.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "Includes.h"
#include <MG_Pipe/VerbRecordOps.h>
#include <MG_Pipe/MGPipe.h>

#include <Config.h>
#include <MG_Backend/MGPipe/PipeInputs.h>
#include <MG_Impl/Pipe/PipeFill.h>
#include <MG_Pipe/PipeApply.h>
#include <MG_State/GLState/Core.h>
#include <MG_Util/Metrics/PipeStats.h>

#if !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#define MGTEST_HAVE_FORK 1
#else
#include <process.h>
#define MGTEST_HAVE_FORK 0
#endif

using namespace MobileGL;
using namespace MobileGL::MG_Pipe;

namespace {
    std::string g_logPath;

    std::string ReadLog() {
        // BOTH ROLES' LOGS (P6). A death test asserts that the CHILD said something; which
        // role's thread said it is not what these cases are about, and refusals raised on the
        // apply thread are written under the SERVER role by construction.
        return MobileGL::MG_Util::Debug::ReadLogFile(g_logPath.c_str());
    }

    long ProcessId() {
#if defined(_WIN32)
        return static_cast<long>(::_getpid());
#else
        return static_cast<long>(::getpid());
#endif
    }

    using GLContext = MG_State::GLState::GLContext;

    // A live frontend context, restored on the way out so the cases stay independent - the
    // sticky forwards reach for one and the stamp cases must not depend on whether they found
    // it (PipeInputsTest's idiom).
    class FieldOwnershipTest : public ::testing::Test {
    protected:
        void SetUp() override {
            m_previous = MG_State::pGLContext.Take();
            MG_State::pGLContext = MakeUnique<GLContext>();
        }
        void TearDown() override {
            MG_State::pGLContext = Move(m_previous);
        }
        SharedPtr<GLContext> m_previous;
    };

    SizeT Index(MGPipeInputField field) {
        return static_cast<SizeT>(field);
    }

#if MGTEST_HAVE_FORK
    struct ChildResult {
        int Status = -1;
        std::string Log;
    };

    // Runs `body` in a forked child and returns its wait status and log delta. The child must
    // not use gtest assertions; it _exit(0)s when `body` returns, so a body expected to die is
    // asserted dead by the parent rather than assumed dead.
    template <class Body>
    ChildResult RunInChild(Body body) {
        ChildResult result;
        const std::string before = ReadLog();
        std::fflush(nullptr);
        const pid_t pid = ::fork();
        if (pid < 0) return result;
        if (pid == 0) {
            body();
            ::_exit(0);
        }
        int status = 0;
        if (::waitpid(pid, &status, 0) != pid) return result;
        result.Status = status;
        result.Log = ReadLog().substr(before.size());
        return result;
    }

    Bool DiedOfAbort(const ChildResult& r) {
        return WIFSIGNALED(r.Status) && WTERMSIG(r.Status) == SIGABRT;
    }
    Bool ExitedWith(const ChildResult& r, int code) {
        return WIFEXITED(r.Status) && WEXITSTATUS(r.Status) == code;
    }
    std::string DescribeStatus(const ChildResult& r) {
        if (r.Status < 0) return "fork/waitpid failed";
        if (WIFEXITED(r.Status)) return "exited " + std::to_string(WEXITSTATUS(r.Status));
        if (WIFSIGNALED(r.Status)) return "signal " + std::to_string(WTERMSIG(r.Status));
        return "status " + std::to_string(r.Status);
    }
#endif // MGTEST_HAVE_FORK
} // namespace

// ---------------------------------------------------------------------------------------
// The arithmetic: the table partitions the field set. Runs in push, verify and split.
// ---------------------------------------------------------------------------------------

TEST_F(FieldOwnershipTest, EveryFieldAndForwardIsInExactlyOneClass) {
    for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
        EXPECT_NE(kMGPipeFieldOwnership[i], MGPipeFieldOwnership::kUnclassified)
            << kMGPipeInputFieldNames[i] << " is in none of the four ownership classes";
    }
    for (SizeT i = 0; i < kMGPipeFieldOwnershipForwardCount; ++i) {
        EXPECT_NE(kMGPipeFieldOwnershipForward[i], MGPipeFieldOwnership::kUnclassified)
            << "sticky forward " << i << " is in none of the four ownership classes";
    }
    EXPECT_EQ(kMGPipeFieldOwnershipRowCount, SizeT{70});
}

TEST_F(FieldOwnershipTest, TheClassSizesPartitionTheFieldSet) {
    SizeT counted[5] = {};
    for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
        ++counted[static_cast<SizeT>(kMGPipeFieldOwnership[i])];
    }
    EXPECT_EQ(counted[static_cast<SizeT>(MGPipeFieldOwnership::kRecordSupplied)], kMGPipeRecordSuppliedFieldCount);
    EXPECT_EQ(counted[static_cast<SizeT>(MGPipeFieldOwnership::kApplierDerived)], kMGPipeApplierDerivedFieldCount);
    EXPECT_EQ(counted[static_cast<SizeT>(MGPipeFieldOwnership::kBarrierPulled)], kMGPipeBarrierPulledFieldCount);
    EXPECT_EQ(counted[static_cast<SizeT>(MGPipeFieldOwnership::kFatal)], kMGPipeFatalFieldCount);
    // The census's own arithmetic (scout-unmigrated-census section 2.1), updated by P5c rv
    // (CONTRACT-P5C.md §5.3): rv moved the NINE value-class rows to RECORD-SUPPLIED through
    // set_context_values / the amended set_vertex_attrib_defaults and the three texture
    // shutters to APPLIER-DERIVED, so 22 of the 63 fields are served by NO pushed record -
    // 15 BARRIER-PULLED (the object class: nine non-sticky rows plus six of the seven sticky
    // forwards), four APPLIER-DERIVED and three FATAL - and 41 are.
    EXPECT_EQ(kMGPipeRecordSuppliedFieldCount, SizeT{41});
    EXPECT_EQ(kMGPipeApplierDerivedFieldCount + kMGPipeBarrierPulledFieldCount + kMGPipeFatalFieldCount, SizeT{22});
}

TEST_F(FieldOwnershipTest, EveryBarrierPulledRowNamesTheRetiringPhase) {
    SizeT pulled = 0;
    for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
        const Bool isPulled = kMGPipeFieldOwnership[i] == MGPipeFieldOwnership::kBarrierPulled;
        const Bool named = std::string(kMGPipeFieldRetiringPhase[i]) != "-";
        EXPECT_EQ(isPulled, named) << kMGPipeInputFieldNames[i]
                                   << ": only a BARRIER-PULLED row has a retiring phase, and it must have one";
        pulled += isPulled ? 1 : 0;
    }
    EXPECT_EQ(pulled, kMGPipeBarrierPulledFieldCount);
    EXPECT_EQ(pulled, SizeT{0}) << "P5f exit forbids reintroducing a residual pull";
}

// P5f terminal contract; the historical registration name is retained for G14.
TEST_F(FieldOwnershipTest, TheReducedPathsUnmigratedFieldsAreAllAccountedFor) {
    // Historical name retained for G14. These are retired legacy getters, not records.
    const MGPipeInputField retired[] = {
        MGPipeInputField::GetBoundVertexArray,
        MGPipeInputField::GetBufferBindingSlot,
        MGPipeInputField::GetBufferBindingPoint,
        MGPipeInputField::GetFramebufferBindingSlot,
        MGPipeInputField::GetImageTextureBinding,
        MGPipeInputField::GetTextureUnitObject,
        MGPipeInputField::GetProgramForDraw,
        MGPipeInputField::GetProgramForDispatch,
        MGPipeInputField::GetTransformFeedbackProgram,
        MGPipeInputField::GetProgramObject,
        MGPipeInputField::GetTextureObject,
        MGPipeInputField::ValidateProgramName,
        MGPipeInputField::RecordError,
    };
    for (const auto field : retired)
        EXPECT_EQ(MGPipeFieldOwnershipOf(field), MGPipeFieldOwnership::kFatal)
            << kMGPipeInputFieldNames[Index(field)] << " revived a client-memory accessor";
    EXPECT_EQ(kMGPipeBarrierPulledFieldCount, SizeT{0});
    EXPECT_EQ(kMGPipeAdmittedPullPairCount, SizeT{0});
    EXPECT_EQ(MGPipeFieldOwnershipOf(MGPipeInputField::GetPixelStoreParameters, 0),
              MGPipeFieldOwnership::kApplierDerived);
    EXPECT_EQ(MGPipeFieldOwnershipOf(MGPipeInputField::GetPixelStoreParameters, 1), MGPipeFieldOwnership::kFatal);
    for (const auto field : {MGPipeInputField::GetBufferBindingPointCount,
                             MGPipeInputField::HasOpenTransformFeedbackSpan, MGPipeInputField::GetTextureBindGeneration,
                             MGPipeInputField::GetSamplingResolutionGeneration, MGPipeInputField::GetTextureContextId})
        EXPECT_EQ(MGPipeFieldOwnershipOf(field), MGPipeFieldOwnership::kApplierDerived);
    for (const auto field :
         {MGPipeInputField::GetActiveTextureUnit, MGPipeInputField::GetMaxTouchedTextureUnit,
          MGPipeInputField::GetTouchedBufferBindingPointCount, MGPipeInputField::IsTransformFeedbackActive,
          MGPipeInputField::IsTransformFeedbackPaused, MGPipeInputField::GetTransformFeedbackGeneration,
          MGPipeInputField::GetBoundTransformFeedbackLifetimeId, MGPipeInputField::GetTransformFeedbackCapturedVertices,
          MGPipeInputField::GetCurrentVertexAttribute})
        EXPECT_EQ(MGPipeFieldOwnershipOf(field), MGPipeFieldOwnership::kRecordSupplied);
}

TEST_F(FieldOwnershipTest, TheSevenStickyForwardsAgreeWithTheirFieldRows) {
    ASSERT_EQ(kMGPipeFieldOwnershipForwardCount, kMGPipeInputStickyFieldCount);
    for (SizeT i = 0; i < kMGPipeFieldOwnershipForwardCount; ++i) {
        const MGPipeInputField field = kMGPipeFieldOwnershipForwardField[i];
        EXPECT_TRUE(kMGPipeInputFieldSticky[Index(field)])
            << kMGPipeInputFieldNames[Index(field)] << " has a forward row but is not sticky";
        EXPECT_EQ(kMGPipeFieldOwnershipForward[i], MGPipeFieldOwnershipOf(field));
        EXPECT_STRNE(kMGPipeFieldOwnershipForwardMechanism[i], "");
    }
}

// P15: the verb -> record table (MG_Pipe/VerbRecordOps.h) is the client's whole barrier
// answer, so every row has to agree with what the server will do with the record: the server
// stamps the op as MGPipeVerbForOp(op), and that verb must be of the SAME fill class as the
// verb that published it - otherwise an unbarriered record would be applied under another class's
// field mask. A row whose op is not a stamp point at all would apply under the previous verb's
// serial. (Completeness - one row per verb - is a static_assert in the header.)
TEST_F(FieldOwnershipTest, EveryVerbsRecordOpIsStampedAsAVerbOfTheSameFillClass) {
    Uint32 noRecord = 0;
    for (SizeT i = 0; i < static_cast<SizeT>(MGPipeVerb::kVerbCount); ++i) {
        const auto verb = static_cast<MGPipeVerb>(i);
        const MGPipeOp op = MGPipeRecordOpForVerb(verb);
        if (op == kMGPipeNoRecord) {
            ++noRecord;
            continue;
        }
        const MGPipeVerb stamped = MGPipeVerbForOp(op);
        ASSERT_NE(stamped, MGPipeVerb::kVerbCount) << kMGPipeVerbNames[i] << ": its record op stamps no verb";
        EXPECT_EQ(kMGPipeVerbClass[static_cast<SizeT>(stamped)], kMGPipeVerbClass[i])
            << kMGPipeVerbNames[i] << " publishes a record stamped as "
            << kMGPipeVerbNames[static_cast<SizeT>(stamped)];
    }
    // GetIntegeri_v and IsTimerQuerySupported, answered from the caps mirror.
    EXPECT_EQ(noRecord, 2u);
    EXPECT_EQ(MGPipeRecordOpForVerb(MGPipeVerb::BlitNamedFramebuffer), MGPipeOp::Blit);
    EXPECT_EQ(MGPipeRecordOpForVerb(MGPipeVerb::DrawElements), MGPipeOp::DrawVbo);
    EXPECT_EQ(MGPipeRecordOpForVerb(MGPipeVerb::ClearBufferfv), MGPipeOp::Clear);
}

// Pin every boundary's representative verb, the complete count, and the three
// verb-shaped calls that are exempt by name.
TEST_F(FieldOwnershipTest, VerbBoundaryOpsCoverEveryVerbShapedCall) {
    // CONTRACT §7 class B minus Present - the only four that can arrive in P5.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::Clear), MGPipeVerb::Clear);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::DrawVbo), MGPipeVerb::DrawArrays);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::ReadPixels), MGPipeVerb::ReadPixels);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::Blit), MGPipeVerb::BlitFramebuffer);
    // Class C today, mapped anyway: an OMITTED stamp row is silent, because the record would
    // apply under the previous verb's serial, mask and name.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::LaunchGrid), MGPipeVerb::DispatchCompute);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::MemoryBarrier), MGPipeVerb::MemoryBarrier);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::BeginStreamOutput), MGPipeVerb::BeginTransformFeedback);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::EndStreamOutput), MGPipeVerb::EndTransformFeedback);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::PauseStreamOutput), MGPipeVerb::PauseTransformFeedback);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::ResumeStreamOutput), MGPipeVerb::ResumeTransformFeedback);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::GenerateMipmap), MGPipeVerb::GenerateMipmap);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::GetTextureImage), MGPipeVerb::GetTextureImage);
    // P5b: the renamed boundary the file left to "the phase that
    // emits it" - resource_copy_region is glCopyImageSubData only - and the five appended verbs,
    // each stamped as the GLFunctionsTable verb it reproduces. copy_framebuffer_to_texture also
    // carries glCopyTexSubImage2D and stamps CopyTexImage2D for both: one kBlitOrCopy mask.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::ResourceCopyRegion), MGPipeVerb::CopyImageSubData);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::BindShaderImage), MGPipeVerb::BindImageTexture);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::PatchParameter), MGPipeVerb::PatchParameteri);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::BindStreamOutput), MGPipeVerb::BindTransformFeedback);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::SetStorageBlockBinding), MGPipeVerb::ShaderStorageBlockBinding);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::CopyFramebufferToTexture), MGPipeVerb::CopyTexImage2D);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::FenceCreate), MGPipeVerb::FenceSync);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::FenceStatus), MGPipeVerb::GetSyncStatus);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::FenceWait), MGPipeVerb::ClientWaitSync);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::FenceDestroy), MGPipeVerb::DeleteSync);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::FenceWaitServer), MGPipeVerb::WaitSync);
    // The query target travels in MGPQueryDesc::Kind. Begin/end share the
    // kQuery class across timer, occlusion and primitive queries, with the
    // primitive-query verb as the canonical stamp for the shared wire opcode.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryCreate), MGPipeVerb::BeginXfbPrimitivesQuery);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryBegin), MGPipeVerb::BeginXfbPrimitivesQuery);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryEnd), MGPipeVerb::EndXfbPrimitivesQuery);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryAvailable), MGPipeVerb::IsQueryResultAvailable);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryResult), MGPipeVerb::GetQueryResult64);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryDestroy), MGPipeVerb::DeleteBackendQuery);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryCounter), MGPipeVerb::QueryCounterTimestamp);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::QueryTimestamp), MGPipeVerb::GetGpuTimestampNs);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::DeleteStreamOutput), MGPipeVerb::DeleteTransformFeedback);
    // P9: the pack-buffer halves stamp as the verbs they reproduce.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::ReadPixelsToBuffer), MGPipeVerb::ReadPixels);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::GetTextureImageToBuffer), MGPipeVerb::GetTextureImage);
    EXPECT_EQ(kMGPipeVerbBoundaryOpCount, SizeT{34});
    EXPECT_EQ(kMGPipeVerbBoundaryExemptCount, SizeT{3});

    // Present is class B (it is emitted in P5) and is STILL not a verb boundary:
    // Present and SetSwapInterval go through BackendObject virtuals and read no frontend state,
    // so FillPoints.def's MGP_FILL_VERB_LIST has no row for them. Stamping there would retire the
    // previous verb's answers with nothing to put in their place.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::Present), MGPipeVerb::kVerbCount);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::SetSwapInterval), MGPipeVerb::kVerbCount);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::Flush), MGPipeVerb::kVerbCount);
    // ... and a record that is part of a verb rather than a boundary of one.
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::SetDynamicState), MGPipeVerb::kVerbCount);
    EXPECT_EQ(MGPipeVerbForOp(MGPipeOp::GetCaps), MGPipeVerb::kVerbCount);
}

// P5f terminal contract; the historical registration name is retained for G14.
TEST_F(FieldOwnershipTest, TheAdmittedPullTableIsID84sDerivationAndNotAList) {
    // P5f retires every production debt row. Generator self-tests retain synthetic
    // debt fixtures to exercise all historical admission disjuncts independently.
    EXPECT_EQ(kMGPipeBarrierPulledFieldCount, SizeT{0});
    EXPECT_EQ(kMGPipeAdmittedPullPairCount, SizeT{0});
    for (SizeT v = 0; v < kMGPipeVerbCount; ++v)
        for (SizeT f = 0; f < kMGPipeInputFieldCount; ++f)
            EXPECT_FALSE(MGPipeBarrierPullAdmitted(static_cast<MGPipeInputField>(f), static_cast<MGPipeVerb>(v)))
                << kMGPipeInputFieldNames[f] << "@" << kMGPipeVerbNames[v];
    EXPECT_FALSE(MGPipeBarrierPullAdmitted(MGPipeInputField::GetFramebufferBindingSlot, MGPipeVerb::kVerbCount));
}

// ---------------------------------------------------------------------------------------
// The behavior: the table is load-bearing. Split builds only - it is the server verb stamp
// that arms all of it, and nothing in a monolith lane stamps.
// ---------------------------------------------------------------------------------------

// P5d round 3 (package C): THE RESIDUAL FILL's SUPPLIED-SET MEMO, and the one thing about it
// that can be wrong. The predicate is the same expression step 4 used to spell once per field
// per verb, so the change carries no new verdict - what it carries is a KEY, and a key that
// misses one of its inputs answers the PREVIOUS environment's question at the new one. In the
// direction that loses that means the fill SKIPS a field no call supplied - and that is SILENT,
// not an abort: the walk stamps FilledGen from the verb serial whether or not it copied, so the
// field reads FRESH with the previous verb's value and the draw goes out with a stale binding
// slot. Poison catches an UNSTAMPED read; it cannot catch a stamped-but-uncopied one. That is
// exactly why this case exists - there is no second line of defense behind it.
//
// So each input is moved on its own with the answer read back in between, and in an order where
// a memo that ignored that input would have to return the stale answer rather than the right one
// by luck. This case lives outside the split-only block because the memo is in the push build
// too (PipeFill.cpp is compiled at MOBILEGL_PIPE_PUSH), and the fields it names are the same
// three in both.
//
// THE FOURTH KEY INPUT - the P4a consumer signal - GETS STEP 4 AND A DIFFERENT SHAPE, because
// it cannot move an answer today and no honest case can pretend otherwise: every field whose
// emitter belongs to a P4a family is also a field the applier cannot supply whole (its storage
// is a frontend pointer), so that conjunct is DOMINATED and the mask is identical either way.
// Step 4 moves the signal for real and pins the domination instead, so that the day a P4a row
// gains a twin the case goes red and says what to write - the same day PipeFill.cpp's
// NoP4aFamilyFieldIsWhollySupplied() static_assert fires.
TEST_F(FieldOwnershipTest, TheResidualFillsSuppliedMemoReKeysOnEveryInputThatMovesAnAnswer) {
    constexpr Uint64 kNoSubsystems = 0;
    constexpr Uint64 kEverySubsystem = ~Uint64{0};

    // 1. THE PUSH MASK. create_render_state carries GetRenderStateParameters whole and the
    //    applier writes it without deriving, so at a mask that carries the render-state bit the
    //    fill skips it - and at 0, which is what a unit lane runs at (Features.PipePush defaults
    //    to 0), nothing is emitted and every field is pulled.
    EXPECT_FALSE(
        MGPipeResidualFillSuppliesField(MGPipeInputField::GetRenderStateParameters, kNoSubsystems, true, false));
    EXPECT_TRUE(
        MGPipeResidualFillSuppliesField(MGPipeInputField::GetRenderStateParameters, kEverySubsystem, true, false));
    EXPECT_FALSE(
        MGPipeResidualFillSuppliesField(MGPipeInputField::GetRenderStateParameters, kNoSubsystems, true, false))
        << "the memo answered the previous mask: MOBILEGL_PIPE_PUSH is not in its key, and a "
           "per-subsystem A/B would then fill from the wrong subsystem set";

    // 2. THE DERIVATION LATCH. GetViewport reaches PipeInputs only through
    //    MGPipeDeriveRenderStateFields, so a build whose derivation is a stub must keep PULLING
    //    it - skipping it there leaves the mirror unwritten and the backend reading a default.
    EXPECT_TRUE(MGPipeResidualFillSuppliesField(MGPipeInputField::GetViewport, kEverySubsystem, true, false));
    EXPECT_FALSE(MGPipeResidualFillSuppliesField(MGPipeInputField::GetViewport, kEverySubsystem, false, false))
        << "the memo answered the previous latch: ApplierDerivesRenderStateFields is not in its key";

    // 3. P5c rv's WIRE GATE (CONTRACT-P5C.md §5.3). set_context_values has no producer without a
    //    live wire, so its eight value-class fields keep being pulled under monolith - G1's
    //    byte-for-byte rule - and are skipped only when the record really crosses.
    EXPECT_FALSE(MGPipeResidualFillSuppliesField(MGPipeInputField::GetActiveTextureUnit, kEverySubsystem, true, false));
    EXPECT_TRUE(MGPipeResidualFillSuppliesField(MGPipeInputField::GetActiveTextureUnit, kEverySubsystem, true, true))
        << "the memo answered the previous wire state: contextValuesWireLive is not in its key, "
           "and the emission's half of the gate and the fill's half would then disagree";

    // 4. THE P4a CONSUMER SIGNAL, which is in the key and is DOMINATED, so this step pins the
    //    domination rather than pretending to move an answer. Under monolith the signal IS "did
    //    a backend register the resource op table" (P4aFamilyHasItsConsumer, PipeFill.cpp), and
    //    MG_Config::Transport is a constexpr Monolith in every lane but a split one - so the
    //    signal really moves here, at a mask that carries all four P4a bits, which is the only
    //    mask at which the fill reads it at all.
    {
        const MGPipeResourceOps* const savedOps = MGPipeGetResourceOps();
        MGPipeResourceOps ops{};
        MGPipeFieldMask withConsumer{};
        MGPipeFieldMask withoutConsumer{};

        // An EMPTY table is enough: the predicate only asks whether ONE IS REGISTERED, which is
        // how MG_Test/Pipe arms this subsystem everywhere else.
        MGPipeSetResourceOps(&ops);
        ASSERT_NE(MGPipeGetResourceOps(), nullptr)
            << "the fixture did not move the signal it names, so this step observes nothing";
        for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
            if (MGPipeResidualFillSuppliesField(static_cast<MGPipeInputField>(i), kEverySubsystem, true, true)) {
                withConsumer.Words[i / 64] |= (Uint64{1} << (i % 64));
            }
        }

        MGPipeSetResourceOps(nullptr);
        ASSERT_EQ(MGPipeGetResourceOps(), nullptr);
        for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
            if (MGPipeResidualFillSuppliesField(static_cast<MGPipeInputField>(i), kEverySubsystem, true, true)) {
                withoutConsumer.Words[i / 64] |= (Uint64{1} << (i % 64));
            }
        }
        MGPipeSetResourceOps(savedOps);

        // THE NAMED ROW, both ways: GetFramebufferBindingSlot is emitted by set_framebuffer_state
        // and so rides the framebuffer family's consumer gate - and is pulled regardless, because
        // its storage is a BindingSlot<FramebufferObject> no payload can carry.
        EXPECT_FALSE(MGPipeFieldMaskHas(withConsumer, MGPipeInputField::GetFramebufferBindingSlot));
        EXPECT_FALSE(MGPipeFieldMaskHas(withoutConsumer, MGPipeInputField::GetFramebufferBindingSlot));

        for (SizeT i = 0; i < kMGPipeInputFieldCount; ++i) {
            const auto field = static_cast<MGPipeInputField>(i);
            EXPECT_EQ(MGPipeFieldMaskHas(withConsumer, field), MGPipeFieldMaskHas(withoutConsumer, field))
                << kMGPipeInputFieldNames[i]
                << "'s supplied answer moved with the P4a consumer signal. That is CORRECT "
                   "behavior and this assertion is a trip wire, not a defect report: the "
                   "conjunct stopped being dominated, so the memo's fourth key input is now "
                   "observable and needs the move-it-and-read-it-back pair steps 1-3 give the "
                   "other three - under split through CapsMirrorInstance().Adopt() with and "
                   "without kMGPipeSubsystemResources in the CallMask, as "
                   "SanityTest.ACapsMaskWithoutTheResourceFamilyEmitsNothingAndCountsTheRefusal "
                   "already does. Rewrite this step into that pair; PipeFill.cpp's "
                   "NoP4aFamilyFieldIsWhollySupplied() static_assert fires on the same change";
        }
    }
}


int main(int argc, char** argv) {
    // Before anything logs: MG_Util::Debug::InitFile() reads the variable once, on the first
    // write, and caches the FILE*. PipeInputsTest's idiom, and for its reason - the abort cases
    // read their Fatal line back out of this file.
    namespace fs = std::filesystem;
    const fs::path path =
        fs::temp_directory_path() / ("mobilegl-fieldownership-test-" + std::to_string(ProcessId()) + ".log");
    std::error_code ec;
    fs::remove(path, ec);
    g_logPath = path.string();
#if defined(_WIN32)
    _putenv_s("MOBILEGL_LOG_FILE_PATH", g_logPath.c_str());
#else
    setenv("MOBILEGL_LOG_FILE_PATH", g_logPath.c_str(), 1);
#endif
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    fs::remove(path, ec);
    return rc;
}
