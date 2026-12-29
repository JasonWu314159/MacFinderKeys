#include "cad_viewer.h"
#include "resource.h"

#include <GL/gl.h>
#include <algorithm>
#include <cmath>
#include <windowsx.h>

namespace {

constexpr const wchar_t* kCadViewerClass = L"MacFinderKeys_Cad3DWnd";
constexpr float kPi = 3.14159265358979323846f;

enum class RenderMode {
    ShadedWithEdges = 0,
    Wireframe = 1,
    ShadedOnly = 2
};

struct CadViewerState {
    HDC hdc = nullptr;
    HGLRC hglrc = nullptr;
    CadModel model;

    float yaw = 38.0f;
    float pitch = 24.0f;
    float zoom = 1.0f;
    float panX = 0.0f;
    float panY = 0.0f;

    bool draggingOrbit = false;
    bool draggingPan = false;
    POINT lastPt = {};

    RenderMode mode = RenderMode::ShadedWithEdges;
    bool glReady = false;
};

void SetupPerspective(float fovYDeg, float aspect, float zNear, float zFar) {
    float f = 1.0f / std::tan(fovYDeg * 0.5f * kPi / 180.0f);
    float m[16] = {};
    m[0] = f / std::max(0.01f, aspect);
    m[5] = f;
    m[10] = (zFar + zNear) / (zNear - zFar);
    m[11] = -1.0f;
    m[14] = (2.0f * zFar * zNear) / (zNear - zFar);
    glLoadMatrixf(m);
}

bool InitOpenGL(HWND hwnd, CadViewerState* st) {
    st->hdc = GetDC(hwnd);
    if (!st->hdc) return false;

    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;

    int pf = ChoosePixelFormat(st->hdc, &pfd);
    if (pf == 0) return false;
    if (!SetPixelFormat(st->hdc, pf, &pfd)) return false;

    st->hglrc = wglCreateContext(st->hdc);
    if (!st->hglrc) return false;

    if (!wglMakeCurrent(st->hdc, st->hglrc)) {
        wglDeleteContext(st->hglrc);
        st->hglrc = nullptr;
        return false;
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_NORMALIZE);
    glShadeModel(GL_SMOOTH);

    // Two-sided CAD studio lighting so inverted face normals stay cleanly visible
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_TRUE);
    const float globalAmb[4] = { 0.24f, 0.26f, 0.30f, 1.0f };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, globalAmb);

    const float keyDiff[4] = { 0.85f, 0.88f, 0.94f, 1.0f };
    const float keySpec[4] = { 0.35f, 0.38f, 0.42f, 1.0f };
    glLightfv(GL_LIGHT0, GL_DIFFUSE, keyDiff);
    glLightfv(GL_LIGHT0, GL_SPECULAR, keySpec);
    glEnable(GL_LIGHT0);

    const float fillDiff[4] = { 0.32f, 0.40f, 0.52f, 1.0f };
    glLightfv(GL_LIGHT1, GL_DIFFUSE, fillDiff);
    glEnable(GL_LIGHT1);

    st->glReady = true;
    return true;
}

void DrawBackgroundGradient() {
    glDisable(GL_LIGHTING);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glBegin(GL_QUADS);
    glColor3f(0.11f, 0.12f, 0.15f); glVertex2f(-1.0f, -1.0f); glVertex2f(1.0f, -1.0f);
    glColor3f(0.17f, 0.19f, 0.23f); glVertex2f(1.0f, 1.0f);   glVertex2f(-1.0f, 1.0f);
    glEnd();

    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);

    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void DrawAxisTriad(int viewW, int viewH, float yaw, float pitch) {
    int size = std::min(88, std::min(viewW, viewH) / 4);
    if (size < 36) return;

    glViewport(12, 12, size, size);
    glClear(GL_DEPTH_BUFFER_BIT);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1.4, 1.4, -1.4, 1.4, -4.0, 4.0);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glRotatef(pitch, 1.0f, 0.0f, 0.0f);
    glRotatef(yaw, 0.0f, 1.0f, 0.0f);
    // Align Z-up CAD convention cleanly
    glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);

    glDisable(GL_LIGHTING);
    glLineWidth(2.0f);
    glBegin(GL_LINES);
    // X axis - red
    glColor3f(0.95f, 0.36f, 0.36f); glVertex3f(0, 0, 0); glVertex3f(1.0f, 0, 0);
    // Y axis - green
    glColor3f(0.36f, 0.88f, 0.48f); glVertex3f(0, 0, 0); glVertex3f(0, 1.0f, 0);
    // Z axis - blue
    glColor3f(0.35f, 0.65f, 1.00f); glVertex3f(0, 0, 0); glVertex3f(0, 0, 1.0f);
    glEnd();
    glLineWidth(1.0f);
}

