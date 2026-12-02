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
                return !g_GLESCapabilities.GLESRendererString.starts_with("Adreno") && g_GLESFuncs.glBufferStorageEXT &&
                       g_GLESFuncs.glFlushMappedBufferRange;
            }

            SizeT PackedTransferStride(SizeT width, SizeT bytesPerTexel) {
                const auto& renderer = g_GLESCapabilities.GLESRendererString;
                const SizeT alignment = renderer.starts_with("Adreno (TM) 3") ? 128
                                        : renderer.starts_with("Adreno")      ? 64 * bytesPerTexel
                                                                              : 4;
                return (width * bytesPerTexel + alignment - 1) / alignment * alignment;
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
            std::deque<Pending> waiting;
            Bool persistentAllocationFailed = false;

            static void Delete(Buffer buffer) { g_GLESFuncs.glDeleteBuffers(1, &buffer.id); }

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
                    g_GLESFuncs.glGenBuffers(1, &buffer.id);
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
                        Delete(lease.buffer);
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
            const SizeT stride = PackedTransferStride(image.width, image.texelBytes);
            const SizeT bytes = stride * image.height;
            const auto position = std::find_if(m_leases.begin(), m_leases.end(), [=](const auto& lease) {
                return lease.buffer.size - lease.used >= bytes;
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
            const SizeT offset = lease.used;
            lease.used += bytes;
            return {lease.mapping + offset, stride, index, offset};
        }

        void PackedTextureUploader::Queue(const Image& image, const Staging& staging) {
            m_leases[staging.bufferIndex].chunks.push_back({image, staging.offset, staging.stride});
        }

        void PackedTextureUploader::Issue(const Image& image, const void* pixels, SizeT stride) {
            BindTexture(image.texture);
            const auto rowLength = static_cast<GLint>(stride / image.texelBytes);
            if (rowLength != image.width) g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
            g_GLESFuncs.glTexSubImage2D(GL_TEXTURE_2D, image.level, image.x, image.y, image.width, image.height,
                                        image.format, image.type, pixels);
            if (rowLength != image.width) g_GLESFuncs.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            if (MG_Util::PipeStats::Enabled()) {
                MG_Util::PipeStats::AddBytes(MG_Util::PipeStats::ByteClass::StageTexture,
                                             image.width * image.height * image.texelBytes);
            }
        }

        Bool PackedTextureUploader::UploadClient(const Image& image, const void* pixels, SizeT stride) {
            BufferImpl::BindPixelUnpackBufferId(0);
            Issue(image, pixels, stride);
            return g_GLESFuncs.glGetError() == GL_NO_ERROR;
        }

        Bool PackedTextureUploader::Flush() {
            for (auto& lease : m_leases) {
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
            }
            BufferImpl::BindPixelUnpackBufferId(0);
            return g_GLESFuncs.glGetError() == GL_NO_ERROR;
        }
    } // namespace TextureImpl

    TextureImpl::PackedUploadBufferPool& NativeObjectNamespace::GetPackedUploadBufferPool() {
        std::call_once(m_packedUploadBufferPoolOnce,
                       [this] { m_packedUploadBufferPool = MakeShared<TextureImpl::PackedUploadBufferPool>(); });
        return *m_packedUploadBufferPool;
    }
} // namespace MobileGL::MG_Backend::DirectGLES
