#pragma once

#include <windows.h>
#include <string>

void RegisterVideoHostClass();
HWND CreateVideoHostWindow(HWND parentHwnd, int controlId);

bool StartEmbeddedVideo(HWND videoHostHwnd, const std::wstring& filePath);
void StopEmbeddedVideo();
void UpdateEmbeddedVideoLayout();
bool ToggleEmbeddedVideoPlayPause();
bool ToggleEmbeddedVideoMute();
bool IsEmbeddedVideoPlaying();
bool IsEmbeddedVideoMuted();
