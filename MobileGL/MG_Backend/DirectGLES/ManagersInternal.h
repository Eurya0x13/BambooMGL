// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersInternal.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once
#include "Managers.h"
#include "SubgroupPolicy.h"
// P3a: the handle-shaped resource op table, the applier's records and the reverse channel.
// Both headers are compiled into the library only under push, so they are included here
// under the same condition - a pull build must gain no declaration it cannot link.
// needs only the name - the deleter is captured where the archive is constructed - but the
// program build reads through it, so the one translation unit that does needs the whole type.
#include <MG_State/GLState/ProgramState/ProgramArtifactsCodec.h>

#include "Utils.h"
#include "DirectGLES.h"
#include "BackendObject_DirectGLES.h"
#include <Config.h>
#include <MG_Util/ShaderTranspiler/ShaderCompiler.h>
#include <MG_Util/ShaderTranspiler/TranslationCache.h>

#include <MG_Util/BackendLoaders/OpenGL/Loader.h>
#include <MG_Util/Converters/GLToStr/GLEnumConverter.h>
#include <MG_Util/Converters/MGToGL/DataTypeConverter.h>
#include <MG_Util/Converters/MGToGL/BufferEnumConverter.h>
#include <MG_Util/Converters/GLToMG/TextureEnumConverter.h>
#include <MG_Util/Converters/MGToGL/ProgramEnumConverter.h>
#include <MG_Util/Converters/MGToGL/TextureEnumConverter.h>
#include <MG_Util/Converters/MGToStr/TextureEnumConverter.h>
#include <MG_Util/Converters/MGToStr/FramebufferEnumConverter.h>
#include <MG_State/GLState/TextureState/TextureObjectBuffer.h>
#include <MG_Util/Converters/GLToMG/FramebufferEnumConverter.h>
#include <MG_Util/Converters/MGToGL/FramebufferEnumConverter.h>
#include <MG_State/GLState/FramebufferState/FramebufferObject.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <cstring>
#include <regex>

namespace MobileGL::MG_Backend::DirectGLES {
    constexpr const char* BASE_INSTANCE_UNIFORM_NAME = "mg_BaseInstance";
    constexpr const char* DRAW_ID_UNIFORM_NAME = "mg_DrawID";
    constexpr const char* BASE_VERTEX_UNIFORM_NAME = "mg_BaseVertex";
    constexpr const char* BASE_INSTANCE_WORD_INDEX_UNIFORM_NAME = "mg_BaseInstanceWordIndex";
    constexpr const char* INDIRECT_PARAMS_BLOCK_NAME = "mg_IndirectParams";

    Bool ViewportArrayEmulationEnabled();

    GLenum ResolveBackendMinFilter(const SamplerParameters& samplerParams, Bool avoidMipmapMinFilter);

    String EmulateBaseInstanceInVertexShader(String source, GLenum shaderType);

    String PromoteDrawParameterGlobalsToUniforms(String source, GLenum shaderType);
    constexpr const char* VIEWPORT_PASS_MASK_UNIFORM_NAME = "mg_ViewportPassMask";

    Bool PromoteViewportIndexGlobalToVarying(String& source);

    Bool InjectViewportIndexPassGate(String& source);

    namespace BufferImpl {
        using MG_State::GLState::BackendBufferResource;
        using MG_State::GLState::BufferObject;

        extern Uint g_bufferContextGeneration;

        // --- Persistent-mapped bump rings (see Managers.h) -----------------------
        // Shared machinery behind BOTH the global-UBO ring and the texture
        // unpack-PBO ring: one EXT_buffer_storage persistent|coherent map per ring,
        // monotonic head/tail cursors, and reclamation riding the Present()
        // frame-fence watermark. The two rings differ only in size cap, offset
        // alignment and log label - the reclamation, context-loss and
        // emergency-drain rules are the part that was hard to get right, so they
        // are shared rather than copied.
        constexpr SizeT kUboRingInitialBytes = 4u * 1024u * 1024u;
        constexpr SizeT kUboRingMaxBytes = 64u * 1024u * 1024u;
        constexpr SizeT kUnpackRingInitialBytes = 4u * 1024u * 1024u;
        constexpr SizeT kUnpackRingMaxBytes = 64u * 1024u * 1024u;
        // A PBO-sourced glTexSubImage constrains the offset only to the pixel
        // TYPE's size (GL_INVALID_OPERATION otherwise), and no ES client type is
        // wider than 4 bytes - unlike a UBO bind, which owes the driver
        // GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT. 64 covers every type with room to
        // spare and keeps consecutive staged blocks off each other's cache lines.
        constexpr SizeT kUnpackRingAlignment = 64;
        // glCopyBufferSubData carries no offset-alignment requirement at all; 64
        // keeps staged blocks cache-line separated, same as the unpack ring.
        constexpr SizeT kUploadRingInitialBytes = 4u * 1024u * 1024u;
        constexpr SizeT kUploadRingMaxBytes = 64u * 1024u * 1024u;
        constexpr SizeT kUploadRingAlignment = 64;

