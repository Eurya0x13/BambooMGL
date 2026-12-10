// MobileGL - MobileGL/MG_Backend/DirectGLES/PackedTextureUploader.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "PackedTextureUploader.h"
#include "ManagersInternal.h"

#include <deque>

namespace MobileGL::MG_Backend::DirectGLES {
    namespace TextureImpl {
        namespace {
            constexpr SizeT kPackedBufferBytes = 512u * 512u * 4u;
            constexpr GLbitfield kPersistentMap = 0x0040;

            Bool PersistentPackedMappingSupported() {
                return !g_GLESCapabilities.GLESRendererString.starts_with("Adreno") &&
                       g_GLESCapabilities.SupportsPersistentMapping && g_GLESFuncs.glBufferStorageEXT &&
                       g_GLESFuncs.glFlushMappedBufferRange;
            }

            SizeT TransferAlignment(SizeT texelBytes) {
                const auto& renderer = g_GLESCapabilities.GLESRendererString;
                if (renderer.starts_with("Adreno (TM) 3")) return 128;
                if (renderer.starts_with("Adreno")) return 64 * texelBytes;
                return 4;
            }

            SizeT AlignTransfer(SizeT bytes, SizeT alignment) {
                return (bytes + alignment - 1) & ~(alignment - 1);
            }
        } // namespace

        struct PackedUploadBufferPool {
            using Buffer = PackedTextureUploader::Buffer;
            using Lease = PackedTextureUploader::Lease;
            struct Pending {
                GLsync fence;
                Vector<Buffer> buffers;
            };

            std::mutex mutex;
            Vector<Buffer> available;
            Vector<GLuint> orphaned;
            std::deque<Pending> waiting;
            Bool persistentAllocationFailed = false;

            static void Delete(Buffer buffer) { g_GLESFuncs.glDeleteBuffers(1, &buffer.id); }

            void Orphan(Buffer buffer) {
                BufferImpl::BindPixelUnpackBufferId(buffer.id);
                g_GLESFuncs.glBufferData(GL_PIXEL_UNPACK_BUFFER, 0, nullptr, GL_STREAM_DRAW);
                BufferImpl::BindPixelUnpackBufferId(0);
                if (g_GLESFuncs.glGetError() == GL_NO_ERROR) {
                    orphaned.push_back(buffer.id);
                } else {
                    Delete(buffer);
                }
            }

            void Poll() {
                for (auto it = waiting.begin(); it != waiting.end();) {
                    const GLenum status = g_GLESFuncs.glClientWaitSync(it->fence, 0, 0);
                    if (status == GL_TIMEOUT_EXPIRED) {
                        ++it;
                        continue;
                    }
                    if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED) {
                        available.insert(available.end(), it->buffers.begin(), it->buffers.end());
                    } else {
                        for (const auto& buffer : it->buffers)
                            Delete(buffer);
                        g_GLESFuncs.glGetError();
                    }
                    g_GLESFuncs.glDeleteSync(it->fence);
                    it = waiting.erase(it);
                }
            }

            Lease Acquire(SizeT minBytes) {
                const SizeT capacity = std::max(kPackedBufferBytes, minBytes);
                if (capacity == kPackedBufferBytes && !persistentAllocationFailed &&
                    PersistentPackedMappingSupported()) {
                    auto lease = TryAcquire(capacity, true);
                    if (lease.mapping) return lease;
                    persistentAllocationFailed = true;
                }
                return TryAcquire(capacity, false);
            }

