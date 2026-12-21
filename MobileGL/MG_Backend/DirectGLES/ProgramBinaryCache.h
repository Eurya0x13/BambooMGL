// BambooMGL - MobileGL/MG_Backend/DirectGLES/ProgramBinaryCache.h
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#pragma once

#include <Includes.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <list>
#include <thread>
#include <mutex>
#include <span>

namespace MobileGL::MG_Backend::DirectGLES::PrgramImpl {
    struct ProgramBinaryKey {
        Uint64 hi = 0;
        Uint64 lo = 0;

        Bool operator==(const ProgramBinaryKey&) const = default;
    };

    struct ProgramBinaryKeyHash {
        SizeT operator()(const ProgramBinaryKey& key) const noexcept {
            return static_cast<SizeT>(key.hi ^ (key.lo * 0x9e3779b97f4a7c15ull));
        }
    };

    struct ProgramBinaryStage {
        GLenum shaderType = 0;
        StringView source;
    };

    ProgramBinaryKey ComputeProgramBinaryKey(StringView vendor, StringView renderer, StringView version,
                                             StringView glslVersion, std::span<const GLenum> supportedFormats,
                                             std::span<const ProgramBinaryStage> stages);

    // Two-tier (in-memory LRU + persistent disk) cache of driver-linked ES program binaries.
    // Every disk file carries a header with the full 128-bit key, binary format, and payload
    // hash, and is written atomically via temp file + rename so crashes never leave corrupt blobs.
    class ProgramBinaryCache {
    public:
        static constexpr SizeT kDefaultMaxMemoryBytes = 2u << 20;
        static constexpr SizeT kMaxPendingWriteBytes = 32u << 20;
        static constexpr SizeT kDefaultMaxDiskBytes = 128u << 20;
        static constexpr SizeT kDefaultMaxDiskFiles = 2048;
        static constexpr SizeT kMaxSingleBinaryBytes = 16u << 20;

        explicit ProgramBinaryCache(String diskDirectory = {}, SizeT maxMemoryBytes = kDefaultMaxMemoryBytes,
                                    SizeT maxDiskBytes = kDefaultMaxDiskBytes,
                                    SizeT maxDiskFiles = kDefaultMaxDiskFiles);

        ~ProgramBinaryCache();
        void Flush();
        Bool HasWritableDirectory();
        Bool Lookup(const ProgramBinaryKey& key, GLenum& outFormat, Vector<Uint8>& outBinary);
        void Store(const ProgramBinaryKey& key, GLenum format, std::span<const Uint8> binary);
        void Evict(const ProgramBinaryKey& key);
        void ClearMemory();
        void SetDiskDirectory(String directory);
        String GetDiskDirectory() const;

        static ProgramBinaryCache& Instance();
        static String ResolveDefaultCacheDirectory();

    private:
        struct MemoryEntry {
            ProgramBinaryKey key;
            GLenum format = 0;
            SharedPtr<const Vector<Uint8>> binary;
        };

        void InsertMemoryLocked(const MemoryEntry& entry);
        void InitializeDirectoryLocked();
        void RunWriter();
        void WaitForWrites(std::unique_lock<std::mutex>& lock);
        Bool ReadFromDiskLocked(const ProgramBinaryKey& key, GLenum& outFormat, Vector<Uint8>& outBinary);
        void WriteToDisk(const ProgramBinaryKey& key, GLenum format, std::span<const Uint8> binary);
        void RemoveFromDiskLocked(const ProgramBinaryKey& key);
        void PruneDiskIfNeeded(SizeT writtenBytes);
        String EntryFilePathLocked(const ProgramBinaryKey& key) const;

        mutable std::mutex m_mutex;
        String m_diskDirectory;
        Bool m_diskDirectoryInitialized = false;
        std::condition_variable m_changed;
        std::thread m_writer;
        std::deque<MemoryEntry> m_pending;
        SizeT m_pendingBytes = 0;
        Bool m_stopping = false;
        // Only the writer updates the estimates. Replacements and deletes can overcount.
        SizeT m_diskBytes = 0;
        SizeT m_diskFiles = 0;
        SizeT m_writesSinceScan = 0;
        Bool m_directoryChecked = false;
        std::atomic_bool m_diskWritable{true};
        SizeT m_maxMemoryBytes = kDefaultMaxMemoryBytes;
        SizeT m_maxDiskBytes = kDefaultMaxDiskBytes;
        SizeT m_maxDiskFiles = kDefaultMaxDiskFiles;
        SizeT m_memoryBytes = 0;
        Uint64 m_writeCounter = 0;
        std::list<MemoryEntry> m_lru;
        UnorderedMap<ProgramBinaryKey, std::list<MemoryEntry>::iterator, ProgramBinaryKeyHash> m_index;
    };

    Bool IsProgramBinaryCacheEnabled(ProgramBinaryCache& cache = ProgramBinaryCache::Instance());
    Bool TryLoadCachedProgramBinary(GLuint backendProgramId, const ProgramBinaryKey& key,
                                    ProgramBinaryCache& cache = ProgramBinaryCache::Instance());
    void SaveProgramBinaryToCache(GLuint backendProgramId, const ProgramBinaryKey& key,
                                  ProgramBinaryCache& cache = ProgramBinaryCache::Instance());
} // namespace MobileGL::MG_Backend::DirectGLES::PrgramImpl
