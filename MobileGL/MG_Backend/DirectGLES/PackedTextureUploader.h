// MobileGL - MobileGL/MG_Backend/DirectGLES/PackedTextureUploader.h
// Copyright (c) 2025-2026 MobileGL-Dev
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include "DirectGLESInternal.h"
#include <MG_Util/Texture/PackedTextureUpload.h>
#include <span>

namespace MobileGL::MG_Backend::DirectGLES::TextureImpl {
    Bool PackedUnpackBuffersEnabled();
    void RetirePackedStagingPages(NativeContextTuple& context);

    struct PackedTextureDestination {
        GLuint texture;
        SharedPtr<const Uint64> identity;
    };

    struct PackedTextureFormat {
        GLenum internalFormat;
        GLenum externalFormat;
        GLenum pixelType;
        SizeT texelBytes;
        SizeT slot;
    };

    struct PackedFormatPlan {
        const PackedTextureFormat& format;
        MG_Util::PackedTextureUpload::Plan plan;
    };

    const PackedTextureFormat* FindPackedTextureFormat(TextureInternalFormat storage, GLenum internalFormat,
                                                       GLenum externalFormat, GLenum pixelType);

    enum class PackedUploadResult {
        Unavailable,
        Rejected,
        Committed
    };

    PackedUploadResult SubmitPackedUploads(std::span<const PackedFormatPlan> plans,
                                           std::span<const PackedTextureDestination> destinations,
                                           GLuint originalBinding, Bool usePbo, Bool useBlit);

    class PackedTextureUploader {
    public:
        struct Image {
            GLuint texture;
            GLint level, x, y;
            GLsizei width, height;
            const PackedTextureFormat& format;
        };

        struct Staging {
            Uint8* pixels = nullptr;
            SizeT stride = 0;
            SizeT bufferIndex = 0;
            SizeT offset = 0;
        };

        PackedTextureUploader(GLuint originalBinding, Bool usePbo);
        ~PackedTextureUploader();
        PackedTextureUploader(const PackedTextureUploader&) = delete;
        PackedTextureUploader& operator=(const PackedTextureUploader&) = delete;

        void BindTexture(GLuint texture);
        Staging Stage(const Image& image);
        Bool Queue(const Image& image, const Staging& staging);
        Bool UploadClient(const Image& image, const void* pixels, SizeT stride);
        Bool CheckClientUploads();
        Bool Flush();

    private:
        friend struct PackedUploadBufferPool;
        struct Buffer {
            GLuint id = 0;
            SizeT size = 0;
            Uint8* permanentMapping = nullptr;
        };
        struct Chunk {
            Image image;
            SizeT offset;
            SizeT stride;
        };
        struct Lease {
            Buffer buffer;
            Uint8* mapping = nullptr;
            SizeT used = 0;
            Bool transientMapped = false;
            Bool submitted = false;
            Vector<Chunk> chunks;
        };

        Bool FlushLease(Lease& lease);
        void Issue(const Image& image, const void* pixels, SizeT stride);

        SharedPtr<NativeObjectNamespace> m_owner;
        PackedUploadBufferPool* m_pool = nullptr;
        Bool m_stagingFailed = false;
        Bool m_clientUploadsUnchecked = false;
        std::unique_lock<std::mutex> m_lock;
        const GLuint m_originalBinding;
        GLuint m_boundTexture;
        Vector<Lease> m_leases;
    };
} // namespace MobileGL::MG_Backend::DirectGLES::TextureImpl
