# K_OS

IA-32（x86 32-bit）單核心教學作業系統。包含開機程式、分頁、記憶體管理、執行緒、
排程、鎖、VGA 與 ATA PIO；檔案系統目前只有格式化與掛載，檔案 API 尚未完成。

- [架構與限制](code/ARCHITECTURE.md)
- [面試自我檢測](code/INTERVIEW.md)
- [2026-11-04 修改紀錄](Log/log_2026-11-04.md)
- [2026-11-05 修改紀錄](Log/log_2026-11-05.md)

## 腳本分工

| 入口 | 只負責什麼 |
| --- | --- |
| `check.sh` | 判斷 OS／架構，檢查工具、ELF32 編譯／連結、Bochs debugger、BIOS 與動態函式庫；QEMU 為選用檢查 |
| `install.sh` | 安裝專案工具與套件依賴，成功後自動執行 check.sh |
| `set.sh` | 建立缺少的 img，依主機 BIOS 路徑與顯示模式產生 Bochs 設定 |
| `code/makefile` | 編譯原始碼，產生 `code/out/mbr.bin`、`loader.bin`、`kernel.bin` |
| `bochs-2.8/gen.sh` | 檢查三個 binary 與開機映像，將 MBR／Loader／Kernel 寫入開機碟 |
| `run.sh` | 依現有設定啟動 Bochs；不安裝、不編譯、不更新映像 |

所有入口都能從其他目錄以完整路徑呼叫。

## 第一次使用

腳本針對 Ubuntu／Debian、Fedora 的 x86-64／ARM64，以及 macOS Intel／Apple Silicon 設計。
本機已驗證 macOS ARM64；其他平台仍須以實機及 CI 結果確認。
其他 Linux 可手動安裝等效工具；不保證所有發行版免設定。

在專案根目錄先檢查：

```sh
./check.sh
```

若缺工具，執行安裝；成功後會自動執行 `check.sh`，不用再手動呼叫：

```sh
./install.sh
```

`install.sh` 會真正安裝套件，安裝成功後自動檢查；若安裝或檢查失敗，會回傳錯誤。`--dry-run` 不安裝也不執行檢查。Linux 使用 sudo（root 執行時不加 sudo），apt-get 先更新索引再安裝。
macOS 需先備妥 [Homebrew](https://brew.sh/) 與 Xcode Command Line Tools。
不會自動下載並執行 Homebrew 安裝程式。
想先看安裝內容而不執行：

```sh
./install.sh --dry-run
```

工具包含 Python 3、GNU make、NASM、x86 交叉工具鏈、Bochs／BIOS；安裝器另包含自動測試用 QEMU。
一般 Bochs 開機不需要 QEMU；`check.sh` 在缺少 QEMU 時只提示，只有 `run.sh --test` 會要求它。
Bochs 使用套件管理員版本，X11／SDL2 等 library 由套件相依一起安裝，不要求使用者自行編譯 Bochs。
Fedora 優先使用 `bochs-debugger`；若只有 `bochs`，會檢查它是否含內建 debugger。

環境完成後，分別設定、編譯、準備映像與啟動：

```sh
./set.sh
make -C code all
sh bochs-2.8/gen.sh
./run.sh
```

每一步都應成功才繼續。`set.sh` 只建立缺少的映像，已有的開機碟與資料碟皆保留原內容，
不重新格式化；編譯後再由 `gen.sh` 更新開機碟。
一般更新只需：

```sh
make -C code all
sh bochs-2.8/gen.sh
./run.sh
```

Bochs debugger 輸入 `c` 開始、`Ctrl-C` 暫停、`q` 離開。預設測試成功會顯示：

```text
test_regression: OK
test_fs: OK (read only)
```

## OS／工具鏈與顯示

| 主機 | 預設 CC／LD 前綴 | 預設顯示 |
| --- | --- | --- |
| Ubuntu／Debian | `i686-linux-gnu-` | X11 |
| Fedora | `x86_64-linux-gnu-` | X11／XWayland |
| macOS | `x86_64-elf-` | SDL2 |

所有主機皆產生 IA-32 ELF32。Makefile 可覆寫工具；切換工具鏈後先 clean：

```sh
make -C code clean
make -C code all CC=x86_64-elf-gcc LD=x86_64-elf-ld
```

`check.sh` 及測試入口也接受 `CC`／`LD` 環境變數。特殊 BIOS 安裝位置可用 `BXSHARE` 指定。
`check.sh` 不會開 GUI；會執行工具、檢查 BIOS 及核心／已找到的顯示模組動態相依，
但顯示伺服器、登入權限與靜態內建的顯示模組仍需實際啟動確認。

Ubuntu Server 若沒有桌面，可用 SSH X11 forwarding；Mac 端需 X server，Ubuntu 端 `DISPLAY` 需有值。
Mac 原生 SDL2 則不需要 Ubuntu VM／XQuartz。無畫面模式需 Bochs 有 nogui 模組：

```sh
./check.sh --headless
./set.sh --headless
./run.sh --headless
```

此設定另存 `.runtime/bochsrc-headless`，不覆蓋圖形設定。`--headless` 是無 VGA 視窗的互動除錯模式，並非背景服務。
Fedora Silverblue／Kinoite 等不可變系統請在 toolbox／distrobox 內安裝依賴及執行。

## 映像與資料保留

| 路徑 | 用途 |
| --- | --- |
| `bochs-2.8/60mb.img` | 開機碟；gen.sh 會更新 MBR／Loader／Kernel |
| `bochs-2.8/80mb.img` | 資料碟；既有內容保留 |
| `.runtime/bochsrc`、`bochsrc-headless` | set.sh 產生的本機設定 |
| `.runtime/bochs.log` | Bochs 日誌 |

新資料碟只建立 MBR 與一個主要分割區，尚無 K_OS 檔案系統；開機略過 unknown filesystem 屬正常。
已有相容的資料碟可沿用；從其他電腦複製前先關閉兩邊的 Bochs。
`test_fs_format()` 會清除所有發現分割區的檔案系統資料，只能明確啟用於拋棄式映像，完成後需停用並重建。

寫入前必須退出 Bochs。腳本遇到 `.lock` 會停止，不自行移除；確認沒有程序使用映像後才能處理異常留下的鎖。
`gen.sh` 會先檢查三個 binary 與映像容量；途中遇磁碟故障／斷電仍可能部分更新，重要資料請備份。

磁碟配置：MBR=LBA 0，Loader=LBA 1–4（2 KiB），Kernel=LBA 5–204（100 KiB）。

## 測試與版本控制

```sh
./run.sh --test
```

這個模式僅執行單元測試與 QEMU 暫存映像回歸，不使用現有磁碟，也不啟動圖形 Bochs。
GitHub Actions 提供 Ubuntu／macOS 及 Fedora 44 container 測試；未 push 時不會執行遠端 CI。

版本控制保留 `code/`、腳本、文件及設定；Bochs binary／來源樹、img、編譯產物與執行期檔案不散布。
`bochs-2.8/` 保留 gen.sh 與本機映像；執行時使用套件管理員安裝的 Bochs 及 set.sh 產生的設定。
磁碟映像曾進入 Git 歷史；目前的忽略規則與取消追蹤不會移除歷史內容。

目前仍是 ring 0、單核心教學 OS；`inode.c` 未接入建置。詳細驗證範圍與限制見 [log](Log/log_2026-11-05.md)。
