#include "cad_ole.h"

#include <objbase.h>
#include <ole2.h>
#include <propidl.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

// Autodesk Inventor Design Tracking Properties FMTID: {32853F0F-3444-11D1-9E93-0060B03C1CA6}
constexpr GUID kFmtidInventorDesignTracking = {
    0x32853F0F, 0x3444, 0x11D1, { 0x9E, 0x93, 0x00, 0x60, 0xB0, 0x3C, 0x1C, 0xA6 }
};

std::wstring AnsiToWide(const char* s) {
    if (!s || !*s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    UINT cp = CP_UTF8;
    if (n <= 0) {
        cp = CP_ACP;
        n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    }
    if (n <= 1) return L"";
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(cp, 0, s, -1, &out[0], n);
    return out;
}

std::wstring PropVariantToString(const PROPVARIANT& pv) {
    if (pv.vt == VT_LPWSTR && pv.pwszVal) {
        return pv.pwszVal;
    }
    if (pv.vt == VT_LPSTR && pv.pszVal) {
        return AnsiToWide(pv.pszVal);
    }
    if (pv.vt == VT_BSTR && pv.bstrVal) {
        return pv.bstrVal;
    }
    return L"";
}

bool DecodeImageBytesViaWIC(const BYTE* bytes, size_t size, CadOlePreviewData& outData) {
    if (!bytes || size < 16) return false;

    IStream* stream = SHCreateMemStream(bytes, static_cast<UINT>(size));
    if (!stream) return false;

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IWICImagingFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        stream->Release();
        return false;
    }

    IWICBitmapDecoder* decoder = nullptr;
    hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    bool ok = false;
    if (SUCCEEDED(hr) && decoder) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
            UINT w = 0, h = 0;
            frame->GetSize(&w, &h);
            if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                IWICFormatConverter* conv = nullptr;
                if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                    if (SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                                   WICBitmapPaletteTypeCustom))) {
                        UINT stride = w * 4;
                        outData.pixels.resize(static_cast<size_t>(stride) * h);
                        if (SUCCEEDED(conv->CopyPixels(nullptr, stride,
                                                       static_cast<UINT>(outData.pixels.size()),
                                                       outData.pixels.data()))) {
                            outData.width = w;
                            outData.height = h;
                            ok = true;
                        } else {
                            outData.pixels.clear();
                        }
                    }
                    conv->Release();
                }
            }
            frame->Release();
        }
        decoder->Release();
    }

    factory->Release();
    stream->Release();
    return ok;
}

bool DecodeDibBytes(const BYTE* dib, size_t dibSize, CadOlePreviewData& outData) {
    if (!dib || dibSize < sizeof(BITMAPINFOHEADER)) return false;

    BITMAPINFOHEADER bih = {};
    std::memcpy(&bih, dib, sizeof(BITMAPINFOHEADER));
    if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dibSize) return false;
    int w = bih.biWidth;
    int h = bih.biHeight < 0 ? -bih.biHeight : bih.biHeight;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;

    // Build a full BMP file in memory and hand it to WIC for rock-solid support of 8/16/24/32bpp & RLE DIBs
    DWORD colorEntries = bih.biClrUsed;
    if (colorEntries == 0 && bih.biBitCount <= 8) {
        colorEntries = 1u << bih.biBitCount;
    }
    DWORD maskBytes = (bih.biCompression == BI_BITFIELDS && bih.biSize == sizeof(BITMAPINFOHEADER)) ? 12 : 0;
    DWORD pixelOffset = sizeof(BITMAPFILEHEADER) + bih.biSize + colorEntries * 4 + maskBytes;

    std::vector<BYTE> bmp(sizeof(BITMAPFILEHEADER) + dibSize);
    BITMAPFILEHEADER bfh = {};
    bfh.bfType = 0x4D42; // "BM"
    bfh.bfSize = static_cast<DWORD>(bmp.size());
    bfh.bfOffBits = pixelOffset;
    std::memcpy(bmp.data(), &bfh, sizeof(bfh));
    std::memcpy(bmp.data() + sizeof(bfh), dib, dibSize);

    return DecodeImageBytesViaWIC(bmp.data(), bmp.size(), outData);
}

