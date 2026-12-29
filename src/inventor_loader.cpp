#include "inventor_loader.h"
#include "resource.h"

#include <oleauto.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <vector>

namespace {

constexpr UINT kMsgLoadInventor = WM_USER + 201;
constexpr size_t kMaxInventorTris = 1500000;
constexpr int kMaxAssemblyDepth = 20;
constexpr float kCmToMm = 10.0f;

// Explicit CLSID for Inventor.ApprenticeServer fallback
// {C343ED84-A129-11D3-B799-0060B0F159EF}
constexpr CLSID kClsidApprenticeServer = {
    0xC343ED84, 0xA129, 0x11D3, { 0xB7, 0x99, 0x00, 0x60, 0xB0, 0xF1, 0x59, 0xEF }
};

struct ColorRGB {
    float r;
    float g;
    float b;
};

// Muted metallic CAD palette for visually distinguishing assembly parts
constexpr ColorRGB kPartPalette[] = {
    { 0.58f, 0.72f, 0.86f }, // steel blue
    { 0.74f, 0.77f, 0.81f }, // brushed silver
    { 0.49f, 0.71f, 0.74f }, // slate teal
    { 0.80f, 0.71f, 0.56f }, // warm bronze/brass
    { 0.58f, 0.65f, 0.78f }, // cool cobalt
    { 0.63f, 0.75f, 0.65f }, // sage alloy
    { 0.76f, 0.64f, 0.62f }, // muted copper
    { 0.66f, 0.66f, 0.72f }, // anodized pewter
};

struct Mat4 {
    double m[4][4];
    static Mat4 Identity() {
        Mat4 r = {};
        r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0;
        return r;
    }
};

struct LoadRequest {
    uint64_t requestId = 0;
    std::wstring filePath;
    HWND notifyHwnd = nullptr;
};

HANDLE g_workerThread = nullptr;
DWORD g_workerThreadId = 0;
HANDLE g_workerReadyEvent = nullptr;
volatile LONG64 g_latestReqId = 0;

// Cached on the worker STA thread only
IDispatch* g_apprentice = nullptr;

inline bool IsCanceled(uint64_t reqId) {
    return static_cast<uint64_t>(InterlockedCompareExchange64(&g_latestReqId, 0, 0)) != reqId;
}

bool HasExtensionNoCase(const std::wstring& path, const wchar_t* ext) {
    size_t extLen = wcslen(ext);
    if (path.size() < extLen) return false;
    return _wcsicmp(path.c_str() + path.size() - extLen, ext) == 0;
}

HRESULT GetDispId(IDispatch* disp, const wchar_t* name, DISPID& outId) {
    if (!disp || !name) return E_POINTER;
    LPOLESTR member = const_cast<LPOLESTR>(name);
    return disp->GetIDsOfNames(IID_NULL, &member, 1, LOCALE_USER_DEFAULT, &outId);
}

HRESULT DispGetProp(IDispatch* disp, const wchar_t* name, VARIANT* outVar) {
    if (!outVar) return E_POINTER;
    VariantInit(outVar);
    DISPID id = DISPID_UNKNOWN;
    HRESULT hr = GetDispId(disp, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp = {};
    return disp->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, outVar, nullptr, nullptr);
}

HRESULT DispPutProp(IDispatch* disp, const wchar_t* name, VARIANT* val) {
    if (!val) return E_POINTER;
    DISPID id = DISPID_UNKNOWN;
    HRESULT hr = GetDispId(disp, name, id);
    if (FAILED(hr)) return hr;
    DISPID putId = DISPID_PROPERTYPUT;
    DISPPARAMS dp = {};
    dp.cArgs = 1;
    dp.rgvarg = val;
    dp.cNamedArgs = 1;
    dp.rgdispidNamedArgs = &putId;
    return disp->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &dp, nullptr, nullptr, nullptr);
}

HRESULT DispGetPropWithArgs(IDispatch* disp, const wchar_t* name, VARIANT* argsRtl, UINT argCount, VARIANT* outVar) {
    if (!outVar) return E_POINTER;
    VariantInit(outVar);
    DISPID id = DISPID_UNKNOWN;
    HRESULT hr = GetDispId(disp, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp = {};
    dp.rgvarg = argsRtl;
    dp.cArgs = argCount;
    return disp->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, outVar, nullptr, nullptr);
}

