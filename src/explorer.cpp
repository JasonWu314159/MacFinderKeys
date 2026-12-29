#include "explorer.h"

#include <exdisp.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlwapi.h>

namespace {

bool ClassNameEquals(HWND hwnd, const wchar_t* target) {
    if (!hwnd) return false;
    wchar_t buf[128] = {};
    int len = GetClassNameW(hwnd, buf, 128);
    if (len <= 0) return false;
    return wcscmp(buf, target) == 0;
}

bool ExtractPathsFromShellView(IShellView* pShellView, std::vector<std::wstring>& outPaths) {
    if (!pShellView) return false;

    IFolderView* pFolderView = nullptr;
    if (FAILED(pShellView->QueryInterface(IID_IFolderView, reinterpret_cast<void**>(&pFolderView))) || !pFolderView) {
        return false;
    }

    IShellItemArray* pItems = nullptr;
    HRESULT hr = pFolderView->Items(SVGIO_SELECTION | SVGIO_FLAG_VIEWORDER,
                                    IID_IShellItemArray,
                                    reinterpret_cast<void**>(&pItems));
    if (SUCCEEDED(hr) && pItems) {
        DWORD count = 0;
        if (SUCCEEDED(pItems->GetCount(&count))) {
            for (DWORD i = 0; i < count; ++i) {
                IShellItem* pItem = nullptr;
                if (SUCCEEDED(pItems->GetItemAt(i, &pItem)) && pItem) {
                    PWSTR pszPath = nullptr;
                    if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                        outPaths.emplace_back(pszPath);
                        CoTaskMemFree(pszPath);
                    }
                    pItem->Release();
                }
            }
        }
        pItems->Release();
    }

    pFolderView->Release();
    return !outPaths.empty();
}

} // namespace

bool DetectExplorerFileList(ExplorerContext& ctx) {
    ctx = ExplorerContext{};
    HWND fg = GetForegroundWindow();
    if (!fg) return false;

    wchar_t fgClass[128] = {};
    if (GetClassNameW(fg, fgClass, 128) <= 0) return false;

    bool isExplorer = (wcscmp(fgClass, L"CabinetWClass") == 0 || wcscmp(fgClass, L"ExploreWClass") == 0);
    bool isDesktop = false;
    if (!isExplorer && (wcscmp(fgClass, L"Progman") == 0 || wcscmp(fgClass, L"WorkerW") == 0)) {
        if (FindWindowExW(fg, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            isDesktop = true;
        }
    }
    if (!isExplorer && !isDesktop) {
        return false;
    }

    DWORD threadId = GetWindowThreadProcessId(fg, nullptr);
    GUITHREADINFO gui = {};
    gui.cbSize = sizeof(gui);
    if (!GetGUIThreadInfo(threadId, &gui)) {
        return false;
    }

    // Do not intercept while a menu is open, window is moving/sizing, or text caret is blinking.
    if (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE | GUI_CARETBLINKING)) {
        return false;
    }

    HWND focus = gui.hwndFocus;
    if (!focus) return false;

    wchar_t focusClass[128] = {};
    if (GetClassNameW(focus, focusClass, 128) <= 0) return false;

    // Only match the actual file list view (DirectUIHWND in Explorer, SysListView32 on Desktop/classic view).
    // Inline rename uses an "Edit" child window, navigation tree uses "SysTreeView32",
    // address/search bars use "Edit" or Win11 XAML "Windows.UI.Input.InputSite.WindowClass" — all safely excluded.
    bool validFocusClass = (wcscmp(focusClass, L"DirectUIHWND") == 0 ||
                            wcscmp(focusClass, L"SysListView32") == 0);
    if (!validFocusClass) {
        return false;
    }

    // Verify that focusHwnd is a descendant of SHELLDLL_DefView (distinguishes the file list
    // from Explorer's Ribbon / Command Bar / Details Pane / Address Bar DirectUIHWNDs).
    HWND defView = nullptr;
    HWND tabWnd = nullptr;
    HWND cur = GetParent(focus);
    for (int depth = 0; cur && depth < 8; ++depth) {
        if (!defView && ClassNameEquals(cur, L"SHELLDLL_DefView")) {
            defView = cur;
        }
        if (!tabWnd && ClassNameEquals(cur, L"ShellTabWindowClass")) {
            tabWnd = cur;
        }
        if (cur == fg) break;
        cur = GetParent(cur);
    }

    if (!defView) {
        return false;
    }

    ctx.isExplorerFileList = true;
    ctx.isDesktop = isDesktop;
    ctx.fgHwnd = fg;
    ctx.focusHwnd = focus;
    ctx.defViewHwnd = defView;
    ctx.tabHwnd = tabWnd;
    return true;
}

