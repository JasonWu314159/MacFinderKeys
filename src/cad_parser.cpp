#include "cad_parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace {

constexpr float kPi = 3.14159265358979323846f;

inline CadVec3 Sub(const CadVec3& a, const CadVec3& b) {
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}

inline CadVec3 Add(const CadVec3& a, const CadVec3& b) {
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

inline CadVec3 Scale(const CadVec3& a, float s) {
    return { a.x * s, a.y * s, a.z * s };
}

inline float Dot(const CadVec3& a, const CadVec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline CadVec3 Cross(const CadVec3& a, const CadVec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float Length(const CadVec3& a) {
    return std::sqrt(Dot(a, a));
}

inline CadVec3 Normalize(const CadVec3& a) {
    float len = Length(a);
    if (len < 1e-12f) return { 0.0f, 0.0f, 1.0f };
    return { a.x / len, a.y / len, a.z / len };
}

inline bool IsFiniteVec(const CadVec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void PushTriangle(CadModel& model, const CadVec3& a, const CadVec3& b, const CadVec3& c, const CadVec3* givenNormal = nullptr) {
    if (!IsFiniteVec(a) || !IsFiniteVec(b) || !IsFiniteVec(c)) return;
    CadVec3 n = Cross(Sub(b, a), Sub(c, a));
    float nLen = Length(n);
    if (nLen < 1e-12f) {
        if (givenNormal && Length(*givenNormal) > 1e-6f) {
            n = Normalize(*givenNormal);
        } else {
            return;
        }
    } else {
        n = { n.x / nLen, n.y / nLen, n.z / nLen };
    }

    model.triPositions.push_back(a.x); model.triPositions.push_back(a.y); model.triPositions.push_back(a.z);
    model.triPositions.push_back(b.x); model.triPositions.push_back(b.y); model.triPositions.push_back(b.z);
    model.triPositions.push_back(c.x); model.triPositions.push_back(c.y); model.triPositions.push_back(c.z);

    for (int i = 0; i < 3; ++i) {
        model.triNormals.push_back(n.x);
        model.triNormals.push_back(n.y);
        model.triNormals.push_back(n.z);
    }
    ++model.triangleCount;
}

void PushLine(CadModel& model, const CadVec3& a, const CadVec3& b) {
    if (!IsFiniteVec(a) || !IsFiniteVec(b)) return;
    if (Length(Sub(a, b)) < 1e-9f) return;
    model.linePositions.push_back(a.x); model.linePositions.push_back(a.y); model.linePositions.push_back(a.z);
    model.linePositions.push_back(b.x); model.linePositions.push_back(b.y); model.linePositions.push_back(b.z);
}

uint32_t ReadU32LE(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

float ReadF32LE(const unsigned char* p) {
    uint32_t u = ReadU32LE(p);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(float));
    return f;
}

// ---------- STEP ISO-10303-21 Helper Structures & Parsing ----------

struct StepAxis2 {
    int originId = 0;
    int zDirId = 0;
    int xDirId = 0;
};

struct StepCircle {
    int axisId = 0;
    float radius = 0.0f;
};

struct StepEllipse {
    int axisId = 0;
    float semi1 = 0.0f;
    float semi2 = 0.0f;
};

struct StepEdgeCurve {
    int v1Id = 0;
    int v2Id = 0;
    int geomId = 0;
    bool sameSense = true;
};

struct StepOrientedEdge {
    int edgeCurveId = 0;
    bool orientation = true;
};

struct StepFace {
    std::vector<int> boundIds;
    int surfaceId = 0;
    bool sameSense = true;
};

struct StepBound {
    int loopId = 0;
    bool orientation = true;
    bool isOuter = false;
};

void SkipWs(const char*& p, const char* end) {
    while (p < end && std::isspace(static_cast<unsigned char>(*p))) ++p;
}

bool ParseDouble(const char*& p, const char* end, double& outVal) {
    SkipWs(p, end);
    if (p >= end) return false;
    char* next = nullptr;
    outVal = std::strtod(p, &next);
    if (next == p) return false;
    p = next;
    return true;
}

bool ParseRefId(const char*& p, const char* end, int& outId) {
    SkipWs(p, end);
    if (p >= end || *p != '#') return false;
    ++p;
    int id = 0;
    bool any = false;
    while (p < end && std::isdigit(static_cast<unsigned char>(*p))) {
        id = id * 10 + (*p - '0');
        ++p;
        any = true;
    }
    if (!any) return false;
    outId = id;
    return true;
}

// Extracts first quoted string inside args (unescaping '' -> ')
std::string ExtractFirstQuoted(const char* p, const char* end) {
    while (p < end && *p != '\'') ++p;
    if (p >= end) return "";
    ++p;
    std::string out;
    while (p < end) {
        if (*p == '\'') {
            if (p + 1 < end && *(p + 1) == '\'') {
                out.push_back('\'');
                p += 2;
            } else {
                break;
            }
        } else {
            out.push_back(*p++);
        }
    }
    return out;
}

// Extracts all #id references in order from a substring
std::vector<int> ExtractAllRefs(const char* p, const char* end) {
    std::vector<int> refs;
    bool inStr = false;
    while (p < end) {
        if (*p == '\'') {
            inStr = !inStr;
            ++p;
            continue;
        }
        if (!inStr && *p == '#') {
            int id = 0;
            const char* q = p;
            if (ParseRefId(q, end, id)) {
                refs.push_back(id);
                p = q;
                continue;
            }
        }
        ++p;
    }
    return refs;
}

// Extracts all numeric values from a substring (skipping quoted strings and #ids)
std::vector<double> ExtractAllNumbers(const char* p, const char* end) {
    std::vector<double> nums;
    bool inStr = false;
    while (p < end) {
        if (*p == '\'') {
            inStr = !inStr;
            ++p;
            continue;
        }
        if (!inStr) {
            if (*p == '#') {
                ++p;
                while (p < end && std::isdigit(static_cast<unsigned char>(*p))) ++p;
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(*p)) ||
                ((*p == '-' || *p == '+' || *p == '.') && p + 1 < end &&
                 (std::isdigit(static_cast<unsigned char>(*(p + 1))) || *(p + 1) == '.'))) {
                double val = 0.0;
                const char* q = p;
                if (ParseDouble(q, end, val)) {
                    nums.push_back(val);
                    p = q;
                    continue;
                }
            }
        }
        ++p;
    }
    return nums;
}

// Extracts the last boolean (.T. or .F.) in a substring
bool ExtractLastBool(const char* p, const char* end, bool defVal) {
    bool res = defVal;
    bool inStr = false;
    while (p < end) {
        if (*p == '\'') {
            inStr = !inStr;
            ++p;
            continue;
        }
        if (!inStr && *p == '.' && p + 2 < end && *(p + 2) == '.') {
            char c = static_cast<char>(std::toupper(static_cast<unsigned char>(*(p + 1))));
            if (c == 'T') { res = true; p += 3; continue; }
            if (c == 'F') { res = false; p += 3; continue; }
        }
        ++p;
    }
    return res;
}

// Builds an orthonormal (origin, u, v, n) frame from an AXIS2_PLACEMENT_3D
bool BuildAxisFrame(int axisId,
                    const std::unordered_map<int, StepAxis2>& axes,
                    const std::unordered_map<int, CadVec3>& points,
                    const std::unordered_map<int, CadVec3>& dirs,
                    CadVec3& origin, CadVec3& u, CadVec3& v, CadVec3& n) {
    auto it = axes.find(axisId);
    if (it == axes.end()) return false;
    auto ptIt = points.find(it->second.originId);
    if (ptIt == points.end()) return false;
    origin = ptIt->second;

    n = { 0.0f, 0.0f, 1.0f };
    if (it->second.zDirId != 0) {
        auto dIt = dirs.find(it->second.zDirId);
        if (dIt != dirs.end() && Length(dIt->second) > 1e-9f) {
            n = Normalize(dIt->second);
        }
    }

    CadVec3 refX = { 1.0f, 0.0f, 0.0f };
    if (it->second.xDirId != 0) {
        auto dIt = dirs.find(it->second.xDirId);
        if (dIt != dirs.end() && Length(dIt->second) > 1e-9f) {
            refX = Normalize(dIt->second);
        }
    }
    // Gram-Schmidt orthogonalize refX against n
    CadVec3 proj = Sub(refX, Scale(n, Dot(refX, n)));
    if (Length(proj) < 1e-6f) {
        CadVec3 fallback = (std::fabs(n.x) < 0.9f) ? CadVec3{ 1.0f, 0.0f, 0.0f } : CadVec3{ 0.0f, 1.0f, 0.0f };
        proj = Sub(fallback, Scale(n, Dot(fallback, n)));
    }
    u = Normalize(proj);
    v = Normalize(Cross(n, u));
    return true;
}

// Simple 2D ear-clipping triangulator for planar STEP faces
struct Pt2 { float x, y; int origIdx; };

float Cross2D(const Pt2& a, const Pt2& b, const Pt2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool PointInTriangle2D(const Pt2& p, const Pt2& a, const Pt2& b, const Pt2& c) {
    float c1 = Cross2D(a, b, p);
    float c2 = Cross2D(b, c, p);
    float c3 = Cross2D(c, a, p);
    return (c1 >= -1e-6f && c2 >= -1e-6f && c3 >= -1e-6f);
}

void TriangulatePlanarPolygon(CadModel& model, const std::vector<CadVec3>& poly3d,
                              const CadVec3& origin, const CadVec3& u, const CadVec3& v, const CadVec3& planeN) {
    if (poly3d.size() < 3 || poly3d.size() > 96) return;

    std::vector<Pt2> pts;
    pts.reserve(poly3d.size());
    for (size_t i = 0; i < poly3d.size(); ++i) {
        CadVec3 d = Sub(poly3d[i], origin);
        pts.push_back({ Dot(d, u), Dot(d, v), static_cast<int>(i) });
    }

    // Compute signed area to determine winding
    float area = 0.0f;
    for (size_t i = 0; i < pts.size(); ++i) {
        const Pt2& a = pts[i];
        const Pt2& b = pts[(i + 1) % pts.size()];
        area += (a.x * b.y - b.x * a.y);
    }
    if (std::fabs(area) < 1e-8f) return;

    if (area < 0.0f) {
        std::reverse(pts.begin(), pts.end());
    }

    int guard = 0;
    while (pts.size() >= 3 && guard < 512) {
        ++guard;
        bool clipped = false;
        for (size_t i = 0; i < pts.size(); ++i) {
            const Pt2& prev = pts[(i + pts.size() - 1) % pts.size()];
            const Pt2& curr = pts[i];
            const Pt2& next = pts[(i + 1) % pts.size()];

            if (Cross2D(prev, curr, next) <= 1e-7f) continue;

            bool hasInside = false;
            for (size_t j = 0; j < pts.size(); ++j) {
                if (j == i || j == (i + pts.size() - 1) % pts.size() || j == (i + 1) % pts.size()) continue;
                if (PointInTriangle2D(pts[j], prev, curr, next)) {
                    hasInside = true;
                    break;
                }
            }
            if (!hasInside) {
                PushTriangle(model, poly3d[prev.origIdx], poly3d[curr.origIdx], poly3d[next.origIdx], &planeN);
                pts.erase(pts.begin() + static_cast<ptrdiff_t>(i));
                clipped = true;
                break;
            }
        }
        if (!clipped) break;
    }
}

// Evaluates a sampled polyline for a single STEP edge curve (from v1 to v2)
void SampleStepEdge(const StepEdgeCurve& ec,
                    const std::unordered_map<int, int>& vertexToPoint,
                    const std::unordered_map<int, CadVec3>& points,
                    const std::unordered_map<int, CadVec3>& dirs,
                    const std::unordered_map<int, StepAxis2>& axes,
                    const std::unordered_map<int, StepCircle>& circles,
                    const std::unordered_map<int, StepEllipse>& ellipses,
                    const std::unordered_map<int, std::vector<int>>& bsplines,
                    std::vector<CadVec3>& outPts) {
    outPts.clear();
    auto v1It = vertexToPoint.find(ec.v1Id);
    auto v2It = vertexToPoint.find(ec.v2Id);
    if (v1It == vertexToPoint.end() || v2It == vertexToPoint.end()) return;
    auto p1It = points.find(v1It->second);
    auto p2It = points.find(v2It->second);
    if (p1It == points.end() || p2It == points.end()) return;

    const CadVec3& p1 = p1It->second;
    const CadVec3& p2 = p2It->second;

    // 1. Circle arc or full circle
    auto cIt = circles.find(ec.geomId);
    if (cIt != circles.end() && cIt->second.radius > 1e-7f) {
        CadVec3 origin, u, v, n;
        if (BuildAxisFrame(cIt->second.axisId, axes, points, dirs, origin, u, v, n)) {
            float r = cIt->second.radius;
            float dist = Length(Sub(p1, p2));
            if (ec.v1Id == ec.v2Id || dist < r * 1e-4f) {
                constexpr int kSegs = 36;
                outPts.reserve(kSegs + 1);
                for (int i = 0; i <= kSegs; ++i) {
                    float a = (2.0f * kPi * i) / kSegs;
                    outPts.push_back(Add(origin, Add(Scale(u, r * std::cos(a)), Scale(v, r * std::sin(a)))));
                }
                return;
            }

            CadVec3 d1 = Sub(p1, origin);
            CadVec3 d2 = Sub(p2, origin);
            float a1 = std::atan2(Dot(d1, v), Dot(d1, u));
            float a2 = std::atan2(Dot(d2, v), Dot(d2, u));
            float sweep = a2 - a1;
            if (ec.sameSense) {
                if (sweep <= 1e-5f) sweep += 2.0f * kPi;
            } else {
                if (sweep >= -1e-5f) sweep -= 2.0f * kPi;
            }

            int segs = std::max(4, std::min(36, static_cast<int>(std::ceil(std::fabs(sweep) / (2.0f * kPi) * 36.0f))));
            outPts.reserve(segs + 1);
            outPts.push_back(p1);
            for (int i = 1; i < segs; ++i) {
                float a = a1 + sweep * (static_cast<float>(i) / segs);
                outPts.push_back(Add(origin, Add(Scale(u, r * std::cos(a)), Scale(v, r * std::sin(a)))));
            }
            outPts.push_back(p2);
            return;
        }
    }

    // 2. Ellipse arc or full ellipse
    auto eIt = ellipses.find(ec.geomId);
    if (eIt != ellipses.end() && eIt->second.semi1 > 1e-7f && eIt->second.semi2 > 1e-7f) {
        CadVec3 origin, u, v, n;
        if (BuildAxisFrame(eIt->second.axisId, axes, points, dirs, origin, u, v, n)) {
            float r1 = eIt->second.semi1;
            float r2 = eIt->second.semi2;
            float dist = Length(Sub(p1, p2));
            if (ec.v1Id == ec.v2Id || dist < std::min(r1, r2) * 1e-4f) {
                constexpr int kSegs = 36;
                outPts.reserve(kSegs + 1);
                for (int i = 0; i <= kSegs; ++i) {
                    float a = (2.0f * kPi * i) / kSegs;
                    outPts.push_back(Add(origin, Add(Scale(u, r1 * std::cos(a)), Scale(v, r2 * std::sin(a)))));
                }
                return;
            }

            CadVec3 d1 = Sub(p1, origin);
            CadVec3 d2 = Sub(p2, origin);
            float a1 = std::atan2(Dot(d1, v) / r2, Dot(d1, u) / r1);
            float a2 = std::atan2(Dot(d2, v) / r2, Dot(d2, u) / r1);
            float sweep = a2 - a1;
            if (ec.sameSense) {
                if (sweep <= 1e-5f) sweep += 2.0f * kPi;
            } else {
                if (sweep >= -1e-5f) sweep -= 2.0f * kPi;
            }
            int segs = std::max(4, std::min(36, static_cast<int>(std::ceil(std::fabs(sweep) / (2.0f * kPi) * 36.0f))));
            outPts.reserve(segs + 1);
            outPts.push_back(p1);
            for (int i = 1; i < segs; ++i) {
                float a = a1 + sweep * (static_cast<float>(i) / segs);
                outPts.push_back(Add(origin, Add(Scale(u, r1 * std::cos(a)), Scale(v, r2 * std::sin(a)))));
            }
            outPts.push_back(p2);
            return;
        }
    }

    // 3. B-Spline curve (clamped polyline through control polygon)
    auto bIt = bsplines.find(ec.geomId);
    if (bIt != bsplines.end() && bIt->second.size() >= 2) {
        std::vector<CadVec3> ctrl;
        ctrl.reserve(bIt->second.size());
        for (int pid : bIt->second) {
            auto pIt = points.find(pid);
            if (pIt != points.end()) ctrl.push_back(pIt->second);
        }
        if (ctrl.size() >= 2) {
            if (!ec.sameSense) std::reverse(ctrl.begin(), ctrl.end());
            // Chaikin corner-cutting (1 pass) for smooth curve approximation while keeping endpoints exact
            outPts.reserve(ctrl.size() * 2);
            outPts.push_back(p1);
            for (size_t i = 0; i + 1 < ctrl.size(); ++i) {
                if (i > 0) {
                    outPts.push_back(Add(Scale(ctrl[i], 0.75f), Scale(ctrl[i + 1], 0.25f)));
                }
                if (i + 2 < ctrl.size()) {
                    outPts.push_back(Add(Scale(ctrl[i], 0.25f), Scale(ctrl[i + 1], 0.75f)));
                }
            }
            outPts.push_back(p2);
            return;
        }
    }

    // 4. Default: straight line segment
    outPts.push_back(p1);
    outPts.push_back(p2);
}

} // namespace

void FinalizeCadModelBounds(CadModel& model) {
    float minX = std::numeric_limits<float>::max();
    float minY = minX, minZ = minX;
    float maxX = -minX, maxY = -minX, maxZ = -minX;
    bool any = false;

    auto expand = [&](const std::vector<float>& coords) {
        for (size_t i = 0; i + 2 < coords.size(); i += 3) {
            float x = coords[i], y = coords[i + 1], z = coords[i + 2];
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) continue;
            minX = std::min(minX, x); maxX = std::max(maxX, x);
            minY = std::min(minY, y); maxY = std::max(maxY, y);
            minZ = std::min(minZ, z); maxZ = std::max(maxZ, z);
            any = true;
        }
    };

    expand(model.triPositions);
    expand(model.linePositions);

    if (!any) {
        model.bboxMin = { 0, 0, 0 };
        model.bboxMax = { 0, 0, 0 };
        model.center = { 0, 0, 0 };
        model.radius = 1.0f;
        return;
    }

    model.bboxMin = { minX, minY, minZ };
    model.bboxMax = { maxX, maxY, maxZ };
    model.center = { (minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f };

    float dx = maxX - minX;
    float dy = maxY - minY;
    float dz = maxZ - minZ;
    float r = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
    model.radius = (r > 1e-6f) ? r : 1.0f;
}

bool ParseStlFromBuffer(const unsigned char* data, size_t size, CadModel& outModel) {
    outModel = CadModel{};
    if (!data || size < 15) return false;

    // 1. Check exact Binary STL layout first (avoids misclassifying binary files whose header starts with "solid")
    if (size >= 84) {
        uint32_t triCount = ReadU32LE(data + 80);
        uint64_t expectedSize = 84ULL + static_cast<uint64_t>(triCount) * 50ULL;
        if (triCount > 0 && expectedSize == static_cast<uint64_t>(size)) {
            constexpr uint32_t kMaxTris = 1500000;
            uint32_t step = (triCount > kMaxTris) ? ((triCount + kMaxTris - 1) / kMaxTris) : 1;
            size_t reserveTris = (triCount + step - 1) / step;
            outModel.triPositions.reserve(reserveTris * 9);
            outModel.triNormals.reserve(reserveTris * 9);

            const unsigned char* ptr = data + 84;
            for (uint32_t i = 0; i < triCount; i += step) {
                const unsigned char* t = ptr + static_cast<size_t>(i) * 50;
                CadVec3 n  = { ReadF32LE(t + 0),  ReadF32LE(t + 4),  ReadF32LE(t + 8) };
                CadVec3 v1 = { ReadF32LE(t + 12), ReadF32LE(t + 16), ReadF32LE(t + 20) };
                CadVec3 v2 = { ReadF32LE(t + 24), ReadF32LE(t + 28), ReadF32LE(t + 32) };
                CadVec3 v3 = { ReadF32LE(t + 36), ReadF32LE(t + 40), ReadF32LE(t + 44) };
                PushTriangle(outModel, v1, v2, v3, &n);
            }
            outModel.formatLabel = "STL (Binary)";
            FinalizeCadModelBounds(outModel);
            return !outModel.IsEmpty();
        }
    }

    // 2. ASCII STL parser
    const char* p = reinterpret_cast<const char*>(data);
    const char* end = p + size;
    CadVec3 verts[3];
    int vIdx = 0;

    while (p < end) {
        // Find next "vertex" keyword cleanly
        const char* lineStart = p;
        while (p < end && *p != '\n' && *p != '\r') ++p;
        const char* lineEnd = p;
        while (p < end && (*p == '\n' || *p == '\r')) ++p;

        const char* s = lineStart;
        SkipWs(s, lineEnd);
        if (lineEnd - s >= 6 &&
            std::tolower(static_cast<unsigned char>(s[0])) == 'v' &&
            std::tolower(static_cast<unsigned char>(s[1])) == 'e' &&
            std::tolower(static_cast<unsigned char>(s[2])) == 'r' &&
            std::tolower(static_cast<unsigned char>(s[3])) == 't' &&
            std::tolower(static_cast<unsigned char>(s[4])) == 'e' &&
            std::tolower(static_cast<unsigned char>(s[5])) == 'x' &&
            (lineEnd - s == 6 || std::isspace(static_cast<unsigned char>(s[6])))) {
            s += 6;
            double x = 0, y = 0, z = 0;
            if (ParseDouble(s, lineEnd, x) && ParseDouble(s, lineEnd, y) && ParseDouble(s, lineEnd, z)) {
                verts[vIdx++] = { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) };
                if (vIdx == 3) {
                    PushTriangle(outModel, verts[0], verts[1], verts[2]);
                    vIdx = 0;
                }
            }
        }
    }

    outModel.formatLabel = "STL (ASCII)";
    FinalizeCadModelBounds(outModel);
    return !outModel.IsEmpty();
}


bool ParseObjFromBuffer(const unsigned char* data, size_t size, CadModel& outModel) {
    outModel = CadModel{};
    if (!data || size == 0) return false;

    std::vector<CadVec3> positions;
    positions.reserve(1024);

    const char* p = reinterpret_cast<const char*>(data);
    const char* end = p + size;

    while (p < end) {
        const char* lineStart = p;
        while (p < end && *p != '\n' && *p != '\r') ++p;
        const char* lineEnd = p;
        while (p < end && (*p == '\n' || *p == '\r')) ++p;

        const char* s = lineStart;
        SkipWs(s, lineEnd);
        if (s >= lineEnd || *s == '#') continue;

        if (*s == 'v' && s + 1 < lineEnd && std::isspace(static_cast<unsigned char>(*(s + 1)))) {
            s += 2;
            double x = 0, y = 0, z = 0;
            if (ParseDouble(s, lineEnd, x) && ParseDouble(s, lineEnd, y) && ParseDouble(s, lineEnd, z)) {
                positions.push_back({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) });
            }
        } else if (*s == 'f' && s + 1 < lineEnd && std::isspace(static_cast<unsigned char>(*(s + 1)))) {
            s += 2;
            std::vector<int> faceIdx;
            while (s < lineEnd) {
                SkipWs(s, lineEnd);
                if (s >= lineEnd || *s == '#') break;
                char* next = nullptr;
                long idx = std::strtol(s, &next, 10);
                if (next == s) break;
                s = next;
                // Skip /vt/vn
                while (s < lineEnd && !std::isspace(static_cast<unsigned char>(*s))) ++s;

                int resolved = -1;
                if (idx > 0 && static_cast<size_t>(idx) <= positions.size()) {
                    resolved = static_cast<int>(idx - 1);
                } else if (idx < 0 && static_cast<size_t>(-idx) <= positions.size()) {
                    resolved = static_cast<int>(positions.size()) + static_cast<int>(idx);
                }
                if (resolved >= 0) faceIdx.push_back(resolved);
            }
            // Fan triangulate polygon
            for (size_t i = 1; i + 1 < faceIdx.size(); ++i) {
                PushTriangle(outModel, positions[faceIdx[0]], positions[faceIdx[i]], positions[faceIdx[i + 1]]);
            }
        }
    }

    outModel.formatLabel = "Wavefront OBJ";
    FinalizeCadModelBounds(outModel);
    return !outModel.IsEmpty();
}


bool ParseStepFromBuffer(const unsigned char* data, size_t size, CadModel& outModel) {
    outModel = CadModel{};
    if (!data || size < 16) return false;

    // Strip /* ... */ comments and collapse newlines while scanning statements terminated by ';'
    std::unordered_map<int, CadVec3> points;
    std::unordered_map<int, CadVec3> dirs;
    std::unordered_map<int, StepAxis2> axes;
    std::unordered_map<int, int> vertexToPoint;
    std::unordered_map<int, StepCircle> circles;
    std::unordered_map<int, StepEllipse> ellipses;
    std::unordered_map<int, std::vector<int>> bsplines;
    std::unordered_map<int, StepEdgeCurve> edgeCurves;
    std::unordered_map<int, StepOrientedEdge> orientedEdges;
    std::unordered_map<int, std::vector<int>> edgeLoops;
    std::unordered_map<int, StepBound> bounds;
    std::unordered_map<int, int> planes; // planeId -> axis2Id
    std::vector<StepFace> faces;
    std::vector<std::string> products;
    std::string schemaName;
    std::string originatingSys;

    std::string stmt;
    stmt.reserve(512);
    bool inStr = false;
    bool inComment = false;

    auto processStatement = [&](const std::string& raw) {
        const char* p = raw.data();
        const char* end = p + raw.size();
        SkipWs(p, end);
        if (p >= end) return;

        // HEADER entries (no leading #id)
        if (*p != '#') {
            if (raw.find("FILE_SCHEMA") != std::string::npos) {
                std::string sc = ExtractFirstQuoted(p, end);
                if (!sc.empty()) schemaName = sc;
            } else if (raw.find("FILE_NAME") != std::string::npos) {
                // FILE_NAME(name, timestamp, (author), (org), preprocessor, originating_system, auth)
                std::vector<std::string> qstrs;
                const char* q = p;
                while (q < end) {
                    if (*q == '\'') {
                        ++q;
                        std::string s;
                        while (q < end) {
                            if (*q == '\'') {
                                if (q + 1 < end && *(q + 1) == '\'') { s.push_back('\''); q += 2; }
                                else { ++q; break; }
                            } else { s.push_back(*q++); }
                        }
                        qstrs.push_back(s);
                    } else { ++q; }
                }
                if (qstrs.size() >= 6 && !qstrs[5].empty()) {
                    originatingSys = qstrs[5];
                } else if (qstrs.size() >= 5 && !qstrs[4].empty()) {
                    originatingSys = qstrs[4];
                }
            }
            return;
        }

        // DATA entity: #id = ENTITY_NAME ( ... )
        int id = 0;
        if (!ParseRefId(p, end, id)) return;
        SkipWs(p, end);
        if (p >= end || *p != '=') return;
        ++p;
        SkipWs(p, end);
        if (p >= end) return;

        // Handle complex entities starting with '(' like (BOUNDED_CURVE() B_SPLINE_CURVE(...))
        if (*p == '(') {
            const char* bspPos = std::strstr(p, "B_SPLINE_CURVE(");
            if (bspPos && bspPos < end) {
                auto refs = ExtractAllRefs(bspPos, end);
                if (refs.size() >= 2) bsplines[id] = std::move(refs);
            }
            return;
        }

        const char* typeStart = p;
        while (p < end && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_')) ++p;
        std::string typeName(typeStart, static_cast<size_t>(p - typeStart));
        for (char& c : typeName) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

        SkipWs(p, end);
        if (p >= end || *p != '(') return;
        const char* argsStart = p + 1;
        const char* argsEnd = end;
        while (argsEnd > argsStart && *(argsEnd - 1) != ')') --argsEnd;
        if (argsEnd > argsStart) --argsEnd;

        if (typeName == "CARTESIAN_POINT") {
            auto nums = ExtractAllNumbers(argsStart, argsEnd);
            if (nums.size() >= 3) {
                points[id] = { static_cast<float>(nums[0]), static_cast<float>(nums[1]), static_cast<float>(nums[2]) };
            }
        } else if (typeName == "DIRECTION") {
            auto nums = ExtractAllNumbers(argsStart, argsEnd);
            if (nums.size() >= 3) {
                dirs[id] = { static_cast<float>(nums[0]), static_cast<float>(nums[1]), static_cast<float>(nums[2]) };
            }
        } else if (typeName == "AXIS2_PLACEMENT_3D") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) {
                StepAxis2 ax;
                ax.originId = refs[0];
                if (refs.size() >= 2) ax.zDirId = refs[1];
                if (refs.size() >= 3) ax.xDirId = refs[2];
                axes[id] = ax;
            }
        } else if (typeName == "VERTEX_POINT") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) vertexToPoint[id] = refs[0];
        } else if (typeName == "CIRCLE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            auto nums = ExtractAllNumbers(argsStart, argsEnd);
            if (!refs.empty() && !nums.empty()) {
                circles[id] = { refs[0], static_cast<float>(nums.back()) };
            }
        } else if (typeName == "ELLIPSE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            auto nums = ExtractAllNumbers(argsStart, argsEnd);
            if (!refs.empty() && nums.size() >= 2) {
                ellipses[id] = { refs[0], static_cast<float>(nums[nums.size() - 2]), static_cast<float>(nums.back()) };
            }
        } else if (typeName == "B_SPLINE_CURVE_WITH_KNOTS" || typeName == "B_SPLINE_CURVE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (refs.size() >= 2) bsplines[id] = std::move(refs);
        } else if (typeName == "EDGE_CURVE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (refs.size() >= 3) {
                StepEdgeCurve ec;
                ec.v1Id = refs[0];
                ec.v2Id = refs[1];
                ec.geomId = refs[2];
                ec.sameSense = ExtractLastBool(argsStart, argsEnd, true);
                edgeCurves[id] = ec;
            }
        } else if (typeName == "ORIENTED_EDGE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) {
                orientedEdges[id] = { refs.back(), ExtractLastBool(argsStart, argsEnd, true) };
            }
        } else if (typeName == "EDGE_LOOP") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) edgeLoops[id] = std::move(refs);
        } else if (typeName == "FACE_OUTER_BOUND" || typeName == "FACE_BOUND") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) {
                bounds[id] = { refs[0], ExtractLastBool(argsStart, argsEnd, true), (typeName == "FACE_OUTER_BOUND") };
            }
        } else if (typeName == "PLANE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (!refs.empty()) planes[id] = refs[0];
        } else if (typeName == "ADVANCED_FACE" || typeName == "FACE_SURFACE") {
            auto refs = ExtractAllRefs(argsStart, argsEnd);
            if (refs.size() >= 2) {
                StepFace f;
                f.surfaceId = refs.back();
                f.boundIds.assign(refs.begin(), refs.end() - 1);
                f.sameSense = ExtractLastBool(argsStart, argsEnd, true);
                faces.push_back(std::move(f));
            }
        } else if (typeName == "PRODUCT") {
            std::string pname = ExtractFirstQuoted(argsStart, argsEnd);
            if (!pname.empty() && products.size() < 12) {
                if (std::find(products.begin(), products.end(), pname) == products.end()) {
                    products.push_back(pname);
                }
            }
        }
    };

    for (size_t i = 0; i < size; ++i) {
        char c = static_cast<char>(data[i]);
        if (inComment) {
            if (c == '*' && i + 1 < size && data[i + 1] == '/') {
                inComment = false;
                ++i;
            }
            continue;
        }
        if (!inStr && c == '/' && i + 1 < size && data[i + 1] == '*') {
            inComment = true;
            ++i;
            continue;
        }
        if (c == '\'') {
            inStr = !inStr;
            stmt.push_back(c);
            continue;
        }
        if (!inStr && c == ';') {
            processStatement(stmt);
            stmt.clear();
            continue;
        }
        if (c == '\r' || c == '\n') {
            stmt.push_back(' ');
        } else {
            stmt.push_back(c);
        }
    }

    // 1. Sample all 3D EDGE_CURVEs into wireframe line segments
    std::unordered_map<int, std::vector<CadVec3>> sampledEdges;
    sampledEdges.reserve(edgeCurves.size());
    outModel.linePositions.reserve(edgeCurves.size() * 12);

    std::vector<CadVec3> tmpPts;
    for (const auto& kv : edgeCurves) {
        SampleStepEdge(kv.second, vertexToPoint, points, dirs, axes, circles, ellipses, bsplines, tmpPts);
        if (tmpPts.size() >= 2) {
            for (size_t i = 0; i + 1 < tmpPts.size(); ++i) {
                PushLine(outModel, tmpPts[i], tmpPts[i + 1]);
            }
            sampledEdges[kv.first] = tmpPts;
        }
    }
    outModel.edgeCount = edgeCurves.size();
    outModel.faceCount = faces.size();

    // 2. Shade planar faces (ADVANCED_FACE on PLANE) for solid 3D clarity
    for (const auto& face : faces) {
        auto plIt = planes.find(face.surfaceId);
        if (plIt == planes.end()) continue;

        // Only shade faces with a single outer loop (skips faces with inner hole cutouts so holes stay cleanly open)
        if (face.boundIds.size() != 1) continue;
        auto bIt = bounds.find(face.boundIds[0]);
        if (bIt == bounds.end()) continue;
        auto lIt = edgeLoops.find(bIt->second.loopId);
        if (lIt == edgeLoops.end() || lIt->second.empty()) continue;

        CadVec3 origin, u, v, n;
        if (!BuildAxisFrame(plIt->second, axes, points, dirs, origin, u, v, n)) continue;
        if (!face.sameSense) n = Scale(n, -1.0f);

        std::vector<CadVec3> poly;
        for (int oeId : lIt->second) {
            auto oeIt = orientedEdges.find(oeId);
            if (oeIt == orientedEdges.end()) continue;
            auto seIt = sampledEdges.find(oeIt->second.edgeCurveId);
            if (seIt == sampledEdges.end() || seIt->second.size() < 2) continue;

            bool forward = oeIt->second.orientation;
            if (!bIt->second.orientation) forward = !forward;

            const auto& pts = seIt->second;
            if (forward) {
                for (size_t i = 0; i + 1 < pts.size(); ++i) {
                    if (poly.empty() || Length(Sub(poly.back(), pts[i])) > 1e-4f) {
                        poly.push_back(pts[i]);
                    }
                }
            } else {
                for (size_t i = pts.size() - 1; i > 0; --i) {
                    if (poly.empty() || Length(Sub(poly.back(), pts[i])) > 1e-4f) {
                        poly.push_back(pts[i]);
                    }
                }
            }
        }
        if (poly.size() >= 3 && Length(Sub(poly.front(), poly.back())) < 1e-4f) {
            poly.pop_back();
        }
        if (poly.size() >= 3) {
            TriangulatePlanarPolygon(outModel, poly, origin, u, v, n);
        }
    }

    // Format metadata label
    if (schemaName.find("AP242") != std::string::npos) outModel.formatLabel = "STEP (AP242)";
    else if (schemaName.find("AP214") != std::string::npos || schemaName.find("AUTOMOTIVE") != std::string::npos) outModel.formatLabel = "STEP (AP214)";
    else if (schemaName.find("AP203") != std::string::npos || schemaName.find("CONFIG_CONTROL") != std::string::npos) outModel.formatLabel = "STEP (AP203)";
    else outModel.formatLabel = "STEP (ISO 10303-21)";

    outModel.cadInfo = originatingSys;
    if (!products.empty()) {
        std::ostringstream oss;
        for (size_t i = 0; i < std::min<size_t>(products.size(), 4); ++i) {
            if (i > 0) oss << ", ";
            oss << products[i];
        }
        if (products.size() > 4) oss << " ...";
        outModel.productSummary = oss.str();
    }

    FinalizeCadModelBounds(outModel);
    return !outModel.IsEmpty();
}

