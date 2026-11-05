# K_OS 架構

建置、磁碟準備與測試選擇見[README](../README.md)。`../set.sh` 會建立缺少的映像，並依 Linux／macOS 產生 `bochs-2.8/.bochsrc`（路徑相對專案根目錄），`../run.sh` 僅負責啟動。本核心只支援單 CPU、
32-bit 保護模式，所有執行緒均在 ring 0，共用頁表。

## 開機

```
BIOS → MBR → Loader → 保護模式 → 分頁 → ELF 載入 → main()
```

| 階段／函式 | 工作 |
| --- | --- |
| `boot/mbr.s`／`read_hd` | BIOS 載入 MBR 到 `0x7C00`；初始化段暫存器及 SP=`0x8000`；讀取 LBA 1–4 到 `0x800–0xFFF`，跳至 `0xA00` |
| `loader.s`／`get_ram_size` | BIOS E820 取得記憶體區域，將計算結果存至 `0x900` |
| `p_mode_start` | 呼叫 BIOS 完畢後關中斷、開 A20、載入 GDT、設定 CR0.PE，遠跳至 32-bit 程式 |
| `setup_page` | 清零 PD 與預留 PT；建立低 1 MiB 與高位址別名；CR3=`0x100000`，CR0.PG=1 |
| `read_hd_32` | 從 LBA 5 起讀 200 sectors 到 `0x70000`；每個 sector 分別等待 BSY=0、DRQ=1 |
| `kernel_decode_elf` | 複製各 PT_LOAD 的 `p_filesz` bytes 到 `p_vaddr`，清零剩餘 `p_memsz-p_filesz`（`.bss`） |
| `main` | 使用 SP=`0x9F000`，跳至 `0xC0001000`；初始化、執行測試、退出主執行緒 |

`loader.bin` 上限 2 KiB，`kernel.bin` 上限 100 KiB。
連結使用 `-z separate-code`，避免 ELF header 與 text 合成大段後，在載入時覆寫仍執行中的 Loader。

### GDT

| 索引 | 段 | 基底／用途 |
| --- | --- | --- |
| 0 | Null | 保留 |
| 1 | Code | 基底 0、4 GiB、DPL 0 |
| 2 | Data | 基底 0、4 GiB、DPL 0 |
| 3 | Video | 基底 `0xB8000`；分頁後改成 `0xC00B8000` |

GDT 位於 `0x800`；`ram_size`、`ards_nr`、`ards_buf` 位於 `0x900`、`0x904`、`0x908`。
Loader 的程式自 `0xA00` 起，堆疊自 `0x800` 向下成長。

## 分頁與記憶體

| PDE | 頁表／涵蓋範圍 |
| --- | --- |
| 0、768 | 共用 PT0（實體 `0x101000`），只有前 256 個 PTE 初始有效，映射低 1 MiB |
| 769–1022 | 指向實體 `0x102000` 起的預留頁表；初始 PTE 全為 0，尚未映射資料頁 |
| 1023 | 指回 PD（實體 `0x100000`），形成遞迴頁表視窗 |

PDE 769 的虛擬範圍從 `0xC0400000` 開始，**不是** `0xC0100000`。
後者位於 PDE 768 尚未使用的 PTE 範圍，是核心 heap 起點；配置時才建立映射。

- `0xFFFFF000 + PDE_IDX(vaddr)*4`：取得 PDE。
- `0xFFC00000 + PDE_IDX(vaddr)*4096 + PTE_IDX(vaddr)*4`：取得 PTE。
- `0xFFC00000–0xFFFFFFFF` 是頁表視窗，不可當 heap 配置。
- 低位址映射目前仍供主執行緒堆疊及 `MEM_SIZE_ADDR=0x900` 使用，不可直接刪除。

| 位址 | 用途 |
| --- | --- |
| 實體 `0x70000–0x88FFF` | ELF 暫存區（200 × 512 bytes） |
| 實體 `0x9E000–0x9EFFF` | 主執行緒 PCB／堆疊，top=`0x9F000` |
| 實體 `0x100000–0x1FFFFF` | PD＋255 張 PT，共 1 MiB |
| 虛擬 `0xC0076000` | 實體頁 bitmap |
| 虛擬 `0xC0096000` | 核心虛擬頁 bitmap，結束於主執行緒頁之前 |
| 虛擬 `0xC0100000–0xFFBFFFFF` | 可配置的核心 heap |

