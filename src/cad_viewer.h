#pragma once

#include <windows.h>
#include "cad_parser.h"

void RegisterCadViewerClass();
HWND CreateCadViewerWindow(HWND parentHwnd, int controlId);
void DestroyCadViewerWindow(HWND viewerHwnd);

void SetCadViewerModel(HWND viewerHwnd, CadModel&& model);
void ClearCadViewerModel(HWND viewerHwnd);
void ToggleCadViewerRenderMode(HWND viewerHwnd);
void ResetCadViewerCamera(HWND viewerHwnd);
const wchar_t* GetCadViewerModeLabel(HWND viewerHwnd);