void RenderCadScene(HWND hwnd, CadViewerState* st) {
    if (!st || !st->glReady || !st->hdc || !st->hglrc) return;

    RECT rc = {};
    GetClientRect(hwnd, &rc);
    int w = std::max<int>(1, rc.right - rc.left);
    int h = std::max<int>(1, rc.bottom - rc.top);

    wglMakeCurrent(st->hdc, st->hglrc);
    glViewport(0, 0, w, h);
    glClearColor(0.12f, 0.13f, 0.16f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    DrawBackgroundGradient();

    if (!st->model.IsEmpty()) {
        glMatrixMode(GL_PROJECTION);
        SetupPerspective(40.0f, static_cast<float>(w) / static_cast<float>(h), 0.02f, 100.0f);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();

        // Place camera lights in eye space
        const float keyPos[4] = { 1.5f, 2.2f, 3.0f, 0.0f };
        const float fillPos[4] = { -2.0f, -1.2f, 1.0f, 0.0f };
        glLightfv(GL_LIGHT0, GL_POSITION, keyPos);
        glLightfv(GL_LIGHT1, GL_POSITION, fillPos);

        float camDist = 3.1f / std::max(0.08f, st->zoom);
        glTranslatef(st->panX, st->panY, -camDist);
        glRotatef(st->pitch, 1.0f, 0.0f, 0.0f);
        glRotatef(st->yaw, 0.0f, 1.0f, 0.0f);

        // CAD models (STL/STEP/Inventor) are typically Z-up -> rotate -90° around X so Z points up on screen
        glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);

        float invR = 1.0f / std::max(1e-5f, st->model.radius);
        glScalef(invR, invR, invR);
        glTranslatef(-st->model.center.x, -st->model.center.y, -st->model.center.z);

        const bool hasTris = !st->model.triPositions.empty();
        const bool hasLines = !st->model.linePositions.empty();

        if (hasTris) {
            glEnableClientState(GL_VERTEX_ARRAY);
            glEnableClientState(GL_NORMAL_ARRAY);
            glVertexPointer(3, GL_FLOAT, 0, st->model.triPositions.data());
            glNormalPointer(GL_FLOAT, 0, st->model.triNormals.data());

            if (st->mode == RenderMode::Wireframe) {
                glDisable(GL_LIGHTING);
                glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
                glColor3f(0.45f, 0.78f, 1.0f);
                glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(st->model.triPositions.size() / 3));
                glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            } else {
                glEnable(GL_LIGHTING);
                glEnable(GL_COLOR_MATERIAL);
                glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
                const float spec[4] = { 0.28f, 0.30f, 0.34f, 1.0f };
                glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
                glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 36.0f);

                // Push shaded faces slightly back so overlaid STEP/wireframe edges never Z-fight
                glEnable(GL_POLYGON_OFFSET_FILL);
                glPolygonOffset(1.0f, 1.0f);
                const bool hasColors = (st->model.triColors.size() == st->model.triPositions.size() &&
                                        !st->model.triColors.empty());
                if (hasColors) {
                    glEnableClientState(GL_COLOR_ARRAY);
                    glColorPointer(3, GL_FLOAT, 0, st->model.triColors.data());
                } else {
                    glColor3f(0.56f, 0.71f, 0.86f);
                }
                glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(st->model.triPositions.size() / 3));
                if (hasColors) {
                    glDisableClientState(GL_COLOR_ARRAY);
                }
                glDisable(GL_POLYGON_OFFSET_FILL);
                glDisable(GL_COLOR_MATERIAL);
            }

            glDisableClientState(GL_NORMAL_ARRAY);
            glDisableClientState(GL_VERTEX_ARRAY);
        }

        // Draw 3D CAD edges (STEP curves/circles/lines)
        if (hasLines && (st->mode != RenderMode::ShadedOnly || !hasTris)) {
            glDisable(GL_LIGHTING);
            glEnable(GL_LINE_SMOOTH);
            glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
            glLineWidth(hasTris ? 1.35f : 1.5f);
            glColor3f(0.84f, 0.93f, 1.0f);

            glEnableClientState(GL_VERTEX_ARRAY);
            glVertexPointer(3, GL_FLOAT, 0, st->model.linePositions.data());
            glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(st->model.linePositions.size() / 3));
            glDisableClientState(GL_VERTEX_ARRAY);

            glLineWidth(1.0f);
            glDisable(GL_LINE_SMOOTH);
        }

        DrawAxisTriad(w, h, st->yaw, st->pitch);
    }

    SwapBuffers(st->hdc);
}