        struct PersistentRingStore {
            Uint id = 0;
            Uint8* mappedPtr = nullptr;
            SizeT size = 0;
            // Monotonic linear cursors: `head` counts every byte ever allocated
            // (incl. wrap padding); everything below `tail` is GPU-complete. Ring
            // offset of a linear position is pos % size, so in-flight bytes are
            // head - tail and must stay <= size.
            Uint64 head = 0;
            Uint64 tail = 0;
            Uint32 generation = 0; // bumped on every (re)create/grow; 0 = never valid
            Uint contextGeneration = 0;
            SizeT alignment = 256;
            // A hard storage-creation failure under this context; stop retrying
            // per use (cleared when the context generation moves on).
            Bool creationFailed = false;
        };

        // Grown-away ring stores: deletable only once the GPU finished the last
        // frame that could reference them (same watermark as the buffer pool).
        struct RetiredRingStore {
            Uint id = 0;
            Uint contextGeneration = 0;
            Uint64 retireSerial = 0;
        };

        // Present()-time high-water marks: every byte below headAtPresent was
        // written during frames <= frameSerial, so once frameSerial completes,
        // tail may advance to headAtPresent. FIFO by construction.
        struct RingFrameMark {
            Uint64 frameSerial = 0;
            Uint64 headAtPresent = 0;
        };

        // One ring: its live store, its two reclamation lists, and the immutable
        // knobs that tell it apart from the other one.
        struct PersistentRing {
            PersistentRingStore store;
            Vector<RetiredRingStore> retired;
            Vector<RingFrameMark> frameMarks;
            SizeT initialBytes = 0;
            SizeT maxBytes = 0;
            // 0: take the offset alignment from GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT
            // at store-creation time (the UBO ring's binds require it).
            SizeT fixedAlignment = 0;
            const char* label = "";
        };

        // THE RINGS ARE PER NATIVE CONTEXT. Their slots are reclaimed by frame marks recorded at
        // Present, which say "everything this context wrote before its fence N is done once N is".
        // One process-wide set used to be shared by every session's contexts: a fence from one
        // context retired bytes another context's not-yet-executed copies still had to read
        // (a glTexSubImage from the unpack ring is a deferred GPU read), and the next session's
        // staging overwrote them - its pixels landed, at the wrong offsets, in the first one's
        // textures. With one set per context, a context's bytes wait for that context's own
        // fence. (The buffers themselves are shared objects; only who stages into them is split.)
        // Staging ring for app buffer updates whose destination store may still be
        // referenced by in-flight GPU work. Mali's glBufferSubData resolves that WAR
        // hazard by BLOCKING in the call (osup_sync_object_wait) until every
        // referencing job retires - under Minecraft 26.3's per-frame UBO and
        // chunk-mesh SubData streams that serialized whole frames (~1 fps while
        // chunks stream in). Staging the bytes here and issuing a
        // glCopyBufferSubData instead keeps the hazard on the GPU timeline where it
        // is just job ordering, and the CPU never waits.
        struct RingSet {
            PersistentRing ubo{{}, {}, {}, kUboRingInitialBytes, kUboRingMaxBytes, 0, "Global-UBO ring"};
            PersistentRing unpack{
                {}, {}, {}, kUnpackRingInitialBytes, kUnpackRingMaxBytes, kUnpackRingAlignment, "Texture unpack ring"};
            PersistentRing upload{
                {}, {}, {}, kUploadRingInitialBytes, kUploadRingMaxBytes, kUploadRingAlignment, "Buffer upload ring"};
            RingSet();
            ~RingSet();
            RingSet(const RingSet&) = delete;
            RingSet& operator=(const RingSet&) = delete;
        };

        extern DirectGLES::PerNativeContext<RingSet> g_ringSets;

        namespace {
            Bool CanTouchGLNow() {
                return DirectGLES::IsBackendContextCurrentOnThisThread();
            }
        } // namespace