bool RenderMetafileToPixels(const BYTE* data, size_t size, bool isEnhanced, CadOlePreviewData& outData) {
    if (!data || size < 16) return false;

    constexpr int kDim = 512;
    HDC screenDC = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(screenDC);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kDim;
    bmi.bmiHeader.biHeight = -kDim; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        DeleteDC(memDC);
        ReleaseDC(nullptr, screenDC);
        return false;
    }

    HBITMAP oldBmp = static_cast<HBITMAP>(SelectObject(memDC, hBmp));
    // Light neutral CAD background for WMF/EMF previews (many Inventor WMF thumbnails use dark lines)
    RECT rc = { 0, 0, kDim, kDim };
    HBRUSH bgBr = CreateSolidBrush(RGB(240, 242, 246));
    FillRect(memDC, &rc, bgBr);
    DeleteObject(bgBr);

    bool ok = false;
    if (isEnhanced) {
        HENHMETAFILE hemf = SetEnhMetaFileBits(static_cast<UINT>(size), data);
        if (hemf) {
            if (PlayEnhMetaFile(memDC, hemf, &rc)) ok = true;
            DeleteEnhMetaFile(hemf);
        }
    } else {
        // CF_METAFILEPICT inside OLE CLIPDATA starts with 4 WORDs: mm, xExt, yExt, hMF (8 bytes)
        if (size > 8) {
            const WORD* hdr = reinterpret_cast<const WORD*>(data);
            WORD mm = hdr[0];
            WORD xExt = hdr[1];
            WORD yExt = hdr[2];
            HMETAFILE hmf = SetMetaFileBitsEx(static_cast<UINT>(size - 8), data + 8);
            if (hmf) {
                SaveDC(memDC);
                SetMapMode(memDC, mm ? mm : MM_ANISOTROPIC);
                if (xExt > 0 && yExt > 0) {
                    SetWindowOrgEx(memDC, 0, 0, nullptr);
                    SetWindowExtEx(memDC, xExt, yExt, nullptr);
                }
                SetViewportOrgEx(memDC, 0, 0, nullptr);
                SetViewportExtEx(memDC, kDim, kDim, nullptr);
                if (PlayMetaFile(memDC, hmf)) ok = true;
                RestoreDC(memDC, -1);
                DeleteMetaFile(hmf);
            }
        }
    }

    if (ok) {
        size_t byteCount = static_cast<size_t>(kDim) * kDim * 4;
        outData.pixels.resize(byteCount);
        std::memcpy(outData.pixels.data(), bits, byteCount);
        // Ensure opaque alpha channel
        for (size_t i = 3; i < byteCount; i += 4) {
            outData.pixels[i] = 255;
        }
        outData.width = kDim;
        outData.height = kDim;
    }

    SelectObject(memDC, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);
    return ok;
}

bool DecodeOleClipDataThumbnail(const CLIPDATA* clip, CadOlePreviewData& outData) {
    if (!clip || !clip->pClipData || clip->cbSize <= sizeof(ULONG)) return false;

    const BYTE* raw = clip->pClipData;
    size_t rawLen = clip->cbSize - sizeof(ULONG);

    // Check if there is an embedded PNG signature anywhere in the first 32 bytes
    for (size_t off = 0; off + 8 < rawLen && off <= 32; ++off) {
        if (raw[off] == 0x89 && raw[off + 1] == 'P' && raw[off + 2] == 'N' && raw[off + 3] == 'G') {
            if (DecodeImageBytesViaWIC(raw + off, rawLen - off, outData)) return true;
        }
    }

    // Standard Windows clipboard format tag (ulClipFmt == -1 / 0xFFFFFFFF)
    if (clip->ulClipFmt == -1L && rawLen > 4) {
        DWORD fmt = 0;
        std::memcpy(&fmt, raw, 4);
        const BYTE* payload = raw + 4;
        size_t payloadLen = rawLen - 4;

        if (fmt == CF_DIB || fmt == CF_DIBV5) {
            return DecodeDibBytes(payload, payloadLen, outData);
        }
        if (fmt == CF_ENHMETAFILE) {
            return RenderMetafileToPixels(payload, payloadLen, true, outData);
        }
        if (fmt == CF_METAFILEPICT) {
            return RenderMetafileToPixels(payload, payloadLen, false, outData);
        }
    }

    // Fallback: try decoding directly as DIB or WIC image
    if (DecodeDibBytes(raw, rawLen, outData)) return true;
    return DecodeImageBytesViaWIC(raw, rawLen, outData);
}

