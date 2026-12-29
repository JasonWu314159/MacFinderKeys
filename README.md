# MacFinderKeys

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-0078D6?logo=windows)](#)
[![Language](https://img.shields.io/badge/C%2B%2B-17%20Win32%20API-00599C?logo=cplusplus)](#)
[![Release](https://img.shields.io/github/v/release/JasonWu314159/MacFinderKeys?label=Download)](https://github.com/JasonWu314159/MacFinderKeys/releases/latest)
[![License](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

輕量、原生的 Windows 常駐工具，在 Windows 10 / 11 的**檔案總管（含 Win11 多分頁）**與**桌面**中還原 macOS Finder 的檔案操作手感與空白鍵快速預覽（Quick Look）。

- **一鍵 Windows 安裝程式**：免管理員權限（安裝至使用者目錄）、自動建立開始功能表捷徑、可勾選開機自動啟動，並支援從 Windows「設定 → 應用程式」完整解除安裝
- **純原生 C++ / Win32 API**：無需安裝 `.NET`、`Python` 或 `AutoHotkey`，低記憶體常駐系統匣
- **精準防誤觸**：只在檔案總管與桌面檔案清單攔截，不干擾改名輸入、搜尋框、網址列或其他程式
- **Per-Monitor DPI v2**：高解析度與多螢幕環境下介面與預覽畫面清晰銳利

---

## 下載與安裝

前往 **[Releases 最新版本](https://github.com/JasonWu314159/MacFinderKeys/releases/latest)** 下載 Windows x64 安裝包：

1. 下載並執行 **`MacFinderKeys-Setup-x64.exe`**（適用 Windows 10 / 11 64 位元）。
2. 依安裝精靈點擊**開始安裝**即可自動建立桌面與開始功能表捷徑（開機自動啟動預設關閉，可於安裝時或系統匣選單中自行開啟）。
3. 安裝完成後，原本下載的 `MacFinderKeys-Setup-x64.exe` 可直接刪除；程式會常駐於右下角**系統匣（System Tray）**。

### 更新與解除安裝
- **更新**：支援**啟動時自動檢查更新**（預設開啟，可於系統匣右鍵選單開關）與**一鍵靜默更新**。發現新版並確認後，會自動從官方 GitHub Releases 下載新版 `MacFinderKeys-Setup-x64.exe`、驗證 **SHA-256 完整性**，接著靜默覆蓋升級並自動重啟（個人設定完整保留；更新失敗會自動保留舊版並提示）。
- **解除安裝**（任選一種方式，解除安裝時可選擇保留個人設定或完整清除資料）：
  - **系統匣右鍵選單** → 點擊「**徹底解除安裝 MacFinderKeys...**」
  - **Windows 設定** →「應用程式 → 已安裝的應用程式 → MacFinderKeys → 解除安裝」
  - 重新執行 **`MacFinderKeys-Setup-x64.exe`** → 點擊左下角「**徹底移除**」按鈕

> **系統匣設定**：右鍵點擊右下角系統匣圖示，可一鍵暫停 / 啟用、個別開關每一組快捷鍵、切換開機自動啟動與「啟動時自動檢查更新」、手動**檢查更新**（一鍵下載驗證並靜默升級）或查看說明。設定檔儲存在 `%APPDATA%\MacFinderKeys\config.ini`。  
> **首次執行提示**：由於為個人編譯的未簽章執行檔，Windows SmartScreen 可能會顯示「已保護您的電腦」，點選「**其他資訊 → 仍要執行**」即可。

---

## 支援快捷鍵

所有快捷鍵**僅在檔案總管或桌面選取檔案清單時生效**；正在重新命名檔案、輸入網址列/搜尋框、操作右鍵選單或開啟/存檔對話框時皆自動放行。

| 快捷鍵 | 功能 | 對應 macOS Finder | 備註 |
|---|---|---|---|
| `Space` | 快速預覽（Quick Look） | `Space` | 再按 `Space` 或 `Esc` 關閉；快速鍵入檔名搜尋時自動防誤觸（450ms 冷卻） |
| `Enter` | 重新命名檔案 / 資料夾 | `Return` | 改名狀態下按 `Enter` 正常確認 |
| `Ctrl + ↓` / `Ctrl + O` | 開啟檔案或進入資料夾 | `Cmd + ↓` / `Cmd + O` | 支援單檔與資料夾 |
| `Ctrl + ↑` | 回到上一層資料夾 | `Cmd + ↑` | 等同 `Alt + ↑` |
| `Ctrl + Backspace` | 移至資源回收筒 | `Cmd + Delete` | 不影響編輯文字時的刪詞功能 |
| `Ctrl + I` | 顯示檔案內容（簡介） | `Cmd + I` | 等同 `Alt + Enter` |
| `Ctrl + D` | 原地製作副本 | `Cmd + D` | 取代 Windows 預設會**刪除檔案**的 `Ctrl + D`，支援 `Ctrl + Z` 復原且不覆蓋剪貼簿 |
| `Ctrl + [` / `Ctrl + ]` | 上一頁 / 下一頁 | `Cmd + [` / `Cmd + ]` | 瀏覽歷史紀錄導覽 |

---

## 內建 Quick Look 預覽功能

暗色模式浮動預覽視窗（支援 Windows 11 圓角與深色標題列），自動為不同檔案選擇最佳預覽方式：

- **2D / 3D CAD 圖面與模型互動預覽**：支援 **STL（Binary / ASCII）**、**STEP / STP（ISO 10303-21 AP203 / AP214 / AP242）**、**DXF（2D 自動俯視 / 3D 等角視角，支援 LINE / CIRCLE / ARC / LWPOLYLINE / POLYLINE / SPLINE / ELLIPSE / 3DFACE）** 與 **OBJ**，內建原生 OpenGL 檢視器，支援左鍵旋轉、右鍵平移、滾輪縮放、雙擊重置視角、`W` 切換實體／邊線／線框，並顯示外框尺寸與幾何數
- **AutoCAD / Inventor / SolidWorks CAD 檔**：
  - **Inventor `.ipt` / `.iam` 互動 3D 實體預覽**：開啟時先秒開內嵌縮圖與 **iProperties 工程屬性**，並於背景非同步透過本機 Autodesk Inventor（`ApprenticeServer` 或開啟中的 `Inventor.Application`，支援 Inventor 2026+）載入真實 3D 實體網格，自動升級為可 360° 旋轉、縮放、平移、切換線框的 OpenGL 檢視器（組件支援多零件分色顯示，單位換算為 `mm`）；未安裝 Inventor 的電腦會維持顯示內嵌縮圖與屬性
  - **DWG / IDW / IPN / SLDPRT / SLDASM / SLDDRW**：支援 **DWG（R13–AutoCAD 2026 版本辨識與內嵌 PNG/BMP/WMF 縮圖）** 與 OLE 內嵌縮圖／屬性，免安裝 CAD 軟體也能預覽；若本機已安裝 CAD 軟體則自動優先取用更高畫質的系統預覽
- **影片內嵌播放**：支援 **MP4 / M4V / MOV / MKV / WMV / AVI / WebM**，透過 Windows 原生 Media Foundation 直接於預覽視窗內硬體加速播放，支援點擊畫面暫停/播放與靜音切換
- **ZIP 壓縮檔內容預覽**：支援 **ZIP / CBZ / JAR / NUPKG**（含 ZIP64），直接讀取中央目錄秒開檢視內部檔案清單、解壓大小與壓縮率
- **圖片**：PNG、JPG、JPEG、GIF、BMP、TIFF、ICO、WebP、HEIC、AVIF 等（透過 Windows WIC 解碼與 GDI+ 高畫質縮放，透明圖附暗色棋盤格背景，狀態列顯示像素尺寸）
- **純文字與程式碼**：自動偵測 UTF-8 / UTF-16 LE / UTF-16 BE / ANSI 編碼、支援 LF / CRLF 換行，暗色等寬字體且可直接選取複製
- **PDF 與 Office 文件**：透過 Windows 原生 `IPreviewHandler`（唯讀串流載入，不鎖定檔案）直接預覽 PDF、Word、Excel、PowerPoint、RTF 等
- **資料夾**：顯示子資料夾數、檔案數、本層檔案總大小與完整內容清單
- **影音與其他檔案**：透過 `IShellItemImageFactory` 顯示高解析度系統縮圖與資訊卡，並為 MP3 / WAV / WMA / MIDI 提供內建**播放 / 暫停**按鈕
- **方向鍵即時切換**：預覽視窗開啟時，點回檔案總管按方向鍵即可即時切換預覽下一個項目；按 `Ctrl + O` 或右下角按鈕可立即用預設程式開啟

---

## 專案結構

```text
.
├── src/
│   ├── main.cpp        # 進入點、DPI 設定、單一實例檢查與主訊息迴圈
│   ├── hook.cpp/h      # WH_KEYBOARD_LL 全域低階鍵盤掛鉤與安全按鍵轉譯
│   ├── explorer.cpp/h  # Win10/11（含多分頁）檔案總管與桌面選取項目查詢、副本建立
│   ├── preview.cpp/h   # 暗色 Quick Look 預覽視窗（WIC / GDI+ / IPreviewHandler / MCI）
│   ├── cad_parser.cpp/h # STL / OBJ / STEP / DXF 2D & 3D 幾何解析器
│   ├── cad_viewer.cpp/h # 原生 OpenGL 互動式 2D / 3D CAD 預覽視窗
│   ├── cad_ole.cpp/h   # DWG / Inventor (IPT/IAM) / SolidWorks 內嵌縮圖與屬性解析器
│   ├── inventor_loader.cpp/h # 非同步 COM (IDispatch) Inventor Apprentice/App 3D 實體載入器
│   ├── zip_preview.cpp/h # ZIP / ZIP64 中央目錄秒速內容清單解析器
│   ├── video_player.cpp/h # Windows Media Foundation 內嵌影片播放器
│   ├── tray.cpp/h      # 系統匣圖示、右鍵選單與說明視窗
│   ├── updater.cpp/h   # WinHTTP 非同步檢查 GitHub 更新與自動下載安裝程式
│   ├── config.cpp/h    # INI 設定讀寫與 Windows 開機自動啟動（HKCU Run）
│   ├── version.h       # 版本號與 GitHub 儲存庫常數
│   └── resource.h      # 資源與視窗訊息 ID 定義
├── installer/
│   ├── setup.cpp       # 原生 Windows 安裝精靈與內建解除安裝程式
│   ├── setup.rc        # 內嵌 MacFinderKeys.exe 資源的安裝檔定義
│   └── setup_resource.h
├── res/
│   ├── app.ico         # 多解析度 Finder 風格應用程式圖示（16/32/48/256px）
│   ├── app.manifest    # Common Controls v6 與 Per-Monitor DPI v2 清單
│   └── app.rc          # Windows 資源檔與版本資訊
├── .github/workflows/
│   └── release.yml     # Tag 推送自動編譯並發布 GitHub Release
└── Makefile
```

---

## 自行編譯

本專案使用標準 Win32 API 與 C++17，無第三方函式庫依賴，可在 macOS、Linux 或 Windows (MSYS2) 上使用 MinGW-w64 編譯出綠色版與安裝程式：

### macOS (Homebrew)
```bash
brew install mingw-w64
make clean && make
```

### Ubuntu / Debian
```bash
sudo apt-get install g++-mingw-w64-x86-64 binutils-mingw-w64-x86-64
make clean && make
```

編譯完成後會產出：
- `dist/MacFinderKeys-Setup-x64.exe`（Windows x64 安裝程式）
- `dist/MacFinderKeys.exe`（主程式執行檔，已內嵌於安裝程式中）

---

## License

本專案採用 [MIT License](LICENSE) 授權。