            Lease TryAcquire(SizeT capacity, Bool persistent) {
                const Bool reuse = capacity == kPackedBufferBytes;
                const auto found = std::find_if(available.begin(), available.end(), [=](const auto& buffer) {
                    return reuse && (buffer.permanentMapping != nullptr) == persistent;
                });

                Buffer buffer;
                Uint8* mapping = nullptr;
                if (found != available.end()) {
                    buffer = *found;
                    *found = available.back();
                    available.pop_back();
                    mapping = buffer.permanentMapping;
                    if (!mapping) {
                        BufferImpl::BindPixelUnpackBufferId(buffer.id);
                        mapping = static_cast<Uint8*>(g_GLESFuncs.glMapBufferRange(
                            GL_PIXEL_UNPACK_BUFFER, 0, capacity, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
                    }
                } else {
                    if (orphaned.empty()) {
                        g_GLESFuncs.glGenBuffers(1, &buffer.id);
                    } else {
                        buffer.id = orphaned.back();
                        orphaned.pop_back();
                    }
                    if (buffer.id == 0) {
                        g_GLESFuncs.glGetError();
                        return {};
                    }
                    buffer.size = capacity;
                    BufferImpl::BindPixelUnpackBufferId(buffer.id);
                    if (persistent) {
                        g_GLESFuncs.glBufferStorageEXT(GL_PIXEL_UNPACK_BUFFER, capacity, nullptr,
                                                       GL_MAP_WRITE_BIT | kPersistentMap);
                    } else {
                        g_GLESFuncs.glBufferData(GL_PIXEL_UNPACK_BUFFER, capacity, nullptr, GL_STREAM_DRAW);
                    }
                    const GLbitfield flags =
                        persistent ? GL_MAP_WRITE_BIT | kPersistentMap | GL_MAP_FLUSH_EXPLICIT_BIT : GL_MAP_WRITE_BIT;
                    mapping =
                        static_cast<Uint8*>(g_GLESFuncs.glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, capacity, flags));
                    if (persistent) buffer.permanentMapping = mapping;
                }
                BufferImpl::BindPixelUnpackBufferId(0);
                const auto error = g_GLESFuncs.glGetError();
                if (mapping == nullptr || error != GL_NO_ERROR) {
                    Delete(buffer);
                    DrainDriverErrors("Packed upload buffer allocation");
                    return {};
                }
                return {buffer, mapping, 0, !persistent, false, {}};
            }

            void Release(Vector<Lease>& leases) {
                Vector<Buffer> submitted;
                for (auto& lease : leases) {
                    if (lease.buffer.id == 0) continue;
                    if (lease.transientMapped) {
                        BufferImpl::BindPixelUnpackBufferId(lease.buffer.id);
                        const Bool valid = g_GLESFuncs.glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
                        BufferImpl::BindPixelUnpackBufferId(0);
                        if (!valid) {
                            Delete(lease.buffer);
                            continue;
                        }
                    }
                    if (lease.buffer.size != kPackedBufferBytes) {
                        Orphan(lease.buffer);
                    } else if (lease.submitted) {
                        submitted.push_back(lease.buffer);
                    } else {
                        available.push_back(lease.buffer);
                    }
                }
                if (submitted.empty()) return;
                const GLsync fence = g_GLESFuncs.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                if (fence != nullptr) {
                    waiting.push_back({fence, std::move(submitted)});
                } else {
                    for (const auto& buffer : submitted)
                        Delete(buffer);
                    g_GLESFuncs.glGetError();
                }
            }
        };

        Bool PackedUnpackBuffersEnabled() {
            return !MG_Config::Features.EsprytDisableUnpackRing &&
                   !g_GLESCapabilities.GLESRendererString.starts_with("Software WebRender") &&
                   g_GLESFuncs.glGenBuffers && g_GLESFuncs.glDeleteBuffers && g_GLESFuncs.glBufferData &&
                   g_GLESFuncs.glMapBufferRange && g_GLESFuncs.glUnmapBuffer && g_GLESFuncs.glFenceSync &&
                   g_GLESFuncs.glClientWaitSync && g_GLESFuncs.glDeleteSync;
        }

        PackedTextureUploader::PackedTextureUploader(GLuint originalBinding, Bool usePbo)
            : m_originalBinding(originalBinding), m_boundTexture(originalBinding) {
            if (!usePbo) return;
            m_owner = ActiveNativeContext().Objects;
            if (!m_owner) return;
            auto& pool = m_owner->GetPackedUploadBufferPool();
            m_lock = std::unique_lock(pool.mutex, std::try_to_lock);
            if (!m_lock.owns_lock()) return;
            m_pool = &pool;
            m_pool->Poll();
        }