HRESULT DispCallMethod(IDispatch* disp, const wchar_t* name, VARIANT* argsRtl, UINT argCount, VARIANT* outVar) {
    if (outVar) VariantInit(outVar);
    DISPID id = DISPID_UNKNOWN;
    HRESULT hr = GetDispId(disp, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp = {};
    dp.rgvarg = argsRtl;
    dp.cArgs = argCount;
    return disp->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &dp, outVar, nullptr, nullptr);
}

HRESULT DispGetIndexed(IDispatch* disp, const wchar_t* name, LONG index1Based, VARIANT* outVar) {
    VARIANT arg;
    VariantInit(&arg);
    arg.vt = VT_I4;
    arg.lVal = index1Based;
    return DispGetPropWithArgs(disp, name, &arg, 1, outVar);
}

IDispatch* GetDispatchProp(IDispatch* disp, const wchar_t* name) {
    VARIANT v;
    if (FAILED(DispGetProp(disp, name, &v))) return nullptr;
    IDispatch* res = nullptr;
    if (v.vt == VT_DISPATCH && v.pdispVal) {
        res = v.pdispVal;
        res->AddRef();
    }
    VariantClear(&v);
    return res;
}

bool GetBoolProp(IDispatch* disp, const wchar_t* name, bool defaultVal) {
    VARIANT v;
    if (FAILED(DispGetProp(disp, name, &v))) return defaultVal;
    bool res = defaultVal;
    if (v.vt == VT_BOOL) {
        res = (v.boolVal != VARIANT_FALSE);
    }
    VariantClear(&v);
    return res;
}

LONG GetLongProp(IDispatch* disp, const wchar_t* name, LONG defaultVal) {
    VARIANT v;
    if (FAILED(DispGetProp(disp, name, &v))) return defaultVal;
    LONG res = defaultVal;
    if (v.vt == VT_I4) res = v.lVal;
    else if (v.vt == VT_I2) res = v.iVal;
    else if (v.vt == VT_UI4) res = static_cast<LONG>(v.ulVal);
    VariantClear(&v);
    return res;
}

bool ReadMatrix4x4(IDispatch* matrixDisp, Mat4& outMat) {
    outMat = Mat4::Identity();
    if (!matrixDisp) return false;
    bool anyOk = false;
    for (LONG row = 1; row <= 4; ++row) {
        for (LONG col = 1; col <= 4; ++col) {
            // DISPPARAMS args are right-to-left: Cell(row, col)
            VARIANT args[2];
            VariantInit(&args[0]);
            VariantInit(&args[1]);
            args[0].vt = VT_I4; args[0].lVal = col;
            args[1].vt = VT_I4; args[1].lVal = row;

            VARIANT v;
            HRESULT hr = DispGetPropWithArgs(matrixDisp, L"Cell", args, 2, &v);
            if (FAILED(hr)) {
                hr = DispCallMethod(matrixDisp, L"Cell", args, 2, &v);
            }
            if (SUCCEEDED(hr)) {
                if (v.vt == VT_R8) { outMat.m[row - 1][col - 1] = v.dblVal; anyOk = true; }
                else if (v.vt == VT_R4) { outMat.m[row - 1][col - 1] = v.fltVal; anyOk = true; }
                VariantClear(&v);
            }
        }
    }
    return anyOk;
}

Mat4 MultiplyMat4(const Mat4& a, const Mat4& b) {
    Mat4 r = {};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
            r.m[i][j] = s;
        }
    }
    return r;
}

void TransformPoint(const Mat4& mat, double x, double y, double z, float& ox, float& oy, float& oz) {
    double tx = mat.m[0][0] * x + mat.m[0][1] * y + mat.m[0][2] * z + mat.m[0][3];
    double ty = mat.m[1][0] * x + mat.m[1][1] * y + mat.m[1][2] * z + mat.m[1][3];
    double tz = mat.m[2][0] * x + mat.m[2][1] * y + mat.m[2][2] * z + mat.m[2][3];
    ox = static_cast<float>(tx * kCmToMm);
    oy = static_cast<float>(ty * kCmToMm);
    oz = static_cast<float>(tz * kCmToMm);
}

void TransformNormal(const Mat4& mat, double nx, double ny, double nz, float& ox, float& oy, float& oz) {
    double tx = mat.m[0][0] * nx + mat.m[0][1] * ny + mat.m[0][2] * nz;
    double ty = mat.m[1][0] * nx + mat.m[1][1] * ny + mat.m[1][2] * nz;
    double tz = mat.m[2][0] * nx + mat.m[2][1] * ny + mat.m[2][2] * nz;
    double len = std::sqrt(tx * tx + ty * ty + tz * tz);
    if (len > 1e-12) {
        tx /= len; ty /= len; tz /= len;
    } else {
        tx = 0.0; ty = 0.0; tz = 1.0;
    }
    ox = static_cast<float>(tx);
    oy = static_cast<float>(ty);
    oz = static_cast<float>(tz);
}

