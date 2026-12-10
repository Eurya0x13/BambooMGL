// BambooMGL - MobileGL/MG_IntegrationTest/Harness/LibraryLog.h
// Copyright (c) 2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace MGITest::LibraryLog {

    inline std::string LibraryLogPath() {
        const char* path = std::getenv("MOBILEGL_LOG_FILE_PATH");
        return path == nullptr ? "" : path;
    }

    inline std::string ReadWholeFile(const std::string& path) {
        if (path.empty()) return {};
        std::ifstream file(path, std::ios::binary);
        if (!file.good()) return {};
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    inline std::string ReadFileSince(const std::string& path, std::uintmax_t offset) {
        if (path.empty()) return {};
        std::ifstream file(path, std::ios::binary);
        if (!file.good()) return {};
        file.seekg(static_cast<std::streamoff>(offset));
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    struct LogMark {
        std::uintmax_t offset = 0;
    };

    inline std::uintmax_t FileSizeOrZero(const std::string& path) {
        if (path.empty()) return 0;
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file.good()) return 0;
        const std::streamoff size = file.tellg();
        return size < 0 ? 0 : static_cast<std::uintmax_t>(size);
    }

    inline LogMark MarkLaneLog() {
        return LogMark{FileSizeOrZero(LibraryLogPath())};
    }

    inline std::string ReadLaneLogSince(const LogMark& mark) {
        return ReadFileSince(LibraryLogPath(), mark.offset);
    }

    inline std::string ReadLaneLog() {
        return ReadLaneLogSince(LogMark{});
    }

} // namespace MGITest::LibraryLog
