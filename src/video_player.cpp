#include "video_player.h"
#include "resource.h"

#include <mfplay.h>
#include <propidl.h>

namespace {

constexpr const wchar_t* kVideoHostClass = L"MacFinderKeys_VideoHost";

using MFPCreateMediaPlayerFn = HRESULT(STDAPICALLTYPE*)(
    LPCWSTR, BOOL, MFP_CREATION_OPTIONS, IMFPMediaPlayerCallback*, HWND, IMFPMediaPlayer**);

HMODULE g_mfplayMod = nullptr;
MFPCreateMediaPlayerFn g_createPlayerFn = nullptr;
IMFPMediaPlayer* g_player = nullptr;
bool g_isPlaying = false;
bool g_isMuted = false;

bool EnsureMfPlayLoaded() {
    if (g_createPlayerFn) return true;
    g_mfplayMod = LoadLibraryW(L"mfplay.dll");
    if (!g_mfplayMod) return false;
    g_createPlayerFn = reinterpret_cast<MFPCreateMediaPlayerFn>(
        reinterpret_cast<void*>(GetProcAddress(g_mfplayMod, "MFPCreateMediaPlayer")));
    return g_createPlayerFn != nullptr;
}

LRESULT CALLBACK VideoHostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_player) {
                g_player->UpdateVideo();
                return 1;
            }
            break;

        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (g_player) {
                g_player->UpdateVideo();
            } else {
                RECT rc = {};
                GetClientRect(hwnd, &rc);
                HBRUSH br = CreateSolidBrush(RGB(16, 16, 18));
                FillRect(hdc, &rc, br);
                DeleteObject(br);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_SIZE:
            if (g_player) g_player->UpdateVideo();
            return 0;

        case WM_LBUTTONUP:
            // Clicking on the video canvas toggles play/pause and updates bottom bar button label
            PostMessageW(GetParent(hwnd), WM_COMMAND, IDC_PREVIEW_VIDEO_PLAY_BTN, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void RegisterVideoHostClass() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = VideoHostWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kVideoHostClass;
    RegisterClassExW(&wc);
}

HWND CreateVideoHostWindow(HWND parentHwnd, int controlId) {
    return CreateWindowExW(
        0, kVideoHostClass, L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 100, 100, parentHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(controlId)),
        GetModuleHandleW(nullptr), nullptr);
}

bool StartEmbeddedVideo(HWND videoHostHwnd, const std::wstring& filePath) {
    StopEmbeddedVideo();
    if (!videoHostHwnd || !EnsureMfPlayLoaded()) return false;

    HRESULT hr = g_createPlayerFn(
        filePath.c_str(),
        TRUE, // start playback immediately
        0,
        nullptr,
        videoHostHwnd,
        &g_player);
    if (FAILED(hr) || !g_player) {
        g_player = nullptr;
        return false;
    }

    g_isPlaying = true;
    g_isMuted = false;
    g_player->UpdateVideo();
    return true;
}

void StopEmbeddedVideo() {
    if (g_player) {
        g_player->Stop();
        g_player->Shutdown();
        g_player->Release();
        g_player = nullptr;
    }
    g_isPlaying = false;
    g_isMuted = false;
}

void UpdateEmbeddedVideoLayout() {
    if (g_player) {
        g_player->UpdateVideo();
    }
}

bool ToggleEmbeddedVideoPlayPause() {
    if (!g_player) return false;

    MFP_MEDIAPLAYER_STATE st = MFP_MEDIAPLAYER_STATE_EMPTY;
    if (SUCCEEDED(g_player->GetState(&st))) {
        if (st == MFP_MEDIAPLAYER_STATE_PLAYING) {
            g_player->Pause();
            g_isPlaying = false;
            return false;
        }
        if (st == MFP_MEDIAPLAYER_STATE_STOPPED) {
            PROPVARIANT pos;
            PropVariantInit(&pos);
            pos.vt = VT_I8;
            pos.hVal.QuadPart = 0;
            g_player->SetPosition(GUID_NULL, &pos);
            PropVariantClear(&pos);
        }
        g_player->Play();
        g_isPlaying = true;
        return true;
    }
    return g_isPlaying;
}

bool ToggleEmbeddedVideoMute() {
    if (!g_player) return false;
    BOOL muted = FALSE;
    if (SUCCEEDED(g_player->GetMute(&muted))) {
        g_isMuted = (muted == FALSE);
        g_player->SetMute(g_isMuted ? TRUE : FALSE);
    }
    return g_isMuted;
}

bool IsEmbeddedVideoPlaying() {
    if (!g_player) return false;
    MFP_MEDIAPLAYER_STATE st = MFP_MEDIAPLAYER_STATE_EMPTY;
    if (SUCCEEDED(g_player->GetState(&st))) {
        g_isPlaying = (st == MFP_MEDIAPLAYER_STATE_PLAYING);
    }
    return g_isPlaying;
}

bool IsEmbeddedVideoMuted() {
    return g_isMuted;
}
