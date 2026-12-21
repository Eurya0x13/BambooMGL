// BambooMGL - MobileGL/MG_Backend/DirectGLES/ProgramBinaryCache.cpp
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ProgramBinaryCache.h"

#include "DirectGLESInternal.h"

#include <Config.h>
#define XXH_STATIC_LINKING_ONLY
#include <xxhash.h>
#undef XXH_STATIC_LINKING_ONLY

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace MobileGL::MG_Backend::DirectGLES::PrgramImpl {
    namespace {
        constexpr Uint32 kDiskMagic = 0x4250474du; // "MGPB"
        constexpr Uint32 kDiskVersion = 2u;
        constexpr Uint64 kPayloadSeed = 0x517cc1b727220a95ull;
        constexpr Int kMaxDrainedBinaryErrors = 16;

        struct DiskHeader {
            Uint32 magic = 0;
            Uint32 version = 0;
            Uint64 keyHi = 0;
            Uint64 keyLo = 0;
            Uint32 binaryFormat = 0;
            Uint32 payloadSize = 0;
            Uint64 payloadHash = 0;
        };

        Uint64 CurrentProcessId() {
#if defined(_WIN32)
            return static_cast<Uint64>(_getpid());
#else
            return static_cast<Uint64>(getpid());
#endif
        }

        String FormatKeyHex(const ProgramBinaryKey& key) {
            char buffer[33] = {};
            std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", static_cast<unsigned long long>(key.hi),
                          static_cast<unsigned long long>(key.lo));
            return String(buffer);
        }

        Bool ProbeDirectory(const String& directory) {
            if (directory.empty()) return false;
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            if (ec) return false;

            static std::atomic<Uint64> sequence{0};
            const auto name = ".probe-" + std::to_string(CurrentProcessId()) + "-" + std::to_string(++sequence);
            const auto path = std::filesystem::path(directory) / name;
            auto* file = std::fopen(path.string().c_str(), "wbx");
            if (!file) return false;
            const Bool written = std::fputc(0, file) != EOF;
            const Bool closed = std::fclose(file) == 0;
            std::filesystem::remove(path, ec);
            return written && closed && !ec;
        }

        void DrainProgramBinaryErrors() {
            if (!g_GLESFuncs.glGetError) return;
            for (Int i = 0; i < kMaxDrainedBinaryErrors && g_GLESFuncs.glGetError() != GL_NO_ERROR; ++i) {}
        }

        Bool IsSupportedBinaryFormat(GLenum format) {
            const auto& formats = g_GLESCapabilities.ProgramBinaryFormats;
            if (formats.empty()) return g_GLESCapabilities.NumProgramBinaryFormats > 0;
            return std::find(formats.begin(), formats.end(), format) != formats.end();
        }
    } // namespace

    ProgramBinaryKey ComputeProgramBinaryKey(StringView vendor, StringView renderer, StringView version,
                                             StringView glslVersion, std::span<const GLenum> supportedFormats,
                                             std::span<const ProgramBinaryStage> stages) {
        XXH3_state_t state{};
        XXH3_128bits_reset(&state);
        const auto append = [&](auto value) { XXH3_128bits_update(&state, &value, sizeof(value)); };
        const auto appendString = [&](StringView text) {
            append(static_cast<Uint64>(text.size()));
            if (!text.empty()) XXH3_128bits_update(&state, text.data(), text.size());
        };
        append(kDiskMagic);
        append(kDiskVersion);
        appendString(vendor);
        appendString(renderer);
        appendString(version);
        appendString(glslVersion);
        append(static_cast<Uint64>(supportedFormats.size()));
        for (GLenum format : supportedFormats)
            append(static_cast<Uint32>(format));
        append(static_cast<Uint64>(stages.size()));
        for (const auto& stage : stages) {
            append(static_cast<Uint32>(stage.shaderType));
            appendString(stage.source);
        }
        const auto digest = XXH3_128bits_digest(&state);
        return {digest.high64, digest.low64};
    }

    ProgramBinaryCache::ProgramBinaryCache(String diskDirectory, SizeT maxMemoryBytes, SizeT maxDiskBytes,
                                           SizeT maxDiskFiles)
        : m_diskDirectory(Move(diskDirectory)), m_diskDirectoryInitialized(!m_diskDirectory.empty()),
          m_maxMemoryBytes(maxMemoryBytes), m_maxDiskBytes(maxDiskBytes), m_maxDiskFiles(maxDiskFiles) {}

    String ProgramBinaryCache::ResolveDefaultCacheDirectory() {
        if (!MG_Config::Features.ProgramBinaryCacheDir.empty()) {
            return MG_Config::Features.ProgramBinaryCacheDir;
        }
        if (const char* envOverride = std::getenv("MOBILEGL_PROGRAM_BINARY_CACHE_DIR");
            envOverride != nullptr && envOverride[0] != '\0') {
            return String(envOverride);
        }
        if (const char* xdgCache = std::getenv("XDG_CACHE_HOME"); xdgCache != nullptr && xdgCache[0] != '\0') {
            return (std::filesystem::path(xdgCache) / "mobilegl" / "program_cache").string();
        }
#if defined(__ANDROID__)
        if (const char* tmpDir = std::getenv("TMPDIR"); tmpDir != nullptr && tmpDir[0] != '\0') {
            return (std::filesystem::path(tmpDir) / "mobilegl_program_cache").string();
        }
        return {};
#else
        if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
            return (std::filesystem::path(home) / ".cache" / "mobilegl" / "program_cache").string();
        }
        std::error_code ec;
        const auto tempPath = std::filesystem::temp_directory_path(ec);
        if (!ec && !tempPath.empty()) {
            return (tempPath / "mobilegl_program_cache").string();
        }
        return {};
