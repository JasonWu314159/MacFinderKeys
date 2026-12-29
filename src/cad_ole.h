#pragma once

#include <windows.h>
#include <string>
#include <utility>
#include <vector>

struct CadOlePreviewData {
    // Decoded 32-bit PARGB thumbnail pixels (top-down), if extracted from OLE storage
    std::vector<BYTE> pixels;
    UINT width = 0;
    UINT height = 0;

    // Key-value CAD iProperties / OLE metadata (e.g. 料號, 材質, 描述, 設計者...)
    std::vector<std::pair<std::wstring, std::wstring>> properties;

    bool HasThumbnail() const {
        return !pixels.empty() && width > 0 && height > 0;
    }
};

// Extracts embedded thumbnail and CAD metadata (Inventor iProperties / SolidWorks PreviewPNG / OLE SummaryInfo)
// directly from .ipt, .iam, .idw, .ipn, .sldprt, .sldasm, .slddrw without requiring CAD software installed.
bool ExtractCadOlePreview(const std::wstring& filePath, CadOlePreviewData& outData);

// Extracts AutoCAD DWG format version (AC1012..AC1032) and embedded PNG/BMP/WMF preview thumbnail
// directly from binary .dwg files without requiring AutoCAD installed.
bool ExtractDwgPreview(const std::wstring& filePath, CadOlePreviewData& outData);