        PackedTextureUploader::~PackedTextureUploader() {
            if (m_clientUploadsUnchecked) DrainDriverErrors("abandoned packed client uploads");
            if (m_pool) m_pool->Release(m_leases);
            BindTexture(m_originalBinding);
        }

        void PackedTextureUploader::BindTexture(GLuint texture) {
            if (m_boundTexture == texture) return;
            g_GLESFuncs.glBindTexture(GL_TEXTURE_2D, texture);
            m_boundTexture = texture;
        }

        PackedTextureUploader::Staging PackedTextureUploader::Stage(const Image& image) {
            if (!m_pool || m_stagingFailed) return {};
            const SizeT alignment = TransferAlignment(image.format.texelBytes);
            const SizeT stride = AlignTransfer(image.width * image.format.texelBytes, alignment);
            if (stride > std::numeric_limits<GLsizeiptr>::max() / static_cast<SizeT>(image.height)) return {};
            const SizeT bytes = stride * image.height;
            const auto position = std::find_if(m_leases.begin(), m_leases.end(), [=](const auto& lease) {
                return bytes <= lease.buffer.size && AlignTransfer(lease.used, alignment) <= lease.buffer.size - bytes;
            });
            const SizeT index = std::distance(m_leases.begin(), position);
            if (position == m_leases.end()) {
                auto lease = m_pool->Acquire(bytes);
                if (!lease.mapping) {
                    m_stagingFailed = true;
                    return {};
                }
                m_leases.push_back(std::move(lease));
            }
            auto& lease = m_leases[index];
            const SizeT offset = AlignTransfer(lease.used, alignment);
            lease.used = offset + bytes;
            return {lease.mapping + offset, stride, index, offset};
        }

        Bool PackedTextureUploader::Queue(const Image& image, const Staging& staging) {
            auto& lease = m_leases[staging.bufferIndex];
            lease.chunks.push_back({image, staging.offset, staging.stride});
            return lease.used < lease.buffer.size || FlushLease(lease);
        }

        void PackedTextureUploader::Issue(const Image& image, const void* pixels, SizeT stride) {
            BindTexture(image.texture);
            const auto rowLength = static_cast<GLint>(stride / image.format.texelBytes);
            if (rowLength != image.width) g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
            g_GLESFuncs.glTexSubImage2D(GL_TEXTURE_2D, image.level, image.x, image.y, image.width, image.height,
                                        image.format.externalFormat, image.format.pixelType, pixels);
            if (rowLength != image.width) g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            if (MG_Util::PipeStats::Enabled()) {
                MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageTexture,
                                             static_cast<SizeT>(image.width) * image.height * image.format.texelBytes);
            }
        }

        Bool PackedTextureUploader::UploadClient(const Image& image, const void* pixels, SizeT stride) {
            BufferImpl::BindPixelUnpackBufferId(0);
            Issue(image, pixels, stride);
            if (g_GLESCapabilities.IsMaliGRenderer && !m_pool) {
                m_clientUploadsUnchecked = true;
                return true;
            }
            return g_GLESFuncs.glGetError() == GL_NO_ERROR;
        }

        Bool PackedTextureUploader::CheckClientUploads() {
            if (!std::exchange(m_clientUploadsUnchecked, false)) return true;
            // A complete framebuffer confirms allocation, but does not report
            // whether a subsequent client upload wrote its region.
            if (g_GLESFuncs.glGetError() == GL_NO_ERROR) return true;
            DrainDriverErrors("packed client uploads");
            return false;
        }