bool ReadSafeArrayDoubles(SAFEARRAY* sa, std::vector<double>& out) {
    out.clear();
    if (!sa) return false;
    LONG lbound = 0, ubound = -1;
    if (FAILED(SafeArrayGetLBound(sa, 1, &lbound)) || FAILED(SafeArrayGetUBound(sa, 1, &ubound)) || ubound < lbound) {
        return false;
    }
    size_t count = static_cast<size_t>(ubound - lbound + 1);
    VARTYPE vt = VT_EMPTY;
    SafeArrayGetVartype(sa, &vt);

    void* data = nullptr;
    if (FAILED(SafeArrayAccessData(sa, &data)) || !data) return false;

    out.resize(count);
    if (vt == VT_R4) {
        const float* fptr = static_cast<const float*>(data);
        for (size_t i = 0; i < count; ++i) out[i] = static_cast<double>(fptr[i]);
    } else if (vt == VT_R8) {
        const double* dptr = static_cast<const double*>(data);
        for (size_t i = 0; i < count; ++i) out[i] = dptr[i];
    } else {
        SafeArrayUnaccessData(sa);
        out.clear();
        return false;
    }
    SafeArrayUnaccessData(sa);
    return true;
}

bool ReadSafeArrayInts(SAFEARRAY* sa, std::vector<LONG>& out) {
    out.clear();
    if (!sa) return false;
    LONG lbound = 0, ubound = -1;
    if (FAILED(SafeArrayGetLBound(sa, 1, &lbound)) || FAILED(SafeArrayGetUBound(sa, 1, &ubound)) || ubound < lbound) {
        return false;
    }
    size_t count = static_cast<size_t>(ubound - lbound + 1);
    VARTYPE vt = VT_EMPTY;
    SafeArrayGetVartype(sa, &vt);

    void* data = nullptr;
    if (FAILED(SafeArrayAccessData(sa, &data)) || !data) return false;

    out.resize(count);
    if (vt == VT_I4 || vt == VT_INT) {
        const LONG* ptr = static_cast<const LONG*>(data);
        for (size_t i = 0; i < count; ++i) out[i] = ptr[i];
    } else if (vt == VT_I2) {
        const SHORT* ptr = static_cast<const SHORT*>(data);
        for (size_t i = 0; i < count; ++i) out[i] = ptr[i];
    } else if (vt == VT_UI4 || vt == VT_UINT) {
        const ULONG* ptr = static_cast<const ULONG*>(data);
        for (size_t i = 0; i < count; ++i) out[i] = static_cast<LONG>(ptr[i]);
    } else {
        SafeArrayUnaccessData(sa);
        out.clear();
        return false;
    }
    SafeArrayUnaccessData(sa);
    return true;
}

bool QueryExistingTolerances(IDispatch* body, std::vector<double>& outTols) {
    outTols.clear();
    LONG tolCount = 0;
    SAFEARRAY* saTols = nullptr;

    VARIANT args[2];
    VariantInit(&args[0]);
    VariantInit(&args[1]);
    args[1].vt = VT_I4 | VT_BYREF;
    args[1].plVal = &tolCount;
    args[0].vt = VT_ARRAY | VT_R8 | VT_BYREF;
    args[0].pparray = &saTols;

    HRESULT hr = DispCallMethod(body, L"GetExistingFacetTolerances", args, 2, nullptr);
    if (hr == DISP_E_TYPEMISMATCH) {
        if (saTols) { SafeArrayDestroy(saTols); saTols = nullptr; }
        VARIANT vTols;
        VariantInit(&vTols);
        args[0].vt = VT_VARIANT | VT_BYREF;
        args[0].pvarVal = &vTols;
        hr = DispCallMethod(body, L"GetExistingFacetTolerances", args, 2, nullptr);
        if (SUCCEEDED(hr) && (vTols.vt & VT_ARRAY) && vTols.parray) {
            ReadSafeArrayDoubles(vTols.parray, outTols);
        }
        VariantClear(&vTols);
        return !outTols.empty();
    }

    if (SUCCEEDED(hr) && saTols) {
        ReadSafeArrayDoubles(saTols, outTols);
    }
    if (saTols) SafeArrayDestroy(saTols);
    return !outTols.empty();
}