        // Ring machinery shared with the UBO/unpack rings; defined further down in
        // this same unnamed namespace.
        Bool RingAllocate(PersistentRing& ring, SizeT size, SizeT& outOffset);

        // Push every queued range of `resource` from the shadow into the backend
        // store, without ever letting a driver resolve the WAR hazard against
        // in-flight frames at the WHOLE BUFFER's expense. Three tiers:
        //
        //   1. glMapBufferRange(WRITE | INVALIDATE_RANGE) + memcpy. The entire
        //      mapped range is rewritten from the authoritative shadow, so
        //      declaring its old bytes dead is exact - and it lets the driver
        //      swap fresh pages in for JUST that range. This is the only tier
        //      whose cost scales with the RANGE on this Mali driver: both the
        //      immediate glBufferSubData (pre-queueing) and a staged
        //      glCopyBufferSubData into a busy MUTABLE store ghost the whole
        //      destination with a worker-thread memcpy - Minecraft 26.3 streams
        //      ~1MB section meshes into 128MB arenas about nine times a frame
        //      during a camera pan, and 9 x 128MB of ghosting per frame is
        //      ~380ms, the measured 2-4 fps. (Backing the arenas with immutable
        //      stores also kills the ghost, but eagerly commits every arena's
        //      full extent - +hundreds of MB - which LMK'd the whole device.)
        //   2. The staging ring + glCopyBufferSubData: the copy is ordered on
        //      the GPU timeline, no CPU wait (MOBILEGL_ESPRYT_DISABLE_INVALIDATE_FLUSH
        //      forces this tier as the map path's negative control).
        //   3. Direct glBufferSubData (potentially stalling) when neither the
        //      map entry points nor the ring exist.
        //
        // The ranges are flushed AS QUEUED (VecRange1D::Add already merges
        // near-adjacent ones): bytes, not flush calls, are the cost axis here,
        // and collapsing a scattered flush into its union re-copied nearly whole
        // chunk-mesh arenas every frame.
        // The caller owns syncedChangeSerial; this only drains the queue.
        //
        // ONE body for both arms, and deliberately so: the three-tier decision (whole-buffer
        // orphan map / >= 128 KiB range-invalidating map / staged ring copy) is what the MC
        // 26.3 p99 depends on, and a second copy of it for the handle arm is exactly how a
        // tier silently changes. The arms differ only in where `hostBase` and `frontendSize`
        // come from.
        //
        // R-11'S PARAMETER, AND IT IS A PARAMETER RATHER THAN AN ASSUMPTION (P5 b1).
        // `hostBase` is re-read at every use today precisely because a shadow resize or an
        // adoption moves what an earlier base pointed at. Under split the server may hold
        // no pointer into the client's shadow at all, so the base becomes a SNAPSHOT taken
        // into SEG_STAGE at emission - and a snapshot covers a RANGE, not the store. The
        // two extra arguments say which range `hostBase` is good for; the default is the
        // whole store, which is exactly what a live shadow is, so every caller today is
        // byte-identical. The moment w1 passes a real snapshot extent, tier 1's widening
        // refusal below stops being unreachable and a too-narrow snapshot is named instead
        // of silently clobbering GPU-written bytes with stale ones.
        constexpr SizeT kHostBaseCoversWholeStore = ~static_cast<SizeT>(0);

        void FlushPendingRangesFrom(GLESBufferResource& resource, const Uint8* hostBase, SizeT frontendSize,
                                    SizeT hostBaseFrom = 0, SizeT hostBaseTo = kHostBaseCoversWholeStore);

        void DrainResidentWritesNow(GLESBufferResource& resource);

        void BumpBufferMutationEpoch();

        void BindBufferId(GLenum target, Uint id);

        void BindPixelUnpackBufferId(Uint id);

        void NoteBufferIdDeleted(Uint id);

        Bool CreateRingStorage(PersistentRing& ring, SizeT minBytes);
        Bool RingAllocateSlow(PersistentRing& ring, SizeT size, SizeT& outOffset);

        Bool RingAllocate(PersistentRing& ring, SizeT size, SizeT& outOffset);

        Bool RingAllocateSlow(PersistentRing& ring, SizeT size, SizeT& outOffset);

        Bool UnpackRingAvailable();

        Bool UnpackRingAllocate(SizeT size, SizeT& outOffset);

        // Only use space in the current mapping. Optional uploads can fall back
        // immediately when the ring would have to grow or wait.
        Bool TryAllocateMappedUnpackRing(SizeT size, SizeT& outOffset);

        void* UnpackRingMappedPtr();

        Uint UnpackRingBufferId();

