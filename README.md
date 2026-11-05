# K_OS

IA-32（x86 32-bit）單核心教學作業系統，實作開機、分頁、記憶體管理、執行緒、排程、鎖與 ATA PIO。
使用 Bochs 執行；檔案系統目前提供格式化與掛載，檔案讀寫 API 尚未完成。
詳細設計見[架構與限制](code/ARCHITECTURE.md)。

## 第一次使用

以下指令皆在專案根目錄執行，每一步成功後再繼續。

### 1. 安裝工具

安裝腳本適用於 Ubuntu／Debian、Fedora 與 macOS。macOS 需先安裝 [Homebrew](https://brew.sh/) 與 Xcode Command Line Tools。
目前已在 macOS ARM64 驗證，其他平台仍待實機與 CI 確認。

```sh
./install.sh
```

安裝成功後會自動執行 `check.sh`，檢查工具鏈、Bochs、BIOS 與函式庫。
若已安裝工具，可直接執行 `./check.sh`。
`./install.sh --dry-run` 可預覽安裝指令，不會安裝套件或執行檢查。

### 2. 設定、編譯並啟動

```sh
./set.sh                 # 建立缺少的 img，產生 Bochs 設定
make -C code all         # 編譯 MBR、Loader、Kernel
sh bochs-2.8/gen.sh      # 將編譯結果寫入開機碟
./run.sh                # 啟動 Bochs
```

Bochs debugger 輸入 `c` 開始執行、按 `Ctrl-C` 暫停、輸入 `q` 離開。
正常執行後會顯示：

```text
test_regression: OK
test_fs: OK (read only)
```

## 修改程式後

先退出 Bochs，再重新編譯、寫入與啟動：

```sh
make -C code all
sh bochs-2.8/gen.sh
./run.sh
```

只想啟動已寫入的版本，執行 `./run.sh` 即可。搬到其他電腦或移動專案後，重新執行 `./set.sh` 更新本機路徑。

## 沒有桌面的環境

Linux 圖形模式需要 X11／XWayland 或 SSH X11 forwarding。
若 Bochs 提供 nogui 模組，安裝工具後可使用以下流程：

```sh
./check.sh --headless
./set.sh --headless
make -C code all
sh bochs-2.8/gen.sh
./run.sh --headless
```

此模式使用終端機 debugger，不顯示 VGA 視窗。

## 磁碟映像

`set.sh` 只建立缺少的映像，重複執行會保留既有內容。

| 檔案 | 用途 |
| --- | --- |
| `bochs-2.8/60mb.img` | 開機碟；`gen.sh` 更新 MBR、Loader 與 Kernel |
| `bochs-2.8/80mb.img` | 資料碟；一般啟動不格式化 |
| `bochs-2.8/.bochsrc`、`bochs-2.8/.bochsrc-headless` | 本機 Bochs 設定（Git 忽略） |

新資料碟只有分割區，尚無 K_OS 檔案系統；開機顯示 `unformatted/unknown filesystem; skipped` 屬正常。
複製映像前先關閉兩邊的 Bochs。遇到 `.lock` 時，先確認沒有程序使用映像，再處理殘留鎖。
`test_fs_format()` 會清除分割區資料，僅供拋棄式映像測試。

## 自動測試

```sh
./run.sh --test
```

執行單元測試與 QEMU 開機／磁碟回歸，使用暫存映像，不修改現有 img。
QEMU 由安裝腳本一併安裝；一般 Bochs 啟動不需要它。