bool CallFacetMethod(IDispatch* body, const wchar_t* methodName, double tolValue,
                     LONG& outVertCount, LONG& outFacetCount,
                     std::vector<double>& outVerts,
                     std::vector<double>& outNorms,
                     std::vector<LONG>& outIndices) {
    outVertCount = 0;
    outFacetCount = 0;
    outVerts.clear();
    outNorms.clear();
    outIndices.clear();

    SAFEARRAY* saVerts = nullptr;
    SAFEARRAY* saNorms = nullptr;
    SAFEARRAY* saIndices = nullptr;

    // DISPPARAMS args are ordered right-to-left:
    // Method(tol, VertexCount, FacetCount, VertexCoordinates, NormalVectors, VertexIndices)
    VARIANT args[6];
    for (int i = 0; i < 6; ++i) VariantInit(&args[i]);
    args[5].vt = VT_R8;
    args[5].dblVal = tolValue;
    args[4].vt = VT_I4 | VT_BYREF;
    args[4].plVal = &outVertCount;
    args[3].vt = VT_I4 | VT_BYREF;
    args[3].plVal = &outFacetCount;
    args[2].vt = VT_ARRAY | VT_R8 | VT_BYREF;
    args[2].pparray = &saVerts;
    args[1].vt = VT_ARRAY | VT_R8 | VT_BYREF;
    args[1].pparray = &saNorms;
    args[0].vt = VT_ARRAY | VT_I4 | VT_BYREF;
    args[0].pparray = &saIndices;

    HRESULT hr = DispCallMethod(body, methodName, args, 6, nullptr);
    if (hr == DISP_E_TYPEMISMATCH) {
        if (saVerts) { SafeArrayDestroy(saVerts); saVerts = nullptr; }
        if (saNorms) { SafeArrayDestroy(saNorms); saNorms = nullptr; }
        if (saIndices) { SafeArrayDestroy(saIndices); saIndices = nullptr; }

        VARIANT vVerts, vNorms, vIndices;
        VariantInit(&vVerts);
        VariantInit(&vNorms);
        VariantInit(&vIndices);
        args[2].vt = VT_VARIANT | VT_BYREF; args[2].pvarVal = &vVerts;
        args[1].vt = VT_VARIANT | VT_BYREF; args[1].pvarVal = &vNorms;
        args[0].vt = VT_VARIANT | VT_BYREF; args[0].pvarVal = &vIndices;

        hr = DispCallMethod(body, methodName, args, 6, nullptr);
        if (SUCCEEDED(hr) && outFacetCount > 0 && outVertCount > 0) {
            if ((vVerts.vt & VT_ARRAY) && vVerts.parray) ReadSafeArrayDoubles(vVerts.parray, outVerts);
            if ((vNorms.vt & VT_ARRAY) && vNorms.parray) ReadSafeArrayDoubles(vNorms.parray, outNorms);
            if ((vIndices.vt & VT_ARRAY) && vIndices.parray) ReadSafeArrayInts(vIndices.parray, outIndices);
        }
        VariantClear(&vVerts);
        VariantClear(&vNorms);
        VariantClear(&vIndices);
        return outFacetCount > 0 && !outVerts.empty() && outIndices.size() >= 3;
    }

    if (SUCCEEDED(hr) && outFacetCount > 0 && outVertCount > 0) {
        if (saVerts) ReadSafeArrayDoubles(saVerts, outVerts);
        if (saNorms) ReadSafeArrayDoubles(saNorms, outNorms);
        if (saIndices) ReadSafeArrayInts(saIndices, outIndices);
    }
    if (saVerts) SafeArrayDestroy(saVerts);
    if (saNorms) SafeArrayDestroy(saNorms);
    if (saIndices) SafeArrayDestroy(saIndices);
    return outFacetCount > 0 && !outVerts.empty() && outIndices.size() >= 3;
}

