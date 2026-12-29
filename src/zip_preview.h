#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ZipEntryInfo {
    std::string name;
    uint64_t uncompressedSize = 0;
    uint64_t compressedSize = 0;
    bool isDirectory = false;
    bool isUtf8 = false;
};

struct ZipArchiveSummary {
    std::vector<ZipEntryInfo> entries;
    size_t totalDirs = 0;
    size_t totalFiles = 0;
    uint64_t totalUncompressed = 0;
    uint64_t totalCompressed = 0;
    bool truncated = false;
};

// Pure buffer parser (unit-testable on any OS) for ZIP / ZIP64 Central Directory.
bool ParseZipCentralDirectory(const unsigned char* eocdRegion, size_t eocdRegionSize,
                              uint64_t eocdRegionFileOffset, uint64_t fileSize,
                              uint64_t& outCdOffset, uint64_t& outCdSize, uint64_t& outTotalEntries);

bool ParseZipEntriesFromCentralDirectory(const unsigned char* cdData, size_t cdSize,
                                         size_t maxEntries, ZipArchiveSummary& outSummary);

// Reads only the EOCD and Central Directory from a ZIP file on disk (instant even for multi-GB archives!).
bool InspectZipFile(const std::wstring& filePath, size_t maxEntries, ZipArchiveSummary& outSummary);
