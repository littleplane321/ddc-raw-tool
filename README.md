# ddc_tool

`ddc_tool` 是一個 Windows 桌面與命令列工具，透過顯示卡廠商的原始 I2C 介面，對 DisplayPort 與 HDMI 螢幕直接收發 DDC/CI 指令並讀取 EDID。

程式在執行期動態載入廠商 DLL，不對任何顯卡 SDK 靜態連結。單一執行檔 `ddc_tool.exe` 即可在 NVIDIA、Intel、AMD 或多卡混插的環境執行。若三家顯卡後端都無法使用，程式會自動退回 Windows Monitor Configuration API（`Dxva2.dll`）。

不帶任何參數執行 `ddc_tool.exe`（或直接雙擊）會開啟繁體中文原生 Win32 圖形介面（GUI）；帶任何參數（含 `-h` 或 `--help`）則維持純命令列（CLI）模式，不會開啟視窗。

## 主要功能

- 支援四種後端：NVIDIA NVAPI、Intel IGCL、AMD ADL，以及 Windows `Dxva2.dll` 後備路徑。
- 提供原生 Win32 繁體中文 GUI 與 CLI 雙模式，共用同一套 `ddc::Engine` 核心邏輯與支援清單管制。
- 讀寫標準 VCP 屬性（`getvcp`、`setvcp`、`--save`）並擷取分段 capabilities 字串（`caps`）。
- 傳送與接收任意 DDC/CI payload（`raw`），單次 payload 上限 120 bytes，支援廠商自訂 VCP 碼。
- 讀取、匯出（`dumpedid`）並解碼（`edid`）螢幕原始 EDID 資料。
- 內建編譯期 PNPID 支援清單管制，所有透過 I2C `0x6E` 傳送的 DDC/CI 流量都必須先通過清單比對。

## 建置方式

環境需求為 Windows 與任一支援 C++17 的編譯器（MinGW-w64 `g++` 或 Visual Studio MSVC `cl.exe`）。

執行建置腳本：

```bat
build.bat
```

`build.bat` 會依序尋找環境變數 `GPP`、`PATH` 中的 `g++`、WinGet/MSYS2/Chocolatey/Scoop 常見路徑，以及 Visual Studio 的 `cl.exe`。編譯時透過 `src\gui.rc` 內嵌 [src/app.manifest](src/app.manifest)（啟用 Common Controls v6 與 Per-Monitor DPI），產出靜態連結的單一執行檔 `ddc_tool.exe`，不需要額外的執行期 DLL。

如需手動指定編譯器路徑：

```bat
set "GPP=C:\path\to\g++.exe" && build.bat
```

## 設定支援清單

工具預設只在 [src/supportlist.cpp](src/supportlist.cpp) 的 `kSupportList` 陣列中放置範例佔位值 `ABC1234`。程式刻意不提供執行期設定檔、命令列旗標或環境變數來繞過清單，要支援特定螢幕時請依照下列步驟操作。

1. 先執行 `ddc_tool.exe list`（或開啟 GUI 查看上方裝置清單）查詢接上電腦的螢幕 PNPID（此操作只讀取 EDID，不受清單限制）。
2. 開啟 [src/supportlist.cpp](src/supportlist.cpp)，將目標 PNPID 加入 `kSupportList` 陣列。
3. 重新執行 `build.bat` 編譯 `ddc_tool.exe`。

管制規則摘要：

- 讀取 EDID（I2C `0xA0`）永遠允許，`list`、`dumpedid` 與 `edid` 不受支援清單限制。
- 所有經由 DDC/CI 通道（I2C `0x6E`）的讀寫指令（`getvcp`、`setvcp`、`caps`、`raw`）都受支援清單管制。
- 無法讀取 EDID 而缺少 PNPID 的螢幕一律視為不支援。

## 圖形介面（GUI）

不帶參數啟動 `ddc_tool.exe` 會開啟繁體中文原生 Win32 視窗。從檔案總管雙擊啟動時會自動關閉伴隨的主控台視窗。GUI 與 CLI 共用 `ddc::Engine`，所有 I2C 交易都在單一背景執行緒序列化執行，避免阻塞視窗或並行存取匯流排。