bool ExtractBodyFacets(IDispatch* body, const Mat4& xform, bool isAssembly, bool usePerPartColor,
                       size_t colorIndex, uint64_t reqId, CadModel& model) {
    if (!body || IsCanceled(reqId) || model.triangleCount >= kMaxInventorTris) return false;
    if (!GetBoolProp(body, L"Visible", true)) return false;

    std::vector<double> tols;
    QueryExistingTolerances(body, tols);

    // Filter to positive tolerances and sort ascending (finest first)
    std::vector<double> posTols;
    for (double t : tols) {
        if (std::isfinite(t) && t > 0.0) posTols.push_back(t);
    }
    std::sort(posTols.begin(), posTols.end());

    LONG vCount = 0, fCount = 0;
    std::vector<double> verts, norms;
    std::vector<LONG> indices;
    bool gotFacets = false;

    if (!posTols.empty()) {
        // Finest tolerance for .ipt parts; slightly coarser for large .iam assemblies to stay snappy
        size_t pickIdx = 0;
        if (isAssembly && posTols.size() >= 2) {
            pickIdx = posTols.size() / 2;
        }
        gotFacets = CallFacetMethod(body, L"GetExistingFacets", posTols[pickIdx], vCount, fCount, verts, norms, indices);
        if (!gotFacets && pickIdx != 0) {
            gotFacets = CallFacetMethod(body, L"GetExistingFacets", posTols[0], vCount, fCount, verts, norms, indices);
        }
    }

    if (!gotFacets) {
        double calcTolCm = isAssembly ? 0.1 : 0.05;
        gotFacets = CallFacetMethod(body, L"CalculateFacets", calcTolCm, vCount, fCount, verts, norms, indices);
    }

    if (!gotFacets || vCount <= 0 || verts.size() < static_cast<size_t>(vCount) * 3) {
        return false;
    }

    // Inventor VertexIndices are 1-based; defensively detect 0-based arrays
    bool zeroBased = false;
    for (LONG idx : indices) {
        if (idx == 0) { zeroBased = true; break; }
    }

    const bool hasNormals = (norms.size() >= static_cast<size_t>(vCount) * 3);
    const ColorRGB col = kPartPalette[colorIndex % (sizeof(kPartPalette) / sizeof(kPartPalette[0]))];

    size_t triAvailable = indices.size() / 3;
    size_t remaining = (model.triangleCount < kMaxInventorTris) ? (kMaxInventorTris - model.triangleCount) : 0;
    size_t triToAdd = std::min(triAvailable, remaining);

    model.triPositions.reserve(model.triPositions.size() + triToAdd * 9);
    model.triNormals.reserve(model.triNormals.size() + triToAdd * 9);
    if (usePerPartColor) {
        model.triColors.reserve(model.triColors.size() + triToAdd * 9);
    }

    bool addedAny = false;
    for (size_t t = 0; t < triToAdd; ++t) {
        LONG i0 = zeroBased ? indices[t * 3 + 0] : (indices[t * 3 + 0] - 1);
        LONG i1 = zeroBased ? indices[t * 3 + 1] : (indices[t * 3 + 1] - 1);
        LONG i2 = zeroBased ? indices[t * 3 + 2] : (indices[t * 3 + 2] - 1);
        if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= vCount || i1 >= vCount || i2 >= vCount) continue;

        float px[3], py[3], pz[3];
        float nx[3], ny[3], nz[3];
        const LONG triIdx[3] = { i0, i1, i2 };

        for (int k = 0; k < 3; ++k) {
            size_t base = static_cast<size_t>(triIdx[k]) * 3;
            TransformPoint(xform, verts[base], verts[base + 1], verts[base + 2], px[k], py[k], pz[k]);
        }

        if (hasNormals) {
            for (int k = 0; k < 3; ++k) {
                size_t base = static_cast<size_t>(triIdx[k]) * 3;
                TransformNormal(xform, norms[base], norms[base + 1], norms[base + 2], nx[k], ny[k], nz[k]);
            }
        } else {
            // Compute geometric face normal
            float ax = px[1] - px[0], ay = py[1] - py[0], az = pz[1] - pz[0];
            float bx = px[2] - px[0], by = py[2] - py[0], bz = pz[2] - pz[0];
            float cx = ay * bz - az * by;
            float cy = az * bx - ax * bz;
            float cz = ax * by - ay * bx;
            float len = std::sqrt(cx * cx + cy * cy + cz * cz);
            if (len > 1e-12f) { cx /= len; cy /= len; cz /= len; }
            else { cx = 0.0f; cy = 0.0f; cz = 1.0f; }
            for (int k = 0; k < 3; ++k) { nx[k] = cx; ny[k] = cy; nz[k] = cz; }
        }

        for (int k = 0; k < 3; ++k) {
            if (!std::isfinite(px[k]) || !std::isfinite(py[k]) || !std::isfinite(pz[k])) goto skip_tri;
        }

        for (int k = 0; k < 3; ++k) {
            model.triPositions.push_back(px[k]);
            model.triPositions.push_back(py[k]);
            model.triPositions.push_back(pz[k]);
            model.triNormals.push_back(nx[k]);
            model.triNormals.push_back(ny[k]);
            model.triNormals.push_back(nz[k]);
            if (usePerPartColor) {
                model.triColors.push_back(col.r);
                model.triColors.push_back(col.g);
                model.triColors.push_back(col.b);
            }
        }
        ++model.triangleCount;
        addedAny = true;
    skip_tri:
        ;
    }

    return addedAny;
}

