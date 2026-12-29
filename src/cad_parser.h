#pragma once

#include <cstddef>
#include <string>
#include <vector>

struct CadVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct CadModel {
    // Shaded triangle geometry (3 floats per vertex, 3 vertices per triangle)
    std::vector<float> triPositions;
    std::vector<float> triNormals;
    // Optional per-vertex RGB colors (3 floats per vertex, same size as triPositions; empty = uniform steel blue)
    std::vector<float> triColors;

    // 3D edge / wireframe geometry (3 floats per vertex, 2 vertices per segment)
    std::vector<float> linePositions;

    CadVec3 bboxMin = {};
    CadVec3 bboxMax = {};
    CadVec3 center = {};
    float radius = 1.0f;

    size_t triangleCount = 0;
    size_t edgeCount = 0;
    size_t faceCount = 0;
    bool is2D = false;

    std::string formatLabel;
    std::string cadInfo;
    std::string productSummary;

    bool IsEmpty() const {
        return triPositions.empty() && linePositions.empty();
    }
};

// Loads binary/ASCII STL, Wavefront OBJ, ISO-10303-21 STEP (.step/.stp), or AutoCAD DXF (.dxf).
bool ParseStlFromBuffer(const unsigned char* data, size_t size, CadModel& outModel);
bool ParseObjFromBuffer(const unsigned char* data, size_t size, CadModel& outModel);
bool ParseStepFromBuffer(const unsigned char* data, size_t size, CadModel& outModel);
bool ParseDxfFromBuffer(const unsigned char* data, size_t size, CadModel& outModel);

// Helper that computes bounding box, center, and bounding radius from loaded geometry.
void FinalizeCadModelBounds(CadModel& model);