std::vector<std::wstring> GetSelectedExplorerPaths(const ExplorerContext& ctx) {
    std::vector<std::wstring> paths;
    if (!ctx.isExplorerFileList || !ctx.fgHwnd) {
        return paths;
    }

    IShellWindows* pShellWindows = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                  IID_IShellWindows, reinterpret_cast<void**>(&pShellWindows));
    if (FAILED(hr) || !pShellWindows) {
        return paths;
    }

    if (ctx.isDesktop) {
        VARIANT vEmpty;
        VariantInit(&vEmpty);
        long lHwnd = 0;
        IDispatch* pDisp = nullptr;
        hr = pShellWindows->FindWindowSW(&vEmpty, &vEmpty, SWC_DESKTOP, &lHwnd, SWFO_NEEDDISPATCH, &pDisp);
        if (SUCCEEDED(hr) && pDisp) {
            IServiceProvider* pSp = nullptr;
            if (SUCCEEDED(pDisp->QueryInterface(IID_IServiceProvider, reinterpret_cast<void**>(&pSp))) && pSp) {
                IShellBrowser* pBrowser = nullptr;
                if (SUCCEEDED(pSp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser,
                                                reinterpret_cast<void**>(&pBrowser))) && pBrowser) {
                    IShellView* pView = nullptr;
                    if (SUCCEEDED(pBrowser->QueryActiveShellView(&pView)) && pView) {
                        ExtractPathsFromShellView(pView, paths);
                        pView->Release();
                    }
                    pBrowser->Release();
                }
                pSp->Release();
            }
            pDisp->Release();
        }
        pShellWindows->Release();
        return paths;
    }

    // File Explorer (handles both Windows 10 and Windows 11 multi-tab Explorer)
    long count = 0;
    if (SUCCEEDED(pShellWindows->get_Count(&count))) {
        IShellView* fallbackView = nullptr;

        for (long i = 0; i < count; ++i) {
            VARIANT vi;
            VariantInit(&vi);
            vi.vt = VT_I4;
            vi.lVal = i;

            IDispatch* pDisp = nullptr;
            if (FAILED(pShellWindows->Item(vi, &pDisp)) || !pDisp) {
                continue;
            }

            IWebBrowserApp* pApp = nullptr;
            if (SUCCEEDED(pDisp->QueryInterface(IID_IWebBrowserApp, reinterpret_cast<void**>(&pApp))) && pApp) {
                SHANDLE_PTR shwnd = 0;
                if (SUCCEEDED(pApp->get_HWND(&shwnd)) && reinterpret_cast<HWND>(shwnd) == ctx.fgHwnd) {
                    IServiceProvider* pSp = nullptr;
                    if (SUCCEEDED(pApp->QueryInterface(IID_IServiceProvider, reinterpret_cast<void**>(&pSp))) && pSp) {
                        IShellBrowser* pBrowser = nullptr;
                        if (SUCCEEDED(pSp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser,
                                                        reinterpret_cast<void**>(&pBrowser))) && pBrowser) {
                            IShellView* pView = nullptr;
                            if (SUCCEEDED(pBrowser->QueryActiveShellView(&pView)) && pView) {
                                HWND viewHwnd = nullptr;
                                pView->GetWindow(&viewHwnd);

                                HWND browserHwnd = nullptr;
                                pBrowser->GetWindow(&browserHwnd);

                                bool exactMatch = false;
                                if (ctx.defViewHwnd && viewHwnd == ctx.defViewHwnd) {
                                    exactMatch = true;
                                } else if (ctx.tabHwnd && browserHwnd == ctx.tabHwnd) {
                                    exactMatch = true;
                                } else if (viewHwnd && ctx.focusHwnd &&
                                           (viewHwnd == ctx.focusHwnd || IsChild(viewHwnd, ctx.focusHwnd))) {
                                    exactMatch = true;
                                }

                                if (exactMatch) {
                                    ExtractPathsFromShellView(pView, paths);
                                    pView->Release();
                                    pBrowser->Release();
                                    pSp->Release();
                                    pApp->Release();
                                    pDisp->Release();
                                    break;
                                } else if (!fallbackView) {
                                    fallbackView = pView;
                                    fallbackView->AddRef();
                                }
                                pView->Release();
                            }
                            pBrowser->Release();
                        }
                        pSp->Release();
                    }
                }
                pApp->Release();
            }
            pDisp->Release();
        }

        if (paths.empty() && fallbackView) {
            ExtractPathsFromShellView(fallbackView, paths);
        }
        if (fallbackView) {
            fallbackView->Release();
        }
    }

    pShellWindows->Release();
    return paths;
}