size_t ExtractSurfaceBodiesCollection(IDispatch* bodiesDisp, const Mat4& xform, bool isAssembly,
                                      bool usePerPartColor, size_t colorIndex,
                                      uint64_t reqId, CadModel& model) {
    if (!bodiesDisp || IsCanceled(reqId)) return 0;
    LONG count = GetLongProp(bodiesDisp, L"Count", 0);
    size_t extractedBodies = 0;

    for (LONG i = 1; i <= count; ++i) {
        if (IsCanceled(reqId) || model.triangleCount >= kMaxInventorTris) break;
        VARIANT vBody;
        if (FAILED(DispGetIndexed(bodiesDisp, L"Item", i, &vBody))) continue;
        if (vBody.vt == VT_DISPATCH && vBody.pdispVal) {
            if (ExtractBodyFacets(vBody.pdispVal, xform, isAssembly, usePerPartColor, colorIndex, reqId, model)) {
                ++extractedBodies;
            }
        }
        VariantClear(&vBody);
    }
    return extractedBodies;
}

void TraverseOccurrences(IDispatch* occsDisp, const Mat4& parentXform, int depth,
                         uint64_t reqId, size_t& partCount, CadModel& model) {
    if (!occsDisp || depth > kMaxAssemblyDepth || IsCanceled(reqId) || model.triangleCount >= kMaxInventorTris) {
        return;
    }

    LONG count = GetLongProp(occsDisp, L"Count", 0);
    for (LONG i = 1; i <= count; ++i) {
        if (IsCanceled(reqId) || model.triangleCount >= kMaxInventorTris) break;

        VARIANT vOcc;
        if (FAILED(DispGetIndexed(occsDisp, L"Item", i, &vOcc))) continue;
        if (vOcc.vt != VT_DISPATCH || !vOcc.pdispVal) {
            VariantClear(&vOcc);
            continue;
        }
        IDispatch* occ = vOcc.pdispVal;

        if (!GetBoolProp(occ, L"Suppressed", false) && GetBoolProp(occ, L"Visible", true)) {
            // Check sub-occurrences first (sub-assembly)
            IDispatch* subOccs = GetDispatchProp(occ, L"SubOccurrences");
            LONG subCount = subOccs ? GetLongProp(subOccs, L"Count", 0) : 0;

            Mat4 localMat = Mat4::Identity();
            IDispatch* xformObj = GetDispatchProp(occ, L"Transformation");
            if (xformObj) {
                ReadMatrix4x4(xformObj, localMat);
                xformObj->Release();
            }

            if (subCount > 0) {
                Mat4 combined = MultiplyMat4(parentXform, localMat);
                TraverseOccurrences(subOccs, combined, depth + 1, reqId, partCount, model);
            } else {
                // Leaf part: prefer proxy SurfaceBodies (already in root assembly world coordinates)
                size_t got = 0;
                IDispatch* proxyBodies = GetDispatchProp(occ, L"SurfaceBodies");
                if (proxyBodies) {
                    got = ExtractSurfaceBodiesCollection(proxyBodies, Mat4::Identity(), true, true, partCount, reqId, model);
                    proxyBodies->Release();
                }
                if (got == 0) {
                    IDispatch* def = GetDispatchProp(occ, L"Definition");
                    if (def) {
                        IDispatch* defBodies = GetDispatchProp(def, L"SurfaceBodies");
                        if (defBodies) {
                            Mat4 worldMat = MultiplyMat4(parentXform, localMat);
                            got = ExtractSurfaceBodiesCollection(defBodies, worldMat, true, true, partCount, reqId, model);
                            defBodies->Release();
                        }
                        def->Release();
                    }
                }
                if (got > 0) {
                    ++partCount;
                }
            }

            if (subOccs) subOccs->Release();
        }

        VariantClear(&vOcc);
    }
}

bool EnsureApprenticeServer() {
    if (g_apprentice) return true;

    CLSID clsid = {};
    if (FAILED(CLSIDFromProgID(L"Inventor.ApprenticeServer", &clsid))) {
        clsid = kClsidApprenticeServer;
    }

    IDispatch* disp = nullptr;
    HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
                                  IID_IDispatch, reinterpret_cast<void**>(&disp));
    if (FAILED(hr) || !disp) {
        return false;
    }

    VARIANT vTrue;
    VariantInit(&vTrue);
    vTrue.vt = VT_BOOL;
    vTrue.boolVal = VARIANT_TRUE;
    DispPutProp(disp, L"DisplayAffinity", &vTrue);

    g_apprentice = disp;
    return true;
}

