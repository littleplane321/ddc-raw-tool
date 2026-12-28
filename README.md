# ddc_tool

`ddc_tool` 是一個 Windows 命令列工具，透過顯示卡廠商的原始 I2C 介面，對 DisplayPort 與 HDMI 螢幕直接收發 DDC/CI 指令並讀取 EDID。

程式在執行期動態載入廠商 DLL，不對任何顯卡 SDK 靜態連結。單一執行檔 `ddc_tool.exe` 即可在 NVIDIA、Intel、AMD 或多卡混插的環境執行。若三家顯卡後端都無法使用，程式會自動退回 Windows Monitor Configuration API（`Dxva2.dll`）。

## 主要功能

- 支援四種後端：NVIDIA NVAPI、Intel IGCL、AMD ADL，以及 Windows `Dxva2.dll` 後備路徑。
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

`build.bat` 會依序尋找環境變數 `GPP`、`PATH` 中的 `g++`、WinGet/MSYS2/Chocolatey/Scoop 常見路徑，以及 Visual Studio 的 `cl.exe`。編譯完成後會產出靜態連結的單一執行檔 `ddc_tool.exe`，不需要額外的執行期 DLL。

如需手動指定編譯器路徑：

```bat
set "GPP=C:\path\to\g++.exe" && build.bat
```

## 設定支援清單

工具預設只在 [src/supportlist.cpp](src/supportlist.cpp) 的 `kSupportList` 陣列中放置範例佔位值 `ABC1234`。程式刻意不提供執行期設定檔、命令列旗標或環境變數來繞過清單，要支援特定螢幕時請依照下列步驟操作。

1. 先執行 `ddc_tool.exe list` 查詢接上電腦的螢幕 PNPID（此指令只讀取 EDID，不受清單限制）。
2. 開啟 [src/supportlist.cpp](src/supportlist.cpp)，將目標 PNPID 加入 `kSupportList` 陣列。
3. 重新執行 `build.bat` 編譯 `ddc_tool.exe`。

管制規則摘要：

- 讀取 EDID（I2C `0xA0`）永遠允許，`list`、`dumpedid` 與 `edid` 不受支援清單限制。
- 所有經由 DDC/CI 通道（I2C `0x6E`）的讀寫指令（`getvcp`、`setvcp`、`caps`、`raw`）都受支援清單管制。
- 無法讀取 EDID 而缺少 PNPID 的螢幕一律視為不支援。

## 指令與選項

基本語法：

```text
ddc_tool.exe <command> [options]
```

### 指令列表

| 指令 | 說明 |
|---|---|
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

## 專案目錄結構

```text
.
├── build.bat                 自動偵測編譯器並建置 ddc_tool.exe
├── LICENSE                   本專案程式碼授權條款（MIT）
├── THIRD_PARTY_LICENSES.md   第三方 SDK 參考標頭檔的版權與授權說明
├── src/
│   ├── main.cpp              CLI 參數解析、指令派發與支援清單管制
│   ├── ddcci.h / ddcci.cpp   DDC/CI frame 編解碼、checksum 驗證與 hex 解析
│   ├── edid.h / edid.cpp     EDID PNPID 解析與完整基本區塊解碼
│   ├── supportlist.h / .cpp  編譯期 PNPID 支援清單
│   ├── backend.h             跨廠商後端抽象介面
│   ├── backend_nvapi.cpp     NVIDIA NVAPI 動態載入後端
│   ├── backend_igcl.cpp      Intel IGCL 動態載入後端
│   ├── backend_adl.cpp       AMD ADL 動態載入後端
│   └── backend_windows.cpp   Windows Monitor Configuration API 後備後端
└── third_party/              官方 SDK 參考標頭檔（不參與編譯連結）
```

## 注意事項

- 使用前請確認螢幕 OSD 選單內的 DDC/CI 功能已開啟。
- 部分 KVM、USB Hub 或轉接器會攔截 I2C 訊號，導致無法通訊。
- DDC/CI 規範要求指令之間保留等待時間（預設 50 ms），縮短 `--delay` 可能導致螢幕無回應或回傳錯亂資料。

## 授權

本專案位於 `src/` 與 `build.bat` 的原始程式碼採用 MIT License，詳見 [LICENSE](LICENSE)。`third_party/` 目錄下的顯示卡廠商 SDK 標頭檔保有各自原始版權與授權條款，詳見 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)。