bool RecycleExplorerFiles(const std::vector<std::wstring>& paths, HWND ownerHwnd) {
    if (paths.empty()) return false;

    IFileOperation* pOp = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                  IID_IFileOperation, reinterpret_cast<void**>(&pOp));
    if (FAILED(hr) || !pOp) {
        return false;
    }

    pOp->SetOwnerWindow(ownerHwnd);
    pOp->SetOperationFlags(FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE);

    size_t queued = 0;
    for (const auto& path : paths) {
        IShellItem* pItem = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                                  IID_IShellItem, reinterpret_cast<void**>(&pItem))) && pItem) {
            if (SUCCEEDED(pOp->DeleteItem(pItem, nullptr))) {
                ++queued;
            }
            pItem->Release();
        }
    }

    bool handled = false;
    if (queued > 0) {
        hr = pOp->PerformOperations();
        BOOL aborted = FALSE;
        pOp->GetAnyOperationsAborted(&aborted);
        // Treat both success and user-canceled confirmation as handled so we never fall back to a second delete.
        handled = SUCCEEDED(hr) || (aborted != FALSE);
    }

    pOp->Release();
    return handled;
}

bool DuplicateExplorerFiles(const std::vector<std::wstring>& paths, HWND ownerHwnd) {
    if (paths.empty()) return false;

    // Prefer modern IFileOperation with FOFX_ADDUNDORECORD so a multi-file duplicate
    // registers as a single atomic Ctrl+Z undo record on Windows 10/11 File Explorer.
    IFileOperation* pOp = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                  IID_IFileOperation, reinterpret_cast<void**>(&pOp));
    if (SUCCEEDED(hr) && pOp) {
        pOp->SetOwnerWindow(ownerHwnd);
        pOp->SetOperationFlags(FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_RENAMEONCOLLISION | FOF_NOCONFIRMMKDIR);

        size_t queued = 0;
        for (const auto& src : paths) {
            size_t slash = src.find_last_of(L"\\/");
            if (slash == std::wstring::npos || slash == 0) continue;

            std::wstring parentDir = src.substr(0, slash);
            if (parentDir.size() == 2 && parentDir[1] == L':') {
                parentDir += L"\\";
            }

            IShellItem* pSrc = nullptr;
            IShellItem* pDstDir = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(src.c_str(), nullptr,
                                                      IID_IShellItem, reinterpret_cast<void**>(&pSrc))) && pSrc) {
                if (SUCCEEDED(SHCreateItemFromParsingName(parentDir.c_str(), nullptr,
                                                          IID_IShellItem, reinterpret_cast<void**>(&pDstDir))) && pDstDir) {
                    if (SUCCEEDED(pOp->CopyItem(pSrc, pDstDir, nullptr, nullptr))) {
                        ++queued;
                    }
                    pDstDir->Release();
                }
                pSrc->Release();
            }
        }

        bool ok = false;
        if (queued > 0) {
            hr = pOp->PerformOperations();
            BOOL aborted = FALSE;
            pOp->GetAnyOperationsAborted(&aborted);
            ok = SUCCEEDED(hr) && (aborted == FALSE);
        }
        pOp->Release();
        return ok;
    }

    // Legacy fallback only if CLSID_FileOperation could not be created
    bool anySucceeded = false;
    for (const auto& src : paths) {
        size_t slash = src.find_last_of(L"\\/");
        if (slash == std::wstring::npos || slash == 0) continue;

        std::wstring parentDir = src.substr(0, slash);
        if (parentDir.size() == 2 && parentDir[1] == L':') {
            parentDir += L"\\";
        }

        std::wstring fromBuf = src;
        fromBuf.push_back(L'\0');
        fromBuf.push_back(L'\0');

        std::wstring toBuf = parentDir;
        toBuf.push_back(L'\0');
        toBuf.push_back(L'\0');

        SHFILEOPSTRUCTW op = {};
        op.hwnd = ownerHwnd;
        op.wFunc = FO_COPY;
        op.pFrom = fromBuf.c_str();
        op.pTo = toBuf.c_str();
        op.fFlags = FOF_RENAMEONCOLLISION | FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR;

        if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
            anySucceeded = true;
        }
    }
    return anySucceeded;
}