bool ExtractFromDocument(IDispatch* doc, bool isIam, uint64_t reqId, size_t& outPartCount, CadModel& model) {
    outPartCount = 0;
    if (!doc || IsCanceled(reqId)) return false;

    IDispatch* compDef = GetDispatchProp(doc, L"ComponentDefinition");
    if (!compDef) return false;

    IDispatch* occs = GetDispatchProp(compDef, L"Occurrences");
    LONG occCount = occs ? GetLongProp(occs, L"Count", 0) : 0;

    if (occCount > 0) {
        TraverseOccurrences(occs, Mat4::Identity(), 0, reqId, outPartCount, model);
    } else {
        IDispatch* bodies = GetDispatchProp(compDef, L"SurfaceBodies");
        if (bodies) {
            size_t bCount = ExtractSurfaceBodiesCollection(bodies, Mat4::Identity(), isIam, isIam, 0, reqId, model);
            if (bCount > 0) outPartCount = 1;
            bodies->Release();
        }
    }

    if (occs) occs->Release();
    compDef->Release();
    return !model.IsEmpty() && !IsCanceled(reqId);
}

void ExecuteLoadRequest(LoadRequest* req) {
    auto* res = new InventorLoadResult();
    res->requestId = req->requestId;
    res->filePath = req->filePath;

    const bool isIam = HasExtensionNoCase(req->filePath, L".iam");
    bool loaded = false;

    // Tier 1: Lightweight cached Inventor.ApprenticeServer
    if (!IsCanceled(req->requestId) && EnsureApprenticeServer()) {
        res->inventorAvailable = true;
        BSTR bstrPath = SysAllocString(req->filePath.c_str());
        if (bstrPath) {
            VARIANT arg;
            VariantInit(&arg);
            arg.vt = VT_BSTR;
            arg.bstrVal = bstrPath;

            VARIANT vDoc;
            HRESULT hr = DispCallMethod(g_apprentice, L"Open", &arg, 1, &vDoc);
            SysFreeString(bstrPath);

            if (SUCCEEDED(hr) && vDoc.vt == VT_DISPATCH && vDoc.pdispVal) {
                loaded = ExtractFromDocument(vDoc.pdispVal, isIam, req->requestId, res->partCount, res->model);
                // Always close document immediately so file handle is released
                DispCallMethod(vDoc.pdispVal, L"Close", nullptr, 0, nullptr);
            }
            VariantClear(&vDoc);
        }
    }

    // Tier 2: Active Inventor.Application fallback (covers Inventor 2026+ where Apprentice isn't bundled)
    if (!loaded && !res->inventorAvailable && !IsCanceled(req->requestId)) {
        CLSID appClsid = {};
        if (SUCCEEDED(CLSIDFromProgID(L"Inventor.Application", &appClsid))) {
            IUnknown* pUnk = nullptr;
            if (SUCCEEDED(GetActiveObject(appClsid, nullptr, &pUnk)) && pUnk) {
                IDispatch* invApp = nullptr;
                if (SUCCEEDED(pUnk->QueryInterface(IID_IDispatch, reinterpret_cast<void**>(&invApp))) && invApp) {
                    res->inventorAvailable = true;
                    res->usedActiveInventor = true;

                    IDispatch* docs = GetDispatchProp(invApp, L"Documents");
                    if (docs) {
                        BSTR bstrPath = SysAllocString(req->filePath.c_str());
                        if (bstrPath) {
                            IDispatch* doc = nullptr;
                            bool shouldCloseDoc = false;

                            // Reuse already-open document if present (never close user's open file)
                            VARIANT vItemArg;
                            VariantInit(&vItemArg);
                            vItemArg.vt = VT_BSTR;
                            vItemArg.bstrVal = bstrPath;
                            VARIANT vExisting;
                            if (SUCCEEDED(DispGetPropWithArgs(docs, L"ItemByName", &vItemArg, 1, &vExisting)) &&
                                vExisting.vt == VT_DISPATCH && vExisting.pdispVal) {
                                doc = vExisting.pdispVal;
                                doc->AddRef();
                                VariantClear(&vExisting);
                            } else {
                                VariantClear(&vExisting);
                                // Open invisibly: Documents.Open(FullDocumentName, OpenVisible=False)
                                VARIANT openArgs[2];
                                VariantInit(&openArgs[0]);
                                VariantInit(&openArgs[1]);
                                openArgs[1].vt = VT_BSTR;
                                openArgs[1].bstrVal = bstrPath;
                                openArgs[0].vt = VT_BOOL;
                                openArgs[0].boolVal = VARIANT_FALSE;

                                VARIANT vOpened;
                                if (SUCCEEDED(DispCallMethod(docs, L"Open", openArgs, 2, &vOpened)) &&
                                    vOpened.vt == VT_DISPATCH && vOpened.pdispVal) {
                                    doc = vOpened.pdispVal;
                                    doc->AddRef();
                                    shouldCloseDoc = true;
                                }
                                VariantClear(&vOpened);
                            }
                            SysFreeString(bstrPath);

                            if (doc) {
                                loaded = ExtractFromDocument(doc, isIam, req->requestId, res->partCount, res->model);
                                if (shouldCloseDoc) {
                                    VARIANT vSkipSave;
                                    VariantInit(&vSkipSave);
                                    vSkipSave.vt = VT_BOOL;
                                    vSkipSave.boolVal = VARIANT_TRUE;
                                    DispCallMethod(doc, L"Close", &vSkipSave, 1, nullptr);
                                }
                                doc->Release();
                            }
                        }
                        docs->Release();
                    }
                    invApp->Release();
                }
                pUnk->Release();
            }
        }
    }

    if (loaded && !res->model.IsEmpty() && !IsCanceled(req->requestId)) {
        FinalizeCadModelBounds(res->model);
        res->model.is2D = false;
        res->model.formatLabel = isIam ? "Inventor 3D 組件 (.iam)" : "Inventor 3D 零件 (.ipt)";
        res->model.cadInfo = res->usedActiveInventor ? "Inventor 3D (mm)" : "Apprentice 3D (mm)";
        res->ok = true;
    } else {
        res->ok = false;
    }

    if (IsCanceled(req->requestId) || !req->notifyHwnd || !IsWindow(req->notifyHwnd) ||
        !PostMessageW(req->notifyHwnd, WM_APP_INVENTOR_READY, 0, reinterpret_cast<LPARAM>(res))) {
        delete res;
    }
}