bool TryReadStoragePngStream(IStorage* stg, const wchar_t* streamName, CadOlePreviewData& outData) {
    if (!stg) return false;
    IStream* stream = nullptr;
    if (FAILED(stg->OpenStream(streamName, nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &stream)) || !stream) {
        return false;
    }

    STATSTG stat = {};
    bool ok = false;
    if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) &&
        stat.cbSize.QuadPart > 16 && stat.cbSize.QuadPart < 16 * 1024 * 1024) {
        std::vector<BYTE> buf(static_cast<size_t>(stat.cbSize.QuadPart));
        ULONG read = 0;
        if (SUCCEEDED(stream->Read(buf.data(), static_cast<ULONG>(buf.size()), &read)) && read > 16) {
            ok = DecodeImageBytesViaWIC(buf.data(), read, outData);
        }
    }
    stream->Release();
    return ok;
}

void AddPropertyIfNonEmpty(CadOlePreviewData& outData, const wchar_t* label, const std::wstring& val) {
    // Trim whitespace
    size_t start = val.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return;
    size_t end = val.find_last_not_of(L" \t\r\n");
    std::wstring trimmed = val.substr(start, end - start + 1);
    if (trimmed.empty()) return;

    for (const auto& kv : outData.properties) {
        if (kv.first == label) return; // avoid duplicates
    }
    outData.properties.emplace_back(label, trimmed);
}

} // namespace

bool ExtractCadOlePreview(const std::wstring& filePath, CadOlePreviewData& outData) {
    outData = CadOlePreviewData{};

    IStorage* pStg = nullptr;
    HRESULT hr = StgOpenStorageEx(filePath.c_str(),
                                  STGM_READ | STGM_SHARE_DENY_WRITE,
                                  STGFMT_STORAGE, 0, nullptr, nullptr,
                                  IID_IStorage, reinterpret_cast<void**>(&pStg));
    if (FAILED(hr) || !pStg) {
        hr = StgOpenStorageEx(filePath.c_str(),
                              STGM_READ | STGM_SHARE_DENY_NONE,
                              STGFMT_STORAGE, 0, nullptr, nullptr,
                              IID_IStorage, reinterpret_cast<void**>(&pStg));
    }
    if (FAILED(hr) || !pStg) {
        return false;
    }

    // 1. Try SolidWorks PreviewPNG stream first (crisp full-res PNG)
    TryReadStoragePngStream(pStg, L"PreviewPNG", outData);

    // 2. Query OLE Property Sets (SummaryInformation + Inventor Design Tracking Properties)
    IPropertySetStorage* pPropSetStg = nullptr;
    if (SUCCEEDED(pStg->QueryInterface(IID_IPropertySetStorage, reinterpret_cast<void**>(&pPropSetStg))) && pPropSetStg) {
        // 2a. Inventor Design Tracking Properties (Part Number, Material, Description, Project, Designer...)
        IPropertyStorage* pDesign = nullptr;
        if (SUCCEEDED(pPropSetStg->Open(kFmtidInventorDesignTracking, STGM_READ | STGM_SHARE_EXCLUSIVE, &pDesign)) && pDesign) {
            constexpr int kCount = 7;
            PROPSPEC specs[kCount] = {};
            const PROPID ids[kCount] = { 5, 29, 20, 7, 41, 42, 55 };
            const wchar_t* labels[kCount] = { L"料號", L"描述", L"材質", L"專案", L"設計者", L"工程師", L"備料編號" };
            for (int i = 0; i < kCount; ++i) {
                specs[i].ulKind = PRSPEC_PROPID;
                specs[i].propid = ids[i];
            }
            PROPVARIANT vals[kCount] = {};
            if (SUCCEEDED(pDesign->ReadMultiple(kCount, specs, vals))) {
                for (int i = 0; i < kCount; ++i) {
                    AddPropertyIfNonEmpty(outData, labels[i], PropVariantToString(vals[i]));
                    PropVariantClear(&vals[i]);
                }
            }
            pDesign->Release();
        }

        // 2b. Standard SummaryInformation (Thumbnail + Title/Author/Revision/Comments)
        IPropertyStorage* pSummary = nullptr;
        if (SUCCEEDED(pPropSetStg->Open(FMTID_SummaryInformation, STGM_READ | STGM_SHARE_EXCLUSIVE, &pSummary)) && pSummary) {
            constexpr int kSumCount = 5;
            PROPSPEC specs[kSumCount] = {};
            specs[0].ulKind = PRSPEC_PROPID; specs[0].propid = PIDSI_THUMBNAIL;
            specs[1].ulKind = PRSPEC_PROPID; specs[1].propid = PIDSI_TITLE;
            specs[2].ulKind = PRSPEC_PROPID; specs[2].propid = PIDSI_AUTHOR;
            specs[3].ulKind = PRSPEC_PROPID; specs[3].propid = PIDSI_REVNUMBER;
            specs[4].ulKind = PRSPEC_PROPID; specs[4].propid = PIDSI_COMMENTS;

            PROPVARIANT vals[kSumCount] = {};
            if (SUCCEEDED(pSummary->ReadMultiple(kSumCount, specs, vals))) {
                if (!outData.HasThumbnail() && vals[0].vt == VT_CF && vals[0].pclipdata) {
                    DecodeOleClipDataThumbnail(vals[0].pclipdata, outData);
                }
                AddPropertyIfNonEmpty(outData, L"標題", PropVariantToString(vals[1]));
                AddPropertyIfNonEmpty(outData, L"作者", PropVariantToString(vals[2]));
                AddPropertyIfNonEmpty(outData, L"版本", PropVariantToString(vals[3]));
                AddPropertyIfNonEmpty(outData, L"備註", PropVariantToString(vals[4]));

                for (int i = 0; i < kSumCount; ++i) {
                    PropVariantClear(&vals[i]);
                }
            }
            pSummary->Release();
        }

        pPropSetStg->Release();
    }

    pStg->Release();
    return outData.HasThumbnail() || !outData.properties.empty();
}