namespace {

bool NextDxfPair(const char*& p, const char* end, int& outCode, std::string& outVal) {
    // Read code line
    while (p < end && (*p == '\r' || *p == '\n')) ++p;
    if (p >= end) return false;
    const char* cStart = p;
    while (p < end && *p != '\r' && *p != '\n') ++p;
    const char* cEnd = p;
    if (p < end && *p == '\r') ++p;
    if (p < end && *p == '\n') ++p;

    // Trim whitespace on code line
    while (cStart < cEnd && std::isspace(static_cast<unsigned char>(*cStart))) ++cStart;
    if (cStart >= cEnd) return false;
    char* next = nullptr;
    long code = std::strtol(cStart, &next, 10);
    if (next == cStart) return false;
    outCode = static_cast<int>(code);

    // Read value line
    if (p >= end) { outVal.clear(); return true; }
    const char* vStart = p;
    while (p < end && *p != '\r' && *p != '\n') ++p;
    const char* vEnd = p;
    if (p < end && *p == '\r') ++p;
    if (p < end && *p == '\n') ++p;

    while (vStart < vEnd && std::isspace(static_cast<unsigned char>(*vStart))) ++vStart;
    while (vEnd > vStart && std::isspace(static_cast<unsigned char>(*(vEnd - 1)))) --vEnd;
    outVal.assign(vStart, static_cast<size_t>(vEnd - vStart));
    return true;
}

std::string ToUpperAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

float StrToF32(const std::string& s) {
    return static_cast<float>(std::strtod(s.c_str(), nullptr));
}

void EmitDxfBulgeSegment(CadModel& model, const CadVec3& p1, const CadVec3& p2, float bulge) {
    if (std::fabs(bulge) < 1e-5f) {
        PushLine(model, p1, p2);
        return;
    }
    float dx = p2.x - p1.x;
    float dy = p2.y - p1.y;
    float chord = std::hypot(dx, dy);
    if (chord < 1e-6f) return;

    float theta = 4.0f * std::atan(bulge); // included angle (signed)
    float sinHalf = std::sin(std::fabs(theta) * 0.5f);
    if (sinHalf < 1e-5f) {
        PushLine(model, p1, p2);
        return;
    }
    float radius = (chord * 0.5f) / sinHalf;
    float mx = (p1.x + p2.x) * 0.5f;
    float my = (p1.y + p2.y) * 0.5f;
    float sagDist = radius * std::cos(theta * 0.5f);
    float nx = -dy / chord;
    float ny = dx / chord;
    float sign = (bulge >= 0.0f) ? 1.0f : -1.0f;
    float cx = mx + sign * nx * sagDist;
    float cy = my + sign * ny * sagDist;

    float a1 = std::atan2(p1.y - cy, p1.x - cx);
    int segs = std::max(4, std::min(32, static_cast<int>(std::ceil(std::fabs(theta) / (2.0f * kPi) * 48.0f))));
    CadVec3 prev = p1;
    for (int i = 1; i <= segs; ++i) {
        float t = static_cast<float>(i) / segs;
        float a = a1 + theta * t;
        CadVec3 cur = (i == segs) ? p2 : CadVec3{ cx + radius * std::cos(a), cy + radius * std::sin(a), p1.z + (p2.z - p1.z) * t };
        PushLine(model, prev, cur);
        prev = cur;
    }
}

} // namespace