        Bool PackedTextureUploader::FlushLease(Lease& lease) {
            BufferImpl::BindPixelUnpackBufferId(lease.buffer.id);
            if (lease.transientMapped) {
                lease.transientMapped = false;
                if (!g_GLESFuncs.glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER)) {
                    BufferImpl::BindPixelUnpackBufferId(0);
                    PackedUploadBufferPool::Delete(lease.buffer);
                    lease.buffer = {};
                    return false;
                }
            } else {
                g_GLESFuncs.glFlushMappedBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, lease.used);
            }
            for (const auto& chunk : lease.chunks) {
                Issue(chunk.image, reinterpret_cast<const void*>(chunk.offset), chunk.stride);
            }
            lease.submitted = true;
            BufferImpl::BindPixelUnpackBufferId(0);
            if (g_GLESFuncs.glGetError() != GL_NO_ERROR) return false;

            // Large one-off stores are released immediately. The GL name can carry
            // another allocation without waiting for the driver to finish the old commands.
            if (lease.buffer.size > kPackedBufferBytes) {
                m_pool->Orphan(lease.buffer);
                lease.buffer = {};
            }
            return true;
        }

        Bool PackedTextureUploader::Flush() {
            if (!CheckClientUploads()) return false;
            for (auto& lease : m_leases) {
                if (lease.buffer.id && !lease.submitted && !FlushLease(lease)) return false;
            }
            return true;
        }

        namespace {
            constexpr std::array kPackedTextureFormats{
                PackedTextureFormat{GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 0},
                PackedTextureFormat{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 1},
                PackedTextureFormat{GL_R16, GL_RED, GL_UNSIGNED_SHORT, 2, 2},
            };
        } // namespace

        const PackedTextureFormat* FindPackedTextureFormat(TextureInternalFormat storage, GLenum internalFormat,
                                                           GLenum externalFormat, GLenum pixelType) {
            // BGRA client pixels already have the canonical RGBA8 shadow layout.
            if (MG_Util::ConvertTextureInternalFormatToGLEnum(storage) != internalFormat) return nullptr;
            const auto i = std::find_if(kPackedTextureFormats.begin(), kPackedTextureFormats.end(), [&](const auto& f) {
                return f.internalFormat == internalFormat && f.externalFormat == externalFormat &&
                       f.pixelType == pixelType;
            });
            return i != kPackedTextureFormats.end() ? &*i : nullptr;
        }

        struct PackedUploadPage {
            GLuint texture = 0;
            GLuint readFramebuffer = 0;
            Uint64 lastFrame = 0;
            SizeT formatSlot = 0;
        };

        struct PackedUploadPages {
            // Keep three frames of the target idle stock. Offscreen contexts can run
            // indefinitely without a swap, so overflow pages leave the pool after use.
            static constexpr SizeT IdleStock = 8;
            static constexpr SizeT MaxRetained = 3 * IdleStock;
            static constexpr Uint64 TrimDelay = 120;
            struct FormatPool {
                std::deque<PackedUploadPage> pages;
                Uint64 trimAfter = TrimDelay;
            };

            std::array<FormatPool, kPackedTextureFormats.size()> byFormat;
            UniquePtr<Uint8[]> clientBytes;
            Uint64 frame = 0;

            static void Delete(const PackedUploadPage& page) {
                if (page.readFramebuffer) {
                    FramebufferImpl::NoteFramebufferIdDeleted(page.readFramebuffer);
                    g_GLESFuncs.glDeleteFramebuffers(1, &page.readFramebuffer);
                }
                g_GLESFuncs.glDeleteTextures(1, &page.texture);
            }

            Bool Reusable(const PackedUploadPage& page) const { return frame - page.lastFrame > 2; }

            PackedUploadPage Take(const PackedTextureFormat& format) {
                auto& pages = byFormat[format.slot].pages;
                if (pages.empty() || !Reusable(pages.front())) return {0, 0, 0, format.slot};
                const auto page = pages.front();
                pages.pop_front();
                return page;
            }

            void Return(PackedUploadPage page) {
                if (!page.texture) return;
                auto& pages = byFormat[page.formatSlot].pages;
                if (pages.size() == MaxRetained) {
                    Delete(page);
                    return;
                }
                page.lastFrame = frame;
                pages.push_back(page);
            }

            void EndFrame() {
                for (auto& [pages, trimAfter] : byFormat) {
                    const auto firstBusy = std::find_if_not(pages.begin(), pages.end(),
                                                            [this](const auto& page) { return Reusable(page); });
                    const auto reusable = static_cast<SizeT>(std::distance(pages.begin(), firstBusy));
                    if (reusable < IdleStock) trimAfter = frame + TrimDelay;
                    if (frame > trimAfter) {
                        for (SizeT i = 0; i < std::min(reusable, SizeT{4}); ++i) {
                            Delete(pages.front());
                            pages.pop_front();
                        }
                    }
                }
                ++frame;
            }
        };

        void PackedUploadFramePresented() {
            if (!CurrentNativeContextSerial()) return;
            auto& context = ActiveNativeContext();
            if (context.Serial != CurrentNativeContextSerial() || !context.Objects) return;
            context.Objects->DrainPackedTextureDeletes();
            if (context.PackedPages) context.PackedPages->EndFrame();
        }

        void RetirePackedStagingPages(NativeContextTuple& context) {
            if (!context.PackedPages) return;
            // The source FBOs are context-local. Texture names must be deleted from
            // a surviving context of this share group if it outlives their creator.
            Vector<GLuint> textures;
            for (const auto& pool : context.PackedPages->byFormat) {
                for (const auto& page : pool.pages)
                    textures.push_back(page.texture);
            }
            context.Objects->RetirePackedTextures(std::move(textures));
            context.PackedPages.reset();
        }

        namespace {
            struct PackedPageBatch {
                PackedUploadPages& pool;
                Vector<PackedUploadPage> pages;

                ~PackedPageBatch() {
                    for (const auto& page : pages)
                        pool.Return(page);
                }
            };

            static Bool PackedFramebufferReady(GLenum target) {
                if (g_GLESFuncs.glCheckFramebufferStatus(target) != GL_FRAMEBUFFER_COMPLETE) {
                    if (g_GLESCapabilities.IsMaliGRenderer) DrainDriverErrors("packed framebuffer attachment");
                    return false;
                }
                // The new framebuffer has only COLOR_ATTACHMENT0. Completeness
                // already confirms the color image was attached and is renderable.
                return g_GLESCapabilities.IsMaliGRenderer || g_GLESFuncs.glGetError() == GL_NO_ERROR;
            }

            static Bool BindPackedReadFramebuffer(PackedUploadPage& page) {
                if (page.readFramebuffer != 0) {
                    FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, page.readFramebuffer);
                    return true;
                }

                GLuint framebuffer = 0;
                g_GLESFuncs.glGenFramebuffers(1, &framebuffer);
                if (framebuffer == 0) return false;
                FramebufferImpl::BindFramebufferId(GL_READ_FRAMEBUFFER, framebuffer);
                g_GLESFuncs.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                                   page.texture, 0);
                if (!PackedFramebufferReady(GL_READ_FRAMEBUFFER)) {
                    FramebufferImpl::NoteFramebufferIdDeleted(framebuffer);
                    g_GLESFuncs.glDeleteFramebuffers(1, &framebuffer);
                    return false;
                }
                page.readFramebuffer = framebuffer;
                return true;
            }

            namespace Packed = MG_Util::PackedTextureUpload;

            static Bool QueueShadowUpload(PackedTextureUploader& uploader, const Packed::Region& region, GLuint texture,
                                          GLint level, GLint x, GLint y, const PackedTextureFormat& format,
                                          Bool allowPbo) {
                const PackedTextureUploader::Image image{texture, level, x, y, region.width, region.height, format};
                const auto staging = allowPbo ? uploader.Stage(image) : PackedTextureUploader::Staging{};
                if (!staging.pixels) return uploader.UploadClient(image, region.source, region.sourcePitch);
                const SizeT rowBytes = region.width * format.texelBytes;
                for (GLsizei row = 0; row < region.height; ++row) {
                    Memcpy(staging.pixels + row * staging.stride, region.source + row * region.sourcePitch, rowBytes);
                }
                return uploader.Queue(image, staging);
            }

            static Bool BindPackedTexture(PackedTextureUploader& uploader, PackedUploadPage& page,
                                          const PackedTextureFormat& format) {
                if (page.texture) {
                    uploader.BindTexture(page.texture);
                    return true;
                }
                // The allocation probe owns the error queue until the page is initialized.
                if (!uploader.CheckClientUploads()) return false;
                g_GLESFuncs.glGenTextures(1, &page.texture);
                if (!page.texture) return false;
                uploader.BindTexture(page.texture);
                g_GLESFuncs.glTexStorage2D(GL_TEXTURE_2D, 1, format.internalFormat, Packed::PageSide, Packed::PageSide);
                g_GLESFuncs.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                g_GLESFuncs.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                if (g_GLESFuncs.glGetError() == GL_NO_ERROR) return true;
                uploader.BindTexture(0);
                g_GLESFuncs.glDeleteTextures(1, &page.texture);
                page = {};
                return false;
            }

            static PackedUploadResult QueuePackedLayout(PackedTextureUploader& uploader, const Packed::Page& layout,
                                                        GLuint texture, const PackedTextureFormat& format,
                                                        PackedUploadPages& pool) {
                const PackedTextureUploader::Image image{texture, 0, 0, 0, Packed::PageSide, Packed::PageSide, format};
                const auto staging = uploader.Stage(image);
                if (staging.pixels) {
                    layout.Write(staging.pixels, format.texelBytes);
                    return uploader.Queue(image, staging) ? PackedUploadResult::Committed
                                                          : PackedUploadResult::Rejected;
                }
                if (!pool.clientBytes) {
                    pool.clientBytes.reset(new (std::nothrow) Uint8[kPackedBufferBytes]{});
                    if (!pool.clientBytes) return PackedUploadResult::Unavailable;
                }
                layout.Write(pool.clientBytes.get(), format.texelBytes);
                const PackedTextureUploader::Image used{texture, 0, 0, 0, layout.width, layout.height, format};
                return uploader.UploadClient(used, pool.clientBytes.get(), Packed::PageSide * format.texelBytes)
                           ? PackedUploadResult::Committed
                           : PackedUploadResult::Rejected;
            }

            struct PackedBlit {
                const Packed::Region* region;
                SizeT page;
                GLint x, y;
            };

            // The texture identity remains valid until its driver storage is retired. A GL
            // name can be reused before another context next visits its framebuffer cache.
            std::atomic<Uint64> g_nextPackedTextureIdentity{1};
            std::atomic<Uint64> g_packedTextureRetirement{0};

            struct PackedDrawFramebuffers {
                struct Target {
                    WeakPtr<const Uint64> identity;
                    Vector<GLuint> levels;
                };

                std::unordered_map<Uint64, Target> targets;
                Uint64 reclaimed = 0;

                static void Delete(const Target& target) {
                    for (const GLuint fbo : target.levels) {
                        if (!fbo) continue;
                        FramebufferImpl::NoteFramebufferIdDeleted(fbo);
                        g_GLESFuncs.glDeleteFramebuffers(1, &fbo);
                    }
                }

                void Drop(Uint64 identity) {
                    const auto removed = targets.extract(identity);
                    if (!removed.empty()) Delete(removed.mapped());
                }

                void Reclaim(Uint64 retirement) {
                    if (reclaimed == retirement) return;
                    std::erase_if(targets, [](const auto& entry) {
                        const auto& target = entry.second;
                        if (!target.identity.expired()) return false;
                        Delete(target);
                        return true;
                    });
                    reclaimed = retirement;
                }

                Bool Bind(const PackedTextureDestination& destination, GLint level) {
                    auto [entry, inserted] = targets.try_emplace(*destination.identity);
                    auto& target = entry->second;
                    if (inserted) target.identity = destination.identity;
                    if (static_cast<SizeT>(level) >= target.levels.size()) target.levels.resize(level + 1);
                    auto& fbo = target.levels[level];
                    if (!fbo) {
                        g_GLESFuncs.glGenFramebuffers(1, &fbo);
                        if (!fbo) return false;
                        FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, fbo);
                        g_GLESFuncs.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                                           destination.texture, level);
                        if (!PackedFramebufferReady(GL_DRAW_FRAMEBUFFER)) {
                            FramebufferImpl::NoteFramebufferIdDeleted(fbo);
                            g_GLESFuncs.glDeleteFramebuffers(1, &fbo);
                            fbo = 0;
                            return false;
                        }
                    } else {
                        FramebufferImpl::BindFramebufferId(GL_DRAW_FRAMEBUFFER, fbo);
                    }
                    return true;
                }
            };

            PerNativeContext<PackedDrawFramebuffers> g_packedDrawFramebuffers;

            static Bool BlitPackedRegions(Vector<PackedBlit>& blits, Vector<PackedUploadPage>& pages,
                                          std::span<const PackedTextureDestination> destinations) {
                // All regions read the final shadow. Group by destination mip, then by source framebuffer.
                std::sort(blits.begin(), blits.end(), [&](const auto& a, const auto& b) {
                    return std::tie(destinations[a.region->destination].texture, a.region->level, a.page) <
                           std::tie(destinations[b.region->destination].texture, b.region->level, b.page);
                });
                auto& targets = g_packedDrawFramebuffers.Current();
                targets.Reclaim(g_packedTextureRetirement.load(std::memory_order_acquire));

                // Blits must reach the entire destination even when an app draw discards fragments.
                struct ScopedBlitState {
                    ScopedScissorDisable scissor;
                    const Bool discard = RenderStateImpl::DriverRasterizerDiscardEnabled();
                    ScopedBlitState() {
                        if (discard) g_GLESFuncs.glDisable(GL_RASTERIZER_DISCARD);
                    }
                    ~ScopedBlitState() {
                        if (discard) g_GLESFuncs.glEnable(GL_RASTERIZER_DISCARD);
                    }
                } state;
                GLuint destination = 0;
                GLint level = -1;
                SizeT source = pages.size();
                for (const auto& blit : blits) {
                    const auto& r = *blit.region;
                    const auto& target = destinations[r.destination];
                    if (destination != target.texture || level != r.level) {
                        if (!targets.Bind(target, r.level)) return false;
                        destination = target.texture;
                        level = r.level;
                    }
                    if (source != blit.page) {
                        source = blit.page;
                        if (!BindPackedReadFramebuffer(pages[source])) return false;
                    }
                    g_GLESFuncs.glBlitFramebuffer(blit.x, blit.y, blit.x + r.width, blit.y + r.height, r.x, r.y,
                                                  r.x + r.width, r.y + r.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                }
                return g_GLESFuncs.glGetError() == GL_NO_ERROR;
            }
        } // namespace

        void ReclaimPackedDrawFramebuffers() {
            const Uint64 retirement = g_packedTextureRetirement.load(std::memory_order_acquire);
            if (retirement && CurrentNativeContextSerial()) g_packedDrawFramebuffers.Current().Reclaim(retirement);
        }

        const SharedPtr<const Uint64>& BackendTextureObject::PackedUploadIdentity() {
            if (!m_packedUploadIdentity) {
                m_packedUploadIdentity =
                    MakeShared<const Uint64>(g_nextPackedTextureIdentity.fetch_add(1, std::memory_order_relaxed));
            }
            return m_packedUploadIdentity;
        }

        void BackendTextureObject::InvalidatePackedUploadIdentity() {
            if (!m_packedUploadIdentity) return;
            const Uint64 identity = *m_packedUploadIdentity;
            m_packedUploadIdentity.reset();
            g_packedTextureRetirement.fetch_add(1, std::memory_order_release);
            if (CurrentNativeContextSerial()) g_packedDrawFramebuffers.Current().Drop(identity);
        }

        PackedUploadResult SubmitPackedUploads(std::span<const PackedFormatPlan> plans,
                                               std::span<const PackedTextureDestination> destinations,
                                               GLuint originalBinding, Bool usePbo, Bool useBlit) {
            DrainDriverErrors("packed texture upload");
            // All sources address the authoritative final level shadow. Overlapping writes
            // therefore agree even when direct and staged regions are submitted separately.
            PackedTextureUploader uploader(originalBinding, usePbo);
            SizeT pageCount = 0;
            for (const auto& [format, plan] : plans) {
                pageCount += plan.pages.size() + plan.standalone.size();
                for (const auto& r : plan.direct) {
                    if (!QueueShadowUpload(uploader, r, destinations[r.destination].texture, r.level, r.x, r.y, format,
                                           true))
                        return PackedUploadResult::Rejected;
                }
            }
            if (pageCount == 0) {
                return uploader.Flush() ? PackedUploadResult::Committed : PackedUploadResult::Rejected;
            }

            auto& context = ActiveNativeContext();
            if (!context.Objects || context.Serial != CurrentNativeContextSerial())
                return PackedUploadResult::Unavailable;
            context.Objects->DrainPackedTextureDeletes();
            if (!context.PackedPages) context.PackedPages = MakeShared<PackedUploadPages>();
            auto& pool = *context.PackedPages;
            PackedPageBatch batch{pool, {}};
            const ScopedFramebufferBinding restoreBindings(true, useBlit);
            Vector<PackedBlit> blits;
            batch.pages.reserve(pageCount);
            for (const auto& [format, plan] : plans) {
                const SizeT count = plan.pages.size() + plan.standalone.size();
                for (SizeT i = 0; i < count; ++i) {
                    const auto pageIndex = batch.pages.size();
                    auto& page = batch.pages.emplace_back(pool.Take(format));
                    if (!BindPackedTexture(uploader, page, format)) return PackedUploadResult::Rejected;
                    if (i < plan.pages.size()) {
                        const auto result = QueuePackedLayout(uploader, plan.pages[i], page.texture, format, pool);
                        if (result != PackedUploadResult::Committed) return result;
                        for (const auto& item : plan.pages[i].copies)
                            blits.push_back({&item.region, pageIndex, item.x, item.y});
                    } else {
                        const auto& region = plan.standalone[i - plan.pages.size()];
                        if (!QueueShadowUpload(uploader, region, page.texture, 0, 0, 0, format, false))
                            return PackedUploadResult::Rejected;
                        blits.push_back({&region, pageIndex, 0, 0});
                    }
                }
            }

            if (!uploader.Flush()) return PackedUploadResult::Rejected;
            if (useBlit) {
                if (!BlitPackedRegions(blits, batch.pages, destinations)) return PackedUploadResult::Rejected;
            } else {
                SizeT source = batch.pages.size();
                for (const auto& copy : blits) {
                    if (source != copy.page) {
                        source = copy.page;
                        if (!BindPackedReadFramebuffer(batch.pages[source])) return PackedUploadResult::Rejected;
                    }
                    const auto& r = *copy.region;
                    uploader.BindTexture(destinations[r.destination].texture);
                    g_GLESFuncs.glCopyTexSubImage2D(GL_TEXTURE_2D, r.level, r.x, r.y, copy.x, copy.y, r.width,
                                                    r.height);
                }
                if (g_GLESFuncs.glGetError() != GL_NO_ERROR) return PackedUploadResult::Rejected;
            }
            return PackedUploadResult::Committed;
        }
    } // namespace TextureImpl

    void NativeObjectNamespace::RetirePackedTextures(Vector<GLuint>&& textures) {
        if (textures.empty()) return;
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (m_packedTextureDeletes.empty()) {
            m_packedTextureDeletes = std::move(textures);
        } else {
            m_packedTextureDeletes.insert(m_packedTextureDeletes.end(), textures.begin(), textures.end());
        }
        m_hasPackedTextureDeletes.store(true, std::memory_order_release);
    }

    void NativeObjectNamespace::DrainPackedTextureDeletes() {
        if (!m_hasPackedTextureDeletes.load(std::memory_order_acquire)) return;
        Vector<GLuint> textures;
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            textures.swap(m_packedTextureDeletes);
            m_hasPackedTextureDeletes.store(false, std::memory_order_release);
        }
        if (!textures.empty()) g_GLESFuncs.glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
    }

    TextureImpl::PackedUploadBufferPool& NativeObjectNamespace::GetPackedUploadBufferPool() {
        std::call_once(m_packedUploadBufferPoolOnce,
                       [this] { m_packedUploadBufferPool = MakeShared<TextureImpl::PackedUploadBufferPool>(); });
        return *m_packedUploadBufferPool;
    }
} // namespace MobileGL::MG_Backend::DirectGLES