DWORD WINAPI InventorWorkerThreadProc(LPVOID) {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Ensure message queue exists before signaling ready
    MSG msg = {};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    if (g_workerReadyEvent) {
        SetEvent(g_workerReadyEvent);
    }

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == kMsgLoadInventor) {
            auto* req = reinterpret_cast<LoadRequest*>(msg.lParam);
            if (req) {
                if (!IsCanceled(req->requestId)) {
                    ExecuteLoadRequest(req);
                }
                delete req;
            }
        }
    }

    if (g_apprentice) {
        DispCallMethod(g_apprentice, L"Close", nullptr, 0, nullptr);
        g_apprentice->Release();
        g_apprentice = nullptr;
    }

    if (SUCCEEDED(hrCom)) {
        CoUninitialize();
    }
    return 0;
}

} // namespace

void InitInventorLoader() {
    if (g_workerThread) return;
    g_workerReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_workerThread = CreateThread(nullptr, 0, InventorWorkerThreadProc, nullptr, 0, &g_workerThreadId);
    if (g_workerThread && g_workerReadyEvent) {
        WaitForSingleObject(g_workerReadyEvent, 2000);
    }
}

void ShutdownInventorLoader() {
    CancelPendingInventorLoads();
    if (g_workerThread) {
        if (g_workerThreadId != 0) {
            PostThreadMessageW(g_workerThreadId, WM_QUIT, 0, 0);
        }
        WaitForSingleObject(g_workerThread, 4000);
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
        g_workerThreadId = 0;
    }
    if (g_workerReadyEvent) {
        CloseHandle(g_workerReadyEvent);
        g_workerReadyEvent = nullptr;
    }
}

uint64_t RequestInventor3DLoadAsync(const std::wstring& filePath, HWND notifyPreviewHwnd) {
    if (!g_workerThread || g_workerThreadId == 0 || !notifyPreviewHwnd) {
        return 0;
    }

    uint64_t reqId = static_cast<uint64_t>(InterlockedIncrement64(&g_latestReqId));
    auto* req = new LoadRequest();
    req->requestId = reqId;
    req->filePath = filePath;
    req->notifyHwnd = notifyPreviewHwnd;

    if (!PostThreadMessageW(g_workerThreadId, kMsgLoadInventor, 0, reinterpret_cast<LPARAM>(req))) {
        delete req;
        return 0;
    }
    return reqId;
}

void CancelPendingInventorLoads() {
    InterlockedIncrement64(&g_latestReqId);
}