        SizeT UnpackRingMaxBytes();
    } // namespace BufferImpl

    namespace TextureImpl {
        // Sets the backend GL unpack state to MobileGL's upload default for the scope,
        // then restores it. The previous state is read from a shadow instead of via
        // glGetIntegerv - that query forces a driver pipeline sync and, because texture
        // uploads run it per dirty texture per frame, it dominated the DirectGLES draw
        // path. The backend unpack state is set ONLY by MobileGL's own save/restore
        // helpers (this class and, historically, the R32F copy path), all of
        // which restore to the resting default, so the shadow stays accurate; a one-time
        // forced sync pins the backend to that known default up front. Apply() is
        // compare-and-set, so the (now redundant) glPixelStorei calls also usually no-op.
        class ScopedDefaultUnpackState {
        public:
            ScopedDefaultUnpackState() {
                EnsureShadowSynced();
                m_prevAlignment = s_alignment;
                m_prevRowLength = s_rowLength;
                m_prevSkipRows = s_skipRows;
                m_prevSkipPixels = s_skipPixels;
                m_prevImageHeight = s_imageHeight;
                m_prevSkipImages = s_skipImages;
                // Shadow mip data is tightly packed (ProcessTexturePixelsDataUnpack emits
                // width * bpp rows with no padding), so uploads must use UNPACK_ALIGNMENT = 1.
                // Alignment 4 made the driver read e.g. 7-byte R8 rows at an 8-byte stride,
                // shifting every row of a non-multiple-of-4 upload by one pixel.
                Apply(1, 0, 0, 0, 0, 0);
            }

            ~ScopedDefaultUnpackState() {
                Apply(m_prevAlignment, m_prevRowLength, m_prevSkipRows, m_prevSkipPixels, m_prevImageHeight,
                      m_prevSkipImages);
            }

        private:
            static void EnsureShadowSynced() {
                if (s_synced) {
                    return;
                }
                s_synced = true;
                g_GLESFuncs.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
                g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
                g_GLESFuncs.glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
                g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
                s_alignment = 4;
                s_rowLength = 0;
                s_skipRows = 0;
                s_skipPixels = 0;
                s_imageHeight = 0;
                s_skipImages = 0;
            }

            static void Apply(GLint alignment, GLint rowLength, GLint skipRows, GLint skipPixels, GLint imageHeight,
                              GLint skipImages) {
                if (alignment != s_alignment) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
                    s_alignment = alignment;
                }
                if (rowLength != s_rowLength) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
                    s_rowLength = rowLength;
                }
                if (skipRows != s_skipRows) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_ROWS, skipRows);
                    s_skipRows = skipRows;
                }
                if (skipPixels != s_skipPixels) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_PIXELS, skipPixels);
                    s_skipPixels = skipPixels;
                }
                if (imageHeight != s_imageHeight) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, imageHeight);
                    s_imageHeight = imageHeight;
                }
                if (skipImages != s_skipImages) {
                    g_GLESFuncs.glPixelStorei(GL_UNPACK_SKIP_IMAGES, skipImages);
                    s_skipImages = skipImages;
                }
            }

            GLint m_prevAlignment = 4;
            GLint m_prevRowLength = 0;
            GLint m_prevSkipRows = 0;
            GLint m_prevSkipPixels = 0;
            GLint m_prevImageHeight = 0;
            GLint m_prevSkipImages = 0;

            // Shadow of the backend GL unpack state (GL defaults). See class comment.
            static inline Bool s_synced = false;
            static inline GLint s_alignment = 4;
            static inline GLint s_rowLength = 0;
            static inline GLint s_skipRows = 0;
            static inline GLint s_skipPixels = 0;
            static inline GLint s_imageHeight = 0;
            static inline GLint s_skipImages = 0;
        };

        void NoteInPlaceTextureUpload();

        Uint GetWidenableClientComponentCount(TextureInternalFormat format);

        Bool IsIntegerWidenableFormat(TextureInternalFormat format);

        // P5e (tx2): the GL name a log line wants, from whichever side of the arm can answer it.
        extern Array<Array<BackendTextureObject*, (SizeT)TextureTarget::TextureTargetCount>,
                     MG_State::GLState::TextureState::MAX_TEXTURE_IMAGE_UNITS>
            g_boundTexturesCache;

    } // namespace TextureImpl

    namespace ScratchFBOImpl {
        void NoteTextureIdDeleted(Uint textureId);
    } // namespace ScratchFBOImpl
} // namespace MobileGL::MG_Backend::DirectGLES