### 配置流程

```
sys_malloc / sys_free  → arena：16、32、64、128、256、512、1024 B
page_malloc / page_free → 虛擬頁 bitmap + 實體頁 bitmap + PTE
```

固定地址配置會先確認整段可用再占用 bitmap。實體頁不足時回收已配置頁及所有虛擬頁預留。
釋放先清 PTE、對目標虛擬地址執行 `invlpg`，再把實體頁放回池中。
`PF_USER` 尚未實作。

## 中斷、排程與鎖

初始化順序：

```
mem_init → intr_init → syscall_init → timer_init → kthread_init
→ printk_init → 開中斷 → ide_init → fs_init
```

- **PIC／IDT**：IRQ0–15 remap 至 `0x20–0x2F`；`0x80` 為系統呼叫示範。
  組語入口讀 PIC ISR 判定 spurious IRQ7／15；真 IRQ 才送對應 EOI。
  EOI 在 C handler 前完成，讓 timer handler 可以排程；CPU 的 IF 仍由中斷閘清除。
- **執行緒**：一頁同時放 PCB 與 stack，`kstack` 必為首欄、`stack_magic` 必為末欄。
  `switch_to` 保存 callee-saved 暫存器；新執行緒由偽造堆疊進入 `kernel_thread`。
- **生命週期**：main 一開始是 RUNNING，不放入 ready queue。函式返回會呼叫
  `kthread_exit`，由 idle 在另一份 stack 上回收死亡執行緒頁面。
- **鎖**：`spin_lock_irqsave` 回傳原 IF 狀態；解鎖由 `spin_unlock_irqrestore` 還原。
  mutex／semaphore 把「加入等待列→阻塞」維持在關中斷區間，避免漏掉喚醒。
  持有 spinlock 時不可排程；mutex 不支援同一執行緒重複上鎖。
- **時鐘**：PIT 除數 12，實際 tick 約 10.057 µs，軟體使用名義值 10 µs；RR 時間片名義 100 ms。
  `jiffies` 為 `volatile uint32_t`。`usleep` 將 tick 數向上取整，但受呼叫時的 tick 相位與排程影響，不保證精確時間。

## IDE 與檔案系統

每個 IDE channel 以 mutex 序列化命令，用 semaphore 等待 IRQ。命令最多涵蓋
256 sectors，但每個 sector 都分別握手；跨命令更新 LBA，IRQ handler 讀 status 解除裝置中斷。

開機讀 MBR／EBR 建立 `ptn_list`。一般開機只掛載 magic 與佈局檢查通過的檔案系統；
未知檔案系統略過，格式化必須明確呼叫 `fs_format`。

| 相對分割區 LBA | 內容 |
| --- | --- |
| +0 | 保留的 boot sector |
| +1 | 512-byte superblock，magic=`0x19890604` |
| +2 | inode bitmap，一個 sector，最多 4096 inode |
| +3 起 | inode table |
| 接續 | block bitmap；超出資料區的位元標為已用 |
| `blk_lba` 起 | 每 block 4096 bytes（8 sectors） |

inode 結構保留 12 個直接 LBA 與 1 個單層間接索引 LBA；只有格式化使用的 root inode
已接入流程。`inode.c` 其餘讀寫是未連結草稿，公開 inode／檔案 API 尚未實作完成。

記憶體根目錄 `/` 有 10 個 `dirent`（240 bytes），其中 `.`、`..` 使用兩個，最多再掛 8 個分割區。
`fs_unmount` 要求沒有開啟中的 inode，並回收掛載時配置的兩份 bitmap。

## 尚有限制

- E820 尚未建立完整的可用區域配置器；目前只適合既定模擬器記憶體配置。
- IDE 尚無逾時／重新嘗試機制；異常裝置可能讓等待停住。EBR 掃描也未處理惡意循環鏈。
- 不支援 SMP、ring 3 程序、TSS／獨立 CR3 切換。
- `printk` 仍使用無長度限制的格式化函式；呼叫端必須確保輸出小於 1024-byte buffer。
- 檔案系統尚無完整檔案 API、寫入失敗回滾或斷電一致性保證。