LRESULT CALLBACK CadViewerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* s = new CadViewerState();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
            InitOpenGL(hwnd, s);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            BeginPaint(hwnd, &ps);
            RenderCadScene(hwnd, st);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_LBUTTONDOWN:
            if (st) {
                SetFocus(hwnd);
                SetCapture(hwnd);
                st->draggingOrbit = true;
                st->lastPt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            }
            return 0;

        case WM_LBUTTONUP:
            if (st && st->draggingOrbit) {
                st->draggingOrbit = false;
                ReleaseCapture();
            }
            return 0;

        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
            if (st) {
                SetFocus(hwnd);
                SetCapture(hwnd);
                st->draggingPan = true;
                st->lastPt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            }
            return 0;

        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            if (st && st->draggingPan) {
                st->draggingPan = false;
                ReleaseCapture();
            }
            return 0;

        case WM_MOUSEMOVE:
            if (st && (st->draggingOrbit || st->draggingPan)) {
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);
                int dx = x - st->lastPt.x;
                int dy = y - st->lastPt.y;
                st->lastPt = { x, y };

                if (st->draggingOrbit) {
                    st->yaw += dx * 0.55f;
                    st->pitch = std::clamp(st->pitch + dy * 0.55f, -89.0f, 89.0f);
                } else if (st->draggingPan) {
                    float scale = 0.0045f / std::max(0.15f, st->zoom);
                    st->panX += dx * scale;
                    st->panY -= dy * scale;
                }
                RenderCadScene(hwnd, st);
            }
            return 0;

        case WM_MOUSEWHEEL:
            if (st) {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                float factor = (delta > 0) ? 1.14f : (1.0f / 1.14f);
                st->zoom = std::clamp(st->zoom * factor, 0.15f, 12.0f);
                RenderCadScene(hwnd, st);
            }
            return 0;

        case WM_LBUTTONDBLCLK:
            ResetCadViewerCamera(hwnd);
            return 0;

        case WM_KEYDOWN:
            if (wParam == 'R') {
                ResetCadViewerCamera(hwnd);
                return 0;
            }
            if (wParam == 'W') {
                PostMessageW(GetParent(hwnd), WM_COMMAND, IDC_PREVIEW_CAD_MODE_BTN, 0);
                return 0;
            }
            break;

        case WM_DESTROY:
            if (st) {
                if (st->hglrc) {
                    wglMakeCurrent(nullptr, nullptr);
                    wglDeleteContext(st->hglrc);
                    st->hglrc = nullptr;
                }
                if (st->hdc) {
                    ReleaseDC(hwnd, st->hdc);
                    st->hdc = nullptr;
                }
                delete st;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void RegisterCadViewerClass() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = CadViewerWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = kCadViewerClass;
    RegisterClassExW(&wc);
}

HWND CreateCadViewerWindow(HWND parentHwnd, int controlId) {
    return CreateWindowExW(
        0, kCadViewerClass, L"",
        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, 100, 100, parentHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(controlId)),
        GetModuleHandleW(nullptr), nullptr);
}

void DestroyCadViewerWindow(HWND viewerHwnd) {
    if (viewerHwnd) DestroyWindow(viewerHwnd);
}

void SetCadViewerModel(HWND viewerHwnd, CadModel&& model) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(viewerHwnd, GWLP_USERDATA));
    if (!st) return;
    st->model = std::move(model);
    st->yaw = st->model.is2D ? 0.0f : 38.0f;
    st->pitch = st->model.is2D ? 90.0f : 24.0f;
    st->zoom = 1.0f;
    st->panX = 0.0f;
    st->panY = 0.0f;
    st->mode = RenderMode::ShadedWithEdges;
    InvalidateRect(viewerHwnd, nullptr, FALSE);
}

void ClearCadViewerModel(HWND viewerHwnd) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(viewerHwnd, GWLP_USERDATA));
    if (!st) return;
    st->model = CadModel{};
}

void ToggleCadViewerRenderMode(HWND viewerHwnd) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(viewerHwnd, GWLP_USERDATA));
    if (!st) return;
    int next = (static_cast<int>(st->mode) + 1) % 3;
    st->mode = static_cast<RenderMode>(next);
    RenderCadScene(viewerHwnd, st);
}

void ResetCadViewerCamera(HWND viewerHwnd) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(viewerHwnd, GWLP_USERDATA));
    if (!st) return;
    st->yaw = st->model.is2D ? 0.0f : 38.0f;
    st->pitch = st->model.is2D ? 90.0f : 24.0f;
    st->zoom = 1.0f;
    st->panX = 0.0f;
    st->panY = 0.0f;
    RenderCadScene(viewerHwnd, st);
}

const wchar_t* GetCadViewerModeLabel(HWND viewerHwnd) {
    auto* st = reinterpret_cast<CadViewerState*>(GetWindowLongPtrW(viewerHwnd, GWLP_USERDATA));
    if (!st) return L"模式：實體";
    switch (st->mode) {
        case RenderMode::ShadedWithEdges: return L"顯示：實體+邊線";
        case RenderMode::Wireframe:       return L"顯示：線框";
        case RenderMode::ShadedOnly:      return L"顯示：純實體";
        default:                          return L"顯示：實體+邊線";
    }
}