- **上方裝置與連線列**：選擇後端（`auto`、`NVAPI`、`IGCL`、`ADL`、`Windows API`）、重新掃描螢幕並顯示支援狀態。選取不在支援清單內的螢幕時，DDC/CI 按鈕會自動停用，EDID 解碼與匯出仍可使用。
- **常用 VCP 指令分頁**：左側提供可捲動的常用 VCP 清單，可透過介面新增、編輯、刪除或重載 JSON；右側依項目類型（`range` 數值範圍、`enum` 離散選項、`momentary` 單次觸發）切換控制項；下方提供任意 VCP 單次讀寫、Capabilities、解碼 EDID 與另存 `.bin` 匯出 EDID。
- **Raw DDC/CI 指令分頁**：提供常用 Raw 範本、Hex payload 輸入、即時位元組計數（上限 120 bytes）與完整線路 frame 預覽（`[51] [80|len] [payload...] [checksum]`），以及 `--read`、`--i2c-addr`、`--delay`、`--lenient`、`-v` 傳輸參數。
- **可拖曳分割線與版面記憶（`ui_layout.json`）**：工作區與下方輸出紀錄之間、VCP 分頁左右面板之間皆提供可拖曳分割線（支援雙擊復原比例或以 `Ctrl+Shift+方向鍵` 微調），並將視窗大小、比例與欄寬儲存至 `ddc_tool.exe` 同層的 `ui_layout.json`。點選「重設版面」按鈕或按 `Ctrl+0` 可還原預設版面。
- **常用 VCP 設定檔（`vcp_presets.json`）**：存放於 `ddc_tool.exe` 同層目錄。首次啟動若檔案不存在，程式會自動建立含 6 筆標準 MCCS 預設項目（亮度 `0x10`、對比 `0x12`、音量 `0x62`、輸入源 `0x60`、電源模式 `0xD6`、色溫預設 `0x14`）。介面儲存採暫存檔原子寫入；若手動編輯造成 JSON 格式錯誤，程式會在紀錄區回報錯誤行號並改用內建預設值，不會覆蓋原檔。

`vcp_presets.json` 格式範例：

```json
{
  "version": 1,
  "presets": [
    { "code": "10", "name": "亮度", "type": "range", "min": 0, "max": 100 },
    { "code": "60", "name": "輸入源", "type": "enum", "options": [
      { "label": "DisplayPort-1", "value": 15 },
      { "label": "HDMI-1", "value": 17 }
    ]},
    { "code": "04", "name": "恢復出廠設定", "type": "momentary", "value": 1 }
  ]
}
```

## 命令列（CLI）指令與選項

基本語法：

```text
ddc_tool.exe <command> [options]
```

### 指令列表

| 指令 | 說明 |
|---|---|
| （無參數） | 開啟繁體中文圖形介面（GUI）。 |
| `list` | 列出所有偵測到的螢幕、介面、PNPID 與支援狀態（僅讀 EDID，不送 DDC/CI）。 |
| `getvcp <code>` | 讀取單一 VCP 屬性（16 進位碼），例如 `ddc_tool.exe getvcp 10`。 |
| `setvcp <code> <value>` | 設定單一 VCP 屬性（數值為 0 到 65535，可填十進位或 `0x` 開頭的十六進位）。 |
| `caps` | 逐段讀取並組裝螢幕 capabilities 字串（每段失敗自動重試最多 4 次）。 |
| `raw <hex bytes...>` | 送出任意 DDC/CI payload，例如 `raw 03 10 00 64` 或 `raw "03 10 00 64"`。加上 `--read` 會自動依回覆長度欄位讀回 payload。 |
| `dumpedid [path]` | 匯出原始 EDID 位元組為 `.bin` 檔。不指定路徑時自動命名為 `edid_<backend>_<PNPID>.bin`；指定路徑時僅能符合單一螢幕。 |
| `edid` | 解碼並印出 EDID 1.x 基本區塊資訊，包含製造資訊、輸入規格、尺寸、gamma、色度座標、timings、顯示器名稱、頻率範圍與 checksum。CEA-861 擴充區塊只回報數量，不展開解碼。 |