namespace {

uint32_t ReadDwgU32(const BYTE* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::wstring MapDwgVersionCode(const char code[6]) {
    if (std::memcmp(code, "AC1032", 6) == 0) return L"AutoCAD 2018–2026 (AC1032)";
    if (std::memcmp(code, "AC1027", 6) == 0) return L"AutoCAD 2013–2017 (AC1027)";
    if (std::memcmp(code, "AC1024", 6) == 0) return L"AutoCAD 2010–2012 (AC1024)";
    if (std::memcmp(code, "AC1021", 6) == 0) return L"AutoCAD 2007–2009 (AC1021)";
    if (std::memcmp(code, "AC1018", 6) == 0) return L"AutoCAD 2004–2006 (AC1018)";
    if (std::memcmp(code, "AC1015", 6) == 0) return L"AutoCAD 2000–2002 (AC1015)";
    if (std::memcmp(code, "AC1014", 6) == 0) return L"AutoCAD R14 (AC1014)";
    if (std::memcmp(code, "AC1012", 6) == 0) return L"AutoCAD R13 (AC1012)";
    if (std::memcmp(code, "AC10", 4) == 0) {
        char buf[7] = {};
        std::memcpy(buf, code, 6);
        return L"AutoCAD DWG (" + AnsiToWide(buf) + L")";
    }
    return L"";
}

bool ParseDwgPreviewBlock(const BYTE* buf, size_t bufSize, size_t sentinelPos, uint64_t fileBaseOffset, CadOlePreviewData& outData) {
    // Layout starting at sentinelPos:
    // [0..15]  16-byte Preview Start Sentinel
    // [16..19] uint32 overallSize
    // [20]     uint8 numImages
    // [21..]   numImages * (uint8 code, uint32 startAddr, uint32 size)
    if (sentinelPos + 21 > bufSize) return false;
    uint8_t numImages = buf[sentinelPos + 20];
    if (numImages == 0 || numImages > 16) return false;
    size_t tableEnd = sentinelPos + 21 + static_cast<size_t>(numImages) * 9;
    if (tableEnd > bufSize) return false;

    // Priority: code 6 (PNG) > code 2 (BMP DIB) > code 3 (WMF)
    const uint8_t preferredOrder[3] = { 6, 2, 3 };
    for (uint8_t targetCode : preferredOrder) {
        for (uint8_t i = 0; i < numImages; ++i) {
            size_t entry = sentinelPos + 21 + static_cast<size_t>(i) * 9;
            uint8_t imgCode = buf[entry];
            if (imgCode != targetCode) continue;

            uint32_t imgOffset = ReadDwgU32(buf + entry + 1);
            uint32_t imgSize = ReadDwgU32(buf + entry + 5);
            if (imgSize < 16 || imgSize > 16 * 1024 * 1024) continue;

            // imgOffset is an absolute file offset; compute relative index into our buffer
            if (imgOffset >= fileBaseOffset) {
                size_t rel = static_cast<size_t>(imgOffset - fileBaseOffset);
                if (rel + imgSize <= bufSize) {
                    const BYTE* payload = buf + rel;
                    if (imgCode == 6 && DecodeImageBytesViaWIC(payload, imgSize, outData)) return true;
                    if (imgCode == 2 && DecodeDibBytes(payload, imgSize, outData)) return true;
                    if (imgCode == 3 && RenderMetafileToPixels(payload, imgSize, false, outData)) return true;
                }
            }
            // Fallback: some DWG writers store thumbnail payload immediately after header table
            if (tableEnd + imgSize <= bufSize) {
                const BYTE* payload = buf + tableEnd;
                if (imgCode == 6 && DecodeImageBytesViaWIC(payload, imgSize, outData)) return true;
                if (imgCode == 2 && DecodeDibBytes(payload, imgSize, outData)) return true;
            }
        }
    }
    return false;
}

} // namespace

bool ExtractDwgPreview(const std::wstring& filePath, CadOlePreviewData& outData) {
    outData = CadOlePreviewData{};

    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER liSize = {};
    if (!GetFileSizeEx(hFile, &liSize) || liSize.QuadPart < 32) {
        CloseHandle(hFile);
        return false;
    }
    uint64_t fileSize = static_cast<uint64_t>(liSize.QuadPart);

    BYTE header[32] = {};
    DWORD read = 0;
    if (!ReadFile(hFile, header, sizeof(header), &read, nullptr) || read < 24) {
        CloseHandle(hFile);
        return false;
    }

    std::wstring verStr = MapDwgVersionCode(reinterpret_cast<const char*>(header));
    if (verStr.empty()) {
        CloseHandle(hFile);
        return false;
    }
    AddPropertyIfNonEmpty(outData, L"DWG 版本", verStr);

    // DWG preview image address sits at file offset 0x0D (uint32 LE)
    static const BYTE kSentinel[16] = {
        0x1F, 0x25, 0x6D, 0x07, 0xD4, 0x36, 0x28, 0x28,
        0x9D, 0x57, 0xCA, 0x3F, 0x9D, 0x44, 0x10, 0x2B
    };

    uint32_t previewAddr = ReadDwgU32(header + 0x0D);
    if (previewAddr >= 24 && previewAddr < fileSize) {
        uint64_t toRead = std::min<uint64_t>(fileSize - previewAddr, 4 * 1024 * 1024);
        std::vector<BYTE> chunk(static_cast<size_t>(toRead));
        LARGE_INTEGER seekPos = {};
        seekPos.QuadPart = static_cast<LONGLONG>(previewAddr);
        if (SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN)) {
            DWORD chunkRead = 0;
            if (ReadFile(hFile, chunk.data(), static_cast<DWORD>(chunk.size()), &chunkRead, nullptr) && chunkRead >= 21) {
                if (std::memcmp(chunk.data(), kSentinel, 16) == 0) {
                    ParseDwgPreviewBlock(chunk.data(), chunkRead, 0, previewAddr, outData);
                }
            }
        }
    }

    // Fallback scan first 4 MB for the 16-byte Preview Sentinel if header offset didn't match
    if (!outData.HasThumbnail()) {
        uint64_t scanSize = std::min<uint64_t>(fileSize, 4 * 1024 * 1024);
        std::vector<BYTE> scanBuf(static_cast<size_t>(scanSize));
        LARGE_INTEGER zero = {};
        SetFilePointerEx(hFile, zero, nullptr, FILE_BEGIN);
        DWORD scanRead = 0;
        if (ReadFile(hFile, scanBuf.data(), static_cast<DWORD>(scanBuf.size()), &scanRead, nullptr) && scanRead > 32) {
            for (size_t i = 0; i + 21 < scanRead; ++i) {
                if (scanBuf[i] == kSentinel[0] && std::memcmp(scanBuf.data() + i, kSentinel, 16) == 0) {
                    if (ParseDwgPreviewBlock(scanBuf.data(), scanRead, i, 0, outData)) {
                        break;
                    }
                }
            }
        }
    }

    CloseHandle(hFile);
    return true;
}
