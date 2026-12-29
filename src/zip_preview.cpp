#include "zip_preview.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstring>

namespace {

uint16_t ReadU16LE(const unsigned char* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadU32LE(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadU64LE(const unsigned char* p) {
    return static_cast<uint64_t>(ReadU32LE(p)) |
           (static_cast<uint64_t>(ReadU32LE(p + 4)) << 32);
}

} // namespace

bool ParseZipCentralDirectory(const unsigned char* eocdRegion, size_t eocdRegionSize,
                              uint64_t eocdRegionFileOffset, uint64_t fileSize,
                              uint64_t& outCdOffset, uint64_t& outCdSize, uint64_t& outTotalEntries) {
    if (!eocdRegion || eocdRegionSize < 22) return false;

    // Scan backwards for EOCD signature 0x06054b50
    size_t eocdPos = static_cast<size_t>(-1);
    for (size_t i = eocdRegionSize - 22; ; --i) {
        if (eocdRegion[i] == 0x50 && eocdRegion[i + 1] == 0x4B &&
            eocdRegion[i + 2] == 0x05 && eocdRegion[i + 3] == 0x06) {
            uint16_t commentLen = ReadU16LE(eocdRegion + i + 20);
            if (i + 22 + commentLen == eocdRegionSize) {
                eocdPos = i;
                break;
            }
        }
        if (i == 0) break;
    }
    if (eocdPos == static_cast<size_t>(-1)) return false;

    uint16_t entries16 = ReadU16LE(eocdRegion + eocdPos + 10);
    uint32_t cdSize32 = ReadU32LE(eocdRegion + eocdPos + 12);
    uint32_t cdOff32 = ReadU32LE(eocdRegion + eocdPos + 16);

    outTotalEntries = entries16;
    outCdSize = cdSize32;
    outCdOffset = cdOff32;

    // Check ZIP64 EOCD Locator immediately preceding EOCD (20 bytes, sig 0x07064b50)
    if (eocdPos >= 20 &&
        eocdRegion[eocdPos - 20] == 0x50 && eocdRegion[eocdPos - 19] == 0x4B &&
        eocdRegion[eocdPos - 18] == 0x06 && eocdRegion[eocdPos - 17] == 0x07) {
        uint64_t zip64EocdOff = ReadU64LE(eocdRegion + eocdPos - 20 + 8);
        if (zip64EocdOff >= eocdRegionFileOffset) {
            size_t rel = static_cast<size_t>(zip64EocdOff - eocdRegionFileOffset);
            if (rel + 56 <= eocdRegionSize &&
                eocdRegion[rel] == 0x50 && eocdRegion[rel + 1] == 0x4B &&
                eocdRegion[rel + 2] == 0x06 && eocdRegion[rel + 3] == 0x06) {
                outTotalEntries = ReadU64LE(eocdRegion + rel + 32);
                outCdSize = ReadU64LE(eocdRegion + rel + 40);
                outCdOffset = ReadU64LE(eocdRegion + rel + 48);
            }
        }
    }

    if (outCdOffset > fileSize || outCdSize > fileSize - outCdOffset) {
        return false;
    }
    return true;
}

bool ParseZipEntriesFromCentralDirectory(const unsigned char* cdData, size_t cdSize,
                                         size_t maxEntries, ZipArchiveSummary& outSummary) {
    outSummary = ZipArchiveSummary{};
    if (!cdData) return false;

    size_t pos = 0;
    while (pos + 46 <= cdSize) {
        if (cdData[pos] != 0x50 || cdData[pos + 1] != 0x4B ||
            cdData[pos + 2] != 0x01 || cdData[pos + 3] != 0x02) {
            break;
        }

        uint16_t flags = ReadU16LE(cdData + pos + 8);
        uint64_t compSize = ReadU32LE(cdData + pos + 20);
        uint64_t uncompSize = ReadU32LE(cdData + pos + 24);
        uint16_t nameLen = ReadU16LE(cdData + pos + 28);
        uint16_t extraLen = ReadU16LE(cdData + pos + 30);
        uint16_t commentLen = ReadU16LE(cdData + pos + 32);

        size_t nextPos = pos + 46 + nameLen + extraLen + commentLen;
        if (nextPos > cdSize) break;

        // Parse ZIP64 extra field (header ID 0x0001) if sizes are 0xFFFFFFFF
        if (compSize == 0xFFFFFFFFULL || uncompSize == 0xFFFFFFFFULL) {
            size_t exPos = pos + 46 + nameLen;
            size_t exEnd = exPos + extraLen;
            while (exPos + 4 <= exEnd) {
                uint16_t hdrId = ReadU16LE(cdData + exPos);
                uint16_t dataSz = ReadU16LE(cdData + exPos + 2);
                exPos += 4;
                if (exPos + dataSz > exEnd) break;
                if (hdrId == 0x0001) {
                    size_t off = 0;
                    if (uncompSize == 0xFFFFFFFFULL && off + 8 <= dataSz) {
                        uncompSize = ReadU64LE(cdData + exPos + off);
                        off += 8;
                    }
                    if (compSize == 0xFFFFFFFFULL && off + 8 <= dataSz) {
                        compSize = ReadU64LE(cdData + exPos + off);
                    }
                    break;
                }
                exPos += dataSz;
            }
        }

        std::string name(reinterpret_cast<const char*>(cdData + pos + 46), nameLen);
        bool isDir = (!name.empty() && (name.back() == '/' || name.back() == '\\'));

        if (isDir) {
            ++outSummary.totalDirs;
        } else {
            ++outSummary.totalFiles;
            outSummary.totalUncompressed += uncompSize;
            outSummary.totalCompressed += compSize;
        }

        if (outSummary.entries.size() < maxEntries) {
            ZipEntryInfo info;
            info.name = std::move(name);
            info.uncompressedSize = uncompSize;
            info.compressedSize = compSize;
            info.isDirectory = isDir;
            info.isUtf8 = (flags & 0x0800) != 0;
            outSummary.entries.push_back(std::move(info));
        } else {
            outSummary.truncated = true;
        }

        pos = nextPos;
    }

    return (outSummary.totalFiles > 0 || outSummary.totalDirs > 0 || cdSize == 0);
}

#ifdef _WIN32
bool InspectZipFile(const std::wstring& filePath, size_t maxEntries, ZipArchiveSummary& outSummary) {
    outSummary = ZipArchiveSummary{};

    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER liSize = {};
    if (!GetFileSizeEx(hFile, &liSize) || liSize.QuadPart < 22) {
        CloseHandle(hFile);
        return false;
    }
    uint64_t fileSize = static_cast<uint64_t>(liSize.QuadPart);

    // Read tail (up to 66 KB) to locate EOCD + ZIP64 EOCD
    uint64_t tailSize = std::min<uint64_t>(fileSize, 66 * 1024);
    uint64_t tailOffset = fileSize - tailSize;
    std::vector<unsigned char> tailBuf(static_cast<size_t>(tailSize));

    LARGE_INTEGER seekPos = {};
    seekPos.QuadPart = static_cast<LONGLONG>(tailOffset);
    DWORD read = 0;
    if (!SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN) ||
        !ReadFile(hFile, tailBuf.data(), static_cast<DWORD>(tailBuf.size()), &read, nullptr) ||
        read < 22) {
        CloseHandle(hFile);
        return false;
    }

    uint64_t cdOffset = 0, cdSize = 0, totalEntries = 0;
    if (!ParseZipCentralDirectory(tailBuf.data(), read, tailOffset, fileSize, cdOffset, cdSize, totalEntries)) {
        CloseHandle(hFile);
        return false;
    }

    // Cap Central Directory read to 32 MB for safety
    if (cdSize > 32ULL * 1024 * 1024) {
        CloseHandle(hFile);
        return false;
    }

    std::vector<unsigned char> cdBuf(static_cast<size_t>(cdSize));
    if (cdSize > 0) {
        LARGE_INTEGER cdSeek = {};
        cdSeek.QuadPart = static_cast<LONGLONG>(cdOffset);
        if (!SetFilePointerEx(hFile, cdSeek, nullptr, FILE_BEGIN)) {
            CloseHandle(hFile);
            return false;
        }
        size_t offset = 0;
        while (offset < cdBuf.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(cdBuf.size() - offset, 4 * 1024 * 1024));
            DWORD got = 0;
            if (!ReadFile(hFile, cdBuf.data() + offset, chunk, &got, nullptr) || got == 0) {
                CloseHandle(hFile);
                return false;
            }
            offset += got;
        }
    }
    CloseHandle(hFile);

    return ParseZipEntriesFromCentralDirectory(cdBuf.data(), cdBuf.size(), maxEntries, outSummary);
}
#endif