### 常用選項

| 選項 | 說明 |
|---|---|
| `--pnpid <ID>` | 只對指定 PNPID 的螢幕執行動作。 |
| `--backend <name>` | 指定後端：`nvapi`、`igcl`、`adl`、`winapi` 或 `auto`（預設 `auto`）。 |
| `--read` | 搭配 `raw` 使用，送出後讀取回覆，回覆長度自動由協定欄位決定。 |
| `--i2c-addr <hex>` | 指定已左移一位的 DDC/CI 從機位址（預設 `6E`）。 |
| `--delay <ms>` | 寫入與讀取之間的等待毫秒數（預設 `50`）。 |
| `--lenient` | 回覆 checksum 不符時僅印出警告，不中止指令。 |
| `--save` | 搭配 `setvcp` 使用，寫入後追加送出 Save Current Settings（opcode `0x0C`）。 |
| `-v`, `--verbose` | 印出線路上實際收發的完整 DDC/CI frame。 |

### 使用範例

```bat
ddc_tool.exe
ddc_tool.exe list
ddc_tool.exe getvcp 10 --pnpid ABC1234
ddc_tool.exe setvcp 10 80 --pnpid ABC1234 --save
ddc_tool.exe caps --pnpid ABC1234
ddc_tool.exe raw 01 10 --read --pnpid ABC1234
ddc_tool.exe dumpedid --pnpid ABC1234 out.bin
ddc_tool.exe edid --pnpid ABC1234
```

### 離開碼

- `0`：成功。
- `1`：參數用法或環境初始化錯誤。
- `2`：至少一台目標螢幕的指令執行失敗。
- `3`：沒有任何螢幕符合支援清單與 `--pnpid` 過濾條件。

## 後端架構與平台差異

| 項目 | NVIDIA (`nvapi`) | Intel (`igcl`) | AMD (`adl`) | Windows 後備 (`winapi`) |
|---|---|---|---|---|
| 執行期 DLL | `nvapi64.dll` | `ControlLib.dll` | `atiadlxx.dll` | `Dxva2.dll` |
| I2C / DDC 呼叫 | `NvAPI_I2CWrite` / `NvAPI_I2CRead` | `ctlI2CAccess` | `ADL_Display_DDCBlockAccess_Get` | `SetVCPFeature`、`GetVCPFeatureAndVCPFeatureReply`、`CapabilitiesRequestAndCapabilitiesReply`、`SaveCurrentSettings` |
| EDID 來源 | `NvAPI_GPU_GetEDID` | I2C `0xA0` 讀取 | `ADL_Display_EdidData_Get` | `QueryDisplayConfig`（PNPID）與登錄檔（`dumpedid` / `edid`） |
| 任意 `raw` payload | 支援（上限 120 bytes） | 支援（上限 120 bytes） | 支援（上限 120 bytes） | 僅支援符合四種標準形狀的指令 |
| 寫入需管理員權限 | 否 | 是 | 否 | 否 |

後端實作重點：

- **Intel IGCL**：I2C 寫入需要系統管理員權限，程式會在未提權時直接回報錯誤。IGCL 僅支援第 12 代（Alder Lake）以上平台，較舊內顯呼叫 `ctlInit` 會回傳 `CTL_RESULT_ERROR_PLATFORM_NOT_SUPPORTED`（`0x40000020`）。
- **AMD ADL**：採用 `ADL_Display_DDCBlockAccess_Get` 以精準指定 `(adapterIndex, displayIndex)` 並突破 12-byte I2C 寫入限制。後端內部會自動在寫入緩衝區前加上目的位址 `0x6E`，並在讀取時送出單一位元組觸發位址 `0x6F`。
- **Windows 後備路徑**：在 `--backend auto` 模式下，只有在 NVAPI、IGCL 與 ADL 全數無法初始化時才會啟用；也可透過 `--backend winapi` 手動指定。此路徑沒有原始 I2C 介面，無法傳送自訂 opcode，但可支援標準 `getvcp`、`setvcp`、`caps`、`--save`、`dumpedid` 與 `edid`。

## DDC/CI Frame 格式

主機送出至螢幕（I2C 位址 `0x6E`）：