#endif
    }

    ProgramBinaryCache& ProgramBinaryCache::Instance() {
        static ProgramBinaryCache s_instance;
        return s_instance;
    }

    ProgramBinaryCache::~ProgramBinaryCache() {
        if (!m_writer.joinable()) return;
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_changed.notify_all();
        m_writer.join();
    }

    void ProgramBinaryCache::RunWriter() {
        std::unique_lock lock(m_mutex);
        for (;;) {
            m_changed.wait(lock, [&] { return m_stopping || !m_pending.empty(); });
            if (m_pending.empty()) return;
            // Keep the in-flight entry in the queue until rename and pruning have completed.
            const auto entry = m_pending.front();
            lock.unlock();
            try {
                WriteToDisk(entry.key, entry.format, *entry.binary);
            }
            catch (const std::exception&) {
                // Filesystem failures must not prevent subsequent in-memory hits.
                m_diskWritable = false;
            }
            lock.lock();
            m_pendingBytes -= entry.binary->size();
            m_pending.pop_front();
            m_changed.notify_all();
        }
    }

    void ProgramBinaryCache::WaitForWrites(std::unique_lock<std::mutex>& lock) {
        m_changed.wait(lock, [&] { return m_pending.empty(); });
    }

    void ProgramBinaryCache::Flush() {
        std::unique_lock lock(m_mutex);
        WaitForWrites(lock);
    }

    void ProgramBinaryCache::InitializeDirectoryLocked() {
        if (m_diskDirectoryInitialized) return;
        m_diskDirectory = ResolveDefaultCacheDirectory();
        m_diskDirectoryInitialized = true;
    }

    void ProgramBinaryCache::SetDiskDirectory(String directory) {
        std::unique_lock lock(m_mutex);
        WaitForWrites(lock);
        m_index.clear();
        m_lru.clear();
        m_memoryBytes = 0;
        m_diskDirectory = Move(directory);
        m_diskDirectoryInitialized = true;
        m_directoryChecked = false;
        m_diskWritable = !m_diskDirectory.empty();
        m_writesSinceScan = 0;
    }

    Bool ProgramBinaryCache::HasWritableDirectory() {
        std::lock_guard lock(m_mutex);
        InitializeDirectoryLocked();
        if (!m_directoryChecked) {
            m_directoryChecked = true;
            if (!ProbeDirectory(m_diskDirectory)) m_diskWritable = false;
        }
        return m_diskWritable;
    }

    String ProgramBinaryCache::GetDiskDirectory() const {
        std::lock_guard lock(m_mutex);
        return m_diskDirectory;
    }

    void ProgramBinaryCache::ClearMemory() {
        std::unique_lock lock(m_mutex);
        WaitForWrites(lock);
        m_index.clear();
        m_lru.clear();
        m_memoryBytes = 0;
    }

    String ProgramBinaryCache::EntryFilePathLocked(const ProgramBinaryKey& key) const {
        const std::filesystem::path dir(m_diskDirectory);
        return (dir / (FormatKeyHex(key) + ".mgpb")).string();
    }

    void ProgramBinaryCache::InsertMemoryLocked(const MemoryEntry& entry) {
        if (const auto it = m_index.find(entry.key); it != m_index.end()) {
            m_memoryBytes -= it->second->binary->size();
            m_lru.erase(it->second);
            m_index.erase(it);
        }
        if (entry.binary->size() > m_maxMemoryBytes) return;
        m_lru.push_front(entry);
        m_index.emplace(entry.key, m_lru.begin());
        m_memoryBytes += entry.binary->size();
        while (m_memoryBytes > m_maxMemoryBytes) {
            m_memoryBytes -= m_lru.back().binary->size();
            m_index.erase(m_lru.back().key);
            m_lru.pop_back();
        }
    }

    Bool ProgramBinaryCache::ReadFromDiskLocked(const ProgramBinaryKey& key, GLenum& outFormat,
                                                Vector<Uint8>& outBinary) {
        InitializeDirectoryLocked();
        if (m_diskDirectory.empty()) return false;

        const String path = EntryFilePathLocked(key);
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input.is_open()) return false;

        const std::streamoff fileSize = input.tellg();
        if (fileSize < static_cast<std::streamoff>(sizeof(DiskHeader))) {
            input.close();
            RemoveFromDiskLocked(key);
            return false;
        }
        input.seekg(0, std::ios::beg);

        DiskHeader header{};
        if (!input.read(reinterpret_cast<char*>(&header), sizeof(DiskHeader))) {
            input.close();
            RemoveFromDiskLocked(key);
            return false;
        }
        if (header.magic != kDiskMagic || header.version != kDiskVersion || header.keyHi != key.hi ||
            header.keyLo != key.lo || header.payloadSize == 0 || header.payloadSize > kMaxSingleBinaryBytes ||
            static_cast<Uint64>(fileSize) != sizeof(DiskHeader) + static_cast<Uint64>(header.payloadSize)) {
            input.close();
            RemoveFromDiskLocked(key);
            return false;
        }

        Vector<Uint8> payload(header.payloadSize);
        if (!input.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size()))) {
            input.close();
            RemoveFromDiskLocked(key);
            return false;
        }
        const Uint64 computedHash = static_cast<Uint64>(XXH64(payload.data(), payload.size(), kPayloadSeed));
        if (computedHash != header.payloadHash) {
            input.close();
            RemoveFromDiskLocked(key);
            return false;
        }

        outFormat = static_cast<GLenum>(header.binaryFormat);
        outBinary = Move(payload);
        return true;
    }

    void ProgramBinaryCache::WriteToDisk(const ProgramBinaryKey& key, GLenum format, std::span<const Uint8> binary) {
        if (!m_diskWritable) return;

        std::error_code ec;
        std::filesystem::create_directories(m_diskDirectory, ec);
        if (ec) {
            m_diskWritable = false;
            return;
        }

        DiskHeader header{};
        header.magic = kDiskMagic;
        header.version = kDiskVersion;
        header.keyHi = key.hi;
        header.keyLo = key.lo;
        header.binaryFormat = static_cast<Uint32>(format);
        header.payloadSize = static_cast<Uint32>(binary.size());
        header.payloadHash = static_cast<Uint64>(XXH64(binary.data(), binary.size(), kPayloadSeed));

        const String finalPath = EntryFilePathLocked(key);
        const String tempPath =
            finalPath + ".tmp." + std::to_string(CurrentProcessId()) + "." + std::to_string(++m_writeCounter);
        {
            std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
            if (!output.is_open()) {
                m_diskWritable = false;
                return;
            }
            output.write(reinterpret_cast<const char*>(&header), sizeof(DiskHeader));
            output.write(reinterpret_cast<const char*>(binary.data()), static_cast<std::streamsize>(binary.size()));
            output.flush();
            if (!output.good()) {
                output.close();
                m_diskWritable = false;
                std::filesystem::remove(tempPath, ec);
                return;
            }
        }
        std::filesystem::rename(tempPath, finalPath, ec);
        if (ec) {
            m_diskWritable = false;
            std::filesystem::remove(tempPath, ec);
            return;
        }
        PruneDiskIfNeeded(sizeof(header) + binary.size());
    }

    void ProgramBinaryCache::RemoveFromDiskLocked(const ProgramBinaryKey& key) {
        if (m_diskDirectory.empty()) return;
        std::error_code ec;
        std::filesystem::remove(EntryFilePathLocked(key), ec);
    }

    void ProgramBinaryCache::PruneDiskIfNeeded(SizeT writtenBytes) {
        if (m_maxDiskBytes == 0 && m_maxDiskFiles == 0) return;
        m_diskBytes += writtenBytes;
        ++m_diskFiles;
        // Scan once on startup, periodically for other processes, or at a budget boundary.
        const auto fits = [&](SizeT files, SizeT bytes) {
            return (!m_maxDiskFiles || files <= m_maxDiskFiles) && (!m_maxDiskBytes || bytes <= m_maxDiskBytes);
        };
        if (m_writesSinceScan && m_writesSinceScan < 128 && fits(m_diskFiles, m_diskBytes)) {
            ++m_writesSinceScan;
            return;
        }
        struct FileRecord {
            std::filesystem::path path;
            SizeT size = 0;
            std::filesystem::file_time_type mtime{};
        };

        std::error_code ec;
        Vector<FileRecord> entries;
        SizeT totalBytes = 0;
        for (const auto& dirEntry : std::filesystem::directory_iterator(m_diskDirectory, ec)) {
            if (ec) break;
            if (!dirEntry.is_regular_file(ec) || ec) continue;
            const auto name = dirEntry.path().filename().string();
            if (name.size() != 37 || !name.ends_with(".mgpb") || name.find_first_not_of("0123456789abcdef") != 32)
                continue;
            const auto sz = dirEntry.file_size(ec);
            if (ec) continue;
            const auto mtime = dirEntry.last_write_time(ec);
            if (ec) continue;
            entries.push_back({dirEntry.path(), static_cast<SizeT>(sz), mtime});
            totalBytes += static_cast<SizeT>(sz);
        }
        m_diskFiles = entries.size();
        m_diskBytes = totalBytes;
        m_writesSinceScan = 1;
        if (fits(m_diskFiles, m_diskBytes)) return;

        std::sort(entries.begin(), entries.end(),
                  [](const FileRecord& a, const FileRecord& b) { return a.mtime < b.mtime; });
        // Leave space for a burst of new programs instead of scanning on every insertion.
        for (const auto& entry : entries) {
            if (fits(m_diskFiles + m_maxDiskFiles / 8, m_diskBytes + m_maxDiskBytes / 8)) break;
            std::filesystem::remove(entry.path, ec);
            if (!ec) {
                --m_diskFiles;
                m_diskBytes -= entry.size;
            }
        }
    }

    Bool ProgramBinaryCache::Lookup(const ProgramBinaryKey& key, GLenum& outFormat, Vector<Uint8>& outBinary) {
        std::lock_guard lock(m_mutex);
        const auto it = m_index.find(key);
        if (it != m_index.end()) {
            m_lru.splice(m_lru.begin(), m_lru, it->second);
            outFormat = it->second->format;
            outBinary = *it->second->binary;
            return true;
        }
        for (auto pending = m_pending.rbegin(); pending != m_pending.rend(); ++pending) {
            if (pending->key != key) continue;
            outFormat = pending->format;
            outBinary = *pending->binary;
            return true;
        }
        if (!ReadFromDiskLocked(key, outFormat, outBinary)) {
            return false;
        }
        if (outBinary.size() <= m_maxMemoryBytes) {
            InsertMemoryLocked({key, outFormat, MakeShared<Vector<Uint8>>(outBinary)});
        }
        return true;
    }

    void ProgramBinaryCache::Store(const ProgramBinaryKey& key, GLenum format, std::span<const Uint8> binary) {
        if (binary.empty() || binary.size() > kMaxSingleBinaryBytes) return;
        std::lock_guard lock(m_mutex);
        MemoryEntry entry{key, format, MakeShared<Vector<Uint8>>(binary.begin(), binary.end())};
        InsertMemoryLocked(entry);
        InitializeDirectoryLocked();
        // Keep the transient disk-write queue budget separate from the resident LRU cap so
        // startup shader bursts and single large binaries are not dropped before reaching disk.
        if (!m_diskWritable || m_diskDirectory.empty() || m_pending.size() >= 64 ||
            (!m_pending.empty() && m_pendingBytes + binary.size() > kMaxPendingWriteBytes))
            return;
        if (!m_writer.joinable()) {
            try {
                m_writer = std::thread(&ProgramBinaryCache::RunWriter, this);
            }
            catch (const std::system_error&) {
                return;
            }
        }
        m_pending.push_back(Move(entry));
        m_pendingBytes += binary.size();
        m_changed.notify_one();
    }

    void ProgramBinaryCache::Evict(const ProgramBinaryKey& key) {
        std::unique_lock lock(m_mutex);
        // Rejecting a binary must not drain unrelated uploads. Only the front entry
        // can be in flight, so queued writes for this key can be canceled directly.
        m_changed.wait(lock, [&] { return m_pending.empty() || m_pending.front().key != key; });
        std::erase_if(m_pending, [&](const MemoryEntry& entry) {
            if (entry.key != key) return false;
            m_pendingBytes -= entry.binary->size();
            return true;
        });
        const auto it = m_index.find(key);
        if (it != m_index.end()) {
            m_memoryBytes -= it->second->binary->size();
            m_lru.erase(it->second);
            m_index.erase(it);
        }
        RemoveFromDiskLocked(key);
    }

    Bool IsProgramBinaryCacheEnabled(ProgramBinaryCache& cache) {
        if (MG_Config::Features.ShaderTranslationCache == MG_Config::QuirkOverride::ForceOff) return false;
        if (MG_Config::Features.EsprytProgramBinaryCache == MG_Config::QuirkOverride::ForceOff) return false;
        return g_GLESCapabilities.NumProgramBinaryFormats > 0 && g_GLESFuncs.glProgramBinary != nullptr &&
               g_GLESFuncs.glGetProgramBinary != nullptr && g_GLESFuncs.glGetProgramiv != nullptr &&
               (MG_Config::Features.EsprytProgramBinaryCache == MG_Config::QuirkOverride::ForceOn ||
                cache.HasWritableDirectory());
    }

    Bool TryLoadCachedProgramBinary(GLuint backendProgramId, const ProgramBinaryKey& key, ProgramBinaryCache& cache) {
        if (backendProgramId == 0 || !IsProgramBinaryCacheEnabled(cache)) return false;

        GLenum format = 0;
        Vector<Uint8> binary;
        if (!cache.Lookup(key, format, binary) || binary.empty()) return false;

        if (!IsSupportedBinaryFormat(format)) {
            cache.Evict(key);
            return false;
        }

        DrainProgramBinaryErrors();
        g_GLESFuncs.glProgramBinary(backendProgramId, format, binary.data(), static_cast<GLsizei>(binary.size()));

        GLint linkStatus = GL_FALSE;
        g_GLESFuncs.glGetProgramiv(backendProgramId, GL_LINK_STATUS, &linkStatus);
        if (linkStatus == GL_TRUE) {
            return true;
        }

        DrainProgramBinaryErrors();
        cache.Evict(key);
        return false;
    }

    void SaveProgramBinaryToCache(GLuint backendProgramId, const ProgramBinaryKey& key, ProgramBinaryCache& cache) {
        if (backendProgramId == 0 || !IsProgramBinaryCacheEnabled(cache)) return;

        GLint binaryLength = 0;
        g_GLESFuncs.glGetProgramiv(backendProgramId, GL_PROGRAM_BINARY_LENGTH, &binaryLength);
        if (binaryLength <= 0 || static_cast<SizeT>(binaryLength) > ProgramBinaryCache::kMaxSingleBinaryBytes) {
            return;
        }

        Vector<Uint8> binary(static_cast<SizeT>(binaryLength));
        GLsizei writtenLength = 0;
        GLenum format = 0;
        DrainProgramBinaryErrors();
        g_GLESFuncs.glGetProgramBinary(backendProgramId, binaryLength, &writtenLength, &format, binary.data());
        if (writtenLength <= 0 || writtenLength > binaryLength || !IsSupportedBinaryFormat(format)) {
            DrainProgramBinaryErrors();
            return;
        }
        binary.resize(static_cast<SizeT>(writtenLength));
        cache.Store(key, format, binary);
    }
} // namespace MobileGL::MG_Backend::DirectGLES::PrgramImpl