bool ParseDxfFromBuffer(const unsigned char* data, size_t size, CadModel& outModel) {
    outModel = CadModel{};
    if (!data || size < 16) return false;

    const char* p = reinterpret_cast<const char*>(data);
    const char* end = p + size;

    int code = 0;
    std::string val;
    bool inEntities = false;
    bool sawEntitiesSection = false;

    // Entity accumulator
    std::string curType;
    float x0 = 0, y0 = 0, z0 = 0;
    float x1 = 0, y1 = 0, z1 = 0;
    float x2 = 0, y2 = 0, z2 = 0;
    float x3 = 0, y3 = 0, z3 = 0;
    float r = 0, startAng = 0, endAng = 360.0f, elev = 0;
    float ratio = 1.0f, paramStart = 0.0f, paramEnd = 2.0f * kPi;
    int flags = 0;
    bool hasV3 = false;

    // LWPOLYLINE / SPLINE buffers
    struct LwVert { float x = 0, y = 0, bulge = 0; };
    std::vector<LwVert> lwVerts;
    std::vector<CadVec3> splinePts;

    // Classic POLYLINE / VERTEX / SEQEND state
    bool inPolyline = false;
    bool polyClosed = false;
    std::vector<LwVert> polyVerts;
    std::vector<float> polyZs;
    bool inVertex = false;
    float vx = 0, vy = 0, vz = 0, vbulge = 0;

    auto flushEntity = [&]() {
        if (curType.empty()) return;

        if (curType == "LINE") {
            PushLine(outModel, { x0, y0, z0 }, { x1, y1, z1 });
            ++outModel.edgeCount;
        } else if (curType == "CIRCLE" && r > 1e-6f) {
            constexpr int kSegs = 48;
            CadVec3 prev = { x0 + r, y0, z0 };
            for (int i = 1; i <= kSegs; ++i) {
                float a = (2.0f * kPi * i) / kSegs;
                CadVec3 cur = { x0 + r * std::cos(a), y0 + r * std::sin(a), z0 };
                PushLine(outModel, prev, cur);
                prev = cur;
            }
            ++outModel.edgeCount;
        } else if (curType == "ARC" && r > 1e-6f) {
            float a1 = startAng * kPi / 180.0f;
            float a2 = endAng * kPi / 180.0f;
            float sweep = a2 - a1;
            if (sweep <= 1e-5f) sweep += 2.0f * kPi;
            int segs = std::max(4, std::min(48, static_cast<int>(std::ceil(sweep / (2.0f * kPi) * 48.0f))));
            CadVec3 prev = { x0 + r * std::cos(a1), y0 + r * std::sin(a1), z0 };
            for (int i = 1; i <= segs; ++i) {
                float a = a1 + sweep * (static_cast<float>(i) / segs);
                CadVec3 cur = { x0 + r * std::cos(a), y0 + r * std::sin(a), z0 };
                PushLine(outModel, prev, cur);
                prev = cur;
            }
            ++outModel.edgeCount;
        } else if (curType == "ELLIPSE") {
            CadVec3 major = { x1, y1, z1 };
            float majLen = Length(major);
            if (majLen > 1e-6f && ratio > 1e-5f) {
                CadVec3 u = Normalize(major);
                CadVec3 n = { 0.0f, 0.0f, 1.0f };
                CadVec3 v = Normalize(Cross(n, u));
                if (Length(v) < 1e-5f) v = { 0.0f, 1.0f, 0.0f };
                float r1 = majLen;
                float r2 = majLen * ratio;
                float sweep = paramEnd - paramStart;
                if (sweep <= 1e-5f) sweep += 2.0f * kPi;
                int segs = std::max(8, std::min(48, static_cast<int>(std::ceil(sweep / (2.0f * kPi) * 48.0f))));
                CadVec3 origin = { x0, y0, z0 };
                CadVec3 prev = Add(origin, Add(Scale(u, r1 * std::cos(paramStart)), Scale(v, r2 * std::sin(paramStart))));
                for (int i = 1; i <= segs; ++i) {
                    float a = paramStart + sweep * (static_cast<float>(i) / segs);
                    CadVec3 cur = Add(origin, Add(Scale(u, r1 * std::cos(a)), Scale(v, r2 * std::sin(a))));
                    PushLine(outModel, prev, cur);
                    prev = cur;
                }
                ++outModel.edgeCount;
            }
        } else if (curType == "LWPOLYLINE" && lwVerts.size() >= 2) {
            for (size_t i = 0; i + 1 < lwVerts.size(); ++i) {
                EmitDxfBulgeSegment(outModel,
                                    { lwVerts[i].x, lwVerts[i].y, elev },
                                    { lwVerts[i + 1].x, lwVerts[i + 1].y, elev },
                                    lwVerts[i].bulge);
            }
            if ((flags & 1) && lwVerts.size() >= 3) {
                EmitDxfBulgeSegment(outModel,
                                    { lwVerts.back().x, lwVerts.back().y, elev },
                                    { lwVerts.front().x, lwVerts.front().y, elev },
                                    lwVerts.back().bulge);
            }
            ++outModel.edgeCount;
        } else if (curType == "SPLINE" && splinePts.size() >= 2) {
            for (size_t i = 0; i + 1 < splinePts.size(); ++i) {
                PushLine(outModel, splinePts[i], splinePts[i + 1]);
            }
            ++outModel.edgeCount;
        } else if (curType == "3DFACE") {
            CadVec3 a = { x0, y0, z0 }, b = { x1, y1, z1 }, c = { x2, y2, z2 }, d = { x3, y3, z3 };
            PushTriangle(outModel, a, b, c);
            PushLine(outModel, a, b);
            PushLine(outModel, b, c);
            if (hasV3 && Length(Sub(c, d)) > 1e-6f && Length(Sub(a, d)) > 1e-6f) {
                PushTriangle(outModel, a, c, d);
                PushLine(outModel, c, d);
                PushLine(outModel, d, a);
            } else {
                PushLine(outModel, c, a);
            }
            ++outModel.faceCount;
        }

        curType.clear();
        x0 = y0 = z0 = x1 = y1 = z1 = x2 = y2 = z2 = x3 = y3 = z3 = 0.0f;
        r = 0.0f; startAng = 0.0f; endAng = 360.0f; elev = 0.0f;
        ratio = 1.0f; paramStart = 0.0f; paramEnd = 2.0f * kPi;
        flags = 0; hasV3 = false;
        lwVerts.clear();
        splinePts.clear();
    };

    auto flushPolyline = [&]() {
        if (!inPolyline) return;
        if (inVertex) {
            polyVerts.push_back({ vx, vy, vbulge });
            polyZs.push_back(vz);
            inVertex = false;
        }
        if (polyVerts.size() >= 2) {
            for (size_t i = 0; i + 1 < polyVerts.size(); ++i) {
                EmitDxfBulgeSegment(outModel,
                                    { polyVerts[i].x, polyVerts[i].y, polyZs[i] },
                                    { polyVerts[i + 1].x, polyVerts[i + 1].y, polyZs[i + 1] },
                                    polyVerts[i].bulge);
            }
            if (polyClosed && polyVerts.size() >= 3) {
                EmitDxfBulgeSegment(outModel,
                                    { polyVerts.back().x, polyVerts.back().y, polyZs.back() },
                                    { polyVerts.front().x, polyVerts.front().y, polyZs.front() },
                                    polyVerts.back().bulge);
            }
            ++outModel.edgeCount;
        }
        inPolyline = false;
        polyClosed = false;
        polyVerts.clear();
        polyZs.clear();
    };

    while (NextDxfPair(p, end, code, val)) {
        if (code == 0) {
            std::string up = ToUpperAscii(val);
            if (up == "SECTION") {
                flushEntity();
                flushPolyline();
                if (NextDxfPair(p, end, code, val) && code == 2 && ToUpperAscii(val) == "ENTITIES") {
                    inEntities = true;
                    sawEntitiesSection = true;
                } else {
                    inEntities = false;
                }
                continue;
            }
            if (up == "ENDSEC" || up == "EOF") {
                flushEntity();
                flushPolyline();
                inEntities = false;
                if (up == "EOF") break;
                continue;
            }
            if (!inEntities) continue;

            if (up == "POLYLINE") {
                flushEntity();
                flushPolyline();
                inPolyline = true;
                polyClosed = false;
                inVertex = false;
                continue;
            }
            if (up == "VERTEX" && inPolyline) {
                if (inVertex) {
                    polyVerts.push_back({ vx, vy, vbulge });
                    polyZs.push_back(vz);
                }
                inVertex = true;
                vx = vy = vz = vbulge = 0.0f;
                continue;
            }
            if (up == "SEQEND" && inPolyline) {
                flushPolyline();
                continue;
            }

            flushEntity();
            flushPolyline();
            if (up == "LINE" || up == "CIRCLE" || up == "ARC" || up == "ELLIPSE" ||
                up == "LWPOLYLINE" || up == "SPLINE" || up == "3DFACE") {
                curType = up;
            }
            continue;
        }

        if (!inEntities) continue;

        if (inPolyline) {
            if (!inVertex) {
                if (code == 70) polyClosed = (std::atoi(val.c_str()) & 1) != 0;
            } else {
                if (code == 10) vx = StrToF32(val);
                else if (code == 20) vy = StrToF32(val);
                else if (code == 30) vz = StrToF32(val);
                else if (code == 42) vbulge = StrToF32(val);
            }
            continue;
        }

        if (curType == "LWPOLYLINE") {
            if (code == 10) {
                lwVerts.push_back({ StrToF32(val), 0.0f, 0.0f });
            } else if (code == 20 && !lwVerts.empty()) {
                lwVerts.back().y = StrToF32(val);
            } else if (code == 42 && !lwVerts.empty()) {
                lwVerts.back().bulge = StrToF32(val);
            } else if (code == 38) {
                elev = StrToF32(val);
            } else if (code == 70) {
                flags = std::atoi(val.c_str());
            }
        } else if (curType == "SPLINE") {
            if (code == 10) {
                splinePts.push_back({ StrToF32(val), 0.0f, 0.0f });
            } else if (code == 20 && !splinePts.empty()) {
                splinePts.back().y = StrToF32(val);
            } else if (code == 30 && !splinePts.empty()) {
                splinePts.back().z = StrToF32(val);
            }
        } else if (!curType.empty()) {
            switch (code) {
                case 10: x0 = StrToF32(val); break;
                case 20: y0 = StrToF32(val); break;
                case 30: z0 = StrToF32(val); break;
                case 11: x1 = StrToF32(val); break;
                case 21: y1 = StrToF32(val); break;
                case 31: z1 = StrToF32(val); break;
                case 12: x2 = StrToF32(val); break;
                case 22: y2 = StrToF32(val); break;
                case 32: z2 = StrToF32(val); break;
                case 13: x3 = StrToF32(val); hasV3 = true; break;
                case 23: y3 = StrToF32(val); hasV3 = true; break;
                case 33: z3 = StrToF32(val); hasV3 = true; break;
                case 40:
                    if (curType == "ELLIPSE") ratio = StrToF32(val);
                    else r = StrToF32(val);
                    break;
                case 41: paramStart = StrToF32(val); break;
                case 42: paramEnd = StrToF32(val); break;
                case 50: startAng = StrToF32(val); break;
                case 51: endAng = StrToF32(val); break;
                case 70: flags = std::atoi(val.c_str()); break;
                default: break;
            }
        }
    }

    flushEntity();
    flushPolyline();

    if (!sawEntitiesSection || outModel.IsEmpty()) return false;

    FinalizeCadModelBounds(outModel);
    outModel.is2D = (std::fabs(outModel.bboxMax.z - outModel.bboxMin.z) < 1e-3f);
    outModel.formatLabel = outModel.is2D ? "DXF (2D 圖面)" : "DXF (3D 圖面)";
    return true;
}