```text
[0x51] [0x80 | len] [payload 1..len] [checksum]
checksum = 0x6E XOR 0x51 XOR (0x80 | len) XOR payload...
```

螢幕回覆至主機（從 I2C 位址 `0x6E` 讀取）：

```text
[0x6E] [0x80 | len] [payload 1..len] [checksum]
checksum = 0x50 XOR 0x6E XOR (0x80 | len) XOR payload...
```

協定長度欄位為 7 bits（理論上限 127 bytes）。工具將單次 payload 上限鎖定為 120 bytes，確保完整 frame（含標頭與 checksum 共 123 bytes）能完整放入各廠商 I2C 緩衝區（例如 IGCL 的 128-byte 上限）。

## 單元測試

`tests/` 目錄提供獨立的設定解析與持久化測試程式，可使用 MinGW-w64 `g++` 或 MSVC `cl.exe` 單獨編譯執行：

```bat
g++ -std=c++17 -finput-charset=UTF-8 -fexec-charset=UTF-8 -I src tests\test_vcp_presets.cpp src\vcp_presets.cpp -o test_vcp_presets.exe && test_vcp_presets.exe
g++ -std=c++17 -finput-charset=UTF-8 -fexec-charset=UTF-8 -I src tests\test_ui_layout.cpp src\ui_layout.cpp -o test_ui_layout.exe && test_ui_layout.exe
```

## 專案目錄結構

```text
.
├── build.bat                 自動偵測編譯器並建置 ddc_tool.exe
├── LICENSE                   本專案程式碼授權條款（MIT）
├── THIRD_PARTY_LICENSES.md   第三方 SDK 參考標頭檔的版權與授權說明
├── src/
│   ├── main.cpp              CLI 進入點、參數解析與無參數 GUI 切換
│   ├── ddc_engine.h / .cpp   CLI 與 GUI 共用的後端管理、交易執行與支援清單管制
│   ├── gui.h / .cpp          原生 Win32 繁體中文圖形介面與背景執行緒佇列
│   ├── gui_preset_dialog.*   GUI 主題配色、按鈕繪製與 VCP 預設項目編輯視窗
│   ├── ui_layout.h / .cpp    視窗大小、分割線比例與欄寬持久化（ui_layout.json）
│   ├── vcp_presets.h / .cpp  常用 VCP 清單 JSON 解析、驗證與原子寫入（vcp_presets.json）
│   ├── gui.rc / app.manifest Win32 資源腳本、Common Controls v6 與 DPI 設定
│   ├── ddcci.h / .cpp        DDC/CI frame 編解碼、checksum 驗證與 hex 解析
│   ├── edid.h / .cpp         EDID PNPID 解析與完整基本區塊解碼
│   ├── supportlist.h / .cpp  編譯期 PNPID 支援清單
│   ├── backend.h             跨廠商後端抽象介面
│   ├── backend_nvapi.cpp     NVIDIA NVAPI 動態載入後端
│   ├── backend_igcl.cpp      Intel IGCL 動態載入後端
│   ├── backend_adl.cpp       AMD ADL 動態載入後端
│   └── backend_windows.cpp   Windows Monitor Configuration API 後備後端
├── tests/
│   ├── test_ui_layout.cpp    ui_layout JSON 讀寫、範圍限制與原子寫入測試
│   └── test_vcp_presets.cpp  vcp_presets JSON 解析、驗證與容錯測試
└── third_party/              官方 SDK 參考標頭檔（不參與編譯連結）
```

## 注意事項

- 使用前請確認螢幕 OSD 選單內的 DDC/CI 功能已開啟。
- 部分 KVM、USB Hub 或轉接器會攔截 I2C 訊號，導致無法通訊。
- DDC/CI 規範要求指令之間保留等待時間（預設 50 ms），縮短 `--delay` 可能導致螢幕無回應或回傳錯亂資料。

## 授權

本專案位於 `src/`、`tests/` 與 `build.bat` 的原始程式碼採用 MIT License，詳見 [LICENSE](LICENSE)。`third_party/` 目錄下的顯示卡廠商 SDK 標頭檔保有各自原始版權與授權條款，詳見 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)。
