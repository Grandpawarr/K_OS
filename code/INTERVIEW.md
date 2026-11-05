# K_OS 面試自我檢測

以目前程式為準；建置見[README](../README.md)，限制見[架構文件](ARCHITECTURE.md)。
原 `answer.md` 的背景解釋已精簡，已修正的問題不再描述成現行缺陷。

## 1. 為什麼 switch_to 只保存 esi／edi／ebx／ebp？

它在 C 函式呼叫邊界切換，遵守 i386 ABI 的 callee-saved 規則。
其他需要保留的值由呼叫端保存；中斷入口則使用 `pushad`，因為中斷可能發生在任意指令間。
見 `kernel/src/switch.s`、`kernel/src/kernel.s`。

## 2. 為什麼 kstack 必須是 PCB 第一個欄位？

`switch_to` 用 `mov [eax], esp` 保存 stack，假設 `kstack` 的 offset 為 0。
變更 `task_struct` 順序必須同步修改組語。`stack_magic` 保留最後一欄供溢位檢查。

## 3. 新執行緒怎麼開始和結束？

`kthread_create` 偽造 `kstack_switch`；第一次 `ret` 進入 `kernel_thread`，開中斷後呼叫 payload。
payload 返回時自動 `kthread_exit`。執行中的 stack 不能自行釋放，必須切換後由 idle 回收。

## 4. 為什麼保留低位址與高位址映射？

開啟分頁時 Loader 還在低位址；核心位於 `0xC0001000`，兩者先共用低 1 MiB 的映射。
目前主執行緒 stack 及記憶體大小欄位也在低位址，因此進核心後不能直接清除 PDE 0。
PDE 1023 指回 PD，讓核心透過 `0xFFC00000–0xFFFFFFFF` 存取頁表。

## 5. lost wakeup 怎麼發生、如何修正？

舊版先把 waiter 加入串列，解鎖後才阻塞；若中途先被喚醒，當時尚未 BLOCKED，喚醒會被忽略。
新版 `mutex_lock`／`sema_down` 從取得 spinlock 到真正阻塞都保持關中斷，醒來後重新檢查條件。
`spin_lock_irqsave` 不再 yield；這是單核心設計，不能直接宣稱支援 SMP。

## 6. jiffies 為什麼要 volatile？

IRQ handler 更新、一般程式讀取的共享計數器必須確實重新載入。
宣告與定義都使用 `volatile uint32_t`。volatile 不提供鎖、原子 read-modify-write 或 CPU memory barrier。
本例只有一個 IRQ writer，對齊的 32-bit 讀寫符合目前 x86 使用方式。

## 7. 為什麼用 jiffies - start 比較等待時間？

無號減法能跨一次計數器回繞，例如從 `0xFFFFFFF0` 等到 `0x10` 的差為 32。
這不代表任意長的時間都安全；轉換乘法仍有溢位上限。名義 10 µs tick 的 32-bit 計數器約 12 小時回繞。

## 8. packed 是為了解決什麼？

讓 MBR 分割表及 superblock 的 C layout 符合磁碟格式，避免編譯器插入 padding。
它不處理 endian，也不保證未對齊指標在其他架構安全；尤其不要把 packed 成員位址當一般對齊指標傳出。

## 9. 裸機編譯旗標的目的？

- `-m32`：產生 IA-32 程式碼。
- `-std=gnu11`：與專案自訂基本型別相容。
- `-ffreestanding`：沒有一般 hosted C runtime，並停用一般 builtin 假設；仍須提供編譯器需要的記憶體操作函式。
- `-fno-pie`、`-fno-stack-protector`：不依賴尚未建立的 PIE runtime 或 stack-canary runtime。
- `-nostdinc`：使用專案 header。
- `ld -m elf_i386`：產生 Loader 讀得懂的 ELF32。
- `-z separate-code`：避免載入整段 ELF headers＋text 時覆寫仍在運作的 Loader。

## 10. tick 真的是 10 µs 嗎？

PIT 輸入 `1193180 Hz`，除數向上取整為 12；實際週期為 `12/1193180` 秒，約 10.057 µs。
軟體換算使用名義值，因此有量化誤差；不能宣稱 `msleep` 是精準時鐘。
PIT 的低位元組與高位元組依 control word 指定順序寫入。

## 11. asm volatile、memory clobber、invlpg 差在哪？

`asm volatile` 保留組語副作用，不等於對所有一般記憶體存取加屏障。
`"memory"` clobber 告訴編譯器這段組語會影響記憶體；`outsw`／`insw` 用它涵蓋資料 buffer。
`invlpg` 使 CPU 的目標虛擬頁 TLB 失效；現行寫法是：

```c
asm volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
```

舊版 `"m"(vaddr)` 指到保存指標的區域變數，並不是指標指向的頁面。

## 12. PIC remap 與 spurious IRQ 怎麼處理？

CPU 例外使用向量 0–31，因此把 IRQ 移到 `0x20–0x2F`。
現行組語入口先檢查 PIC ISR：spurious IRQ7 不送 EOI，spurious IRQ15 只向主片確認 cascade；
真從片 IRQ 向從片、主片各送一次 EOI。CPU 例外不送 PIC EOI。
不能只看到向量 0x27／0x2F 就認定是假中斷。

## 13. ISR 裡能做什麼？

IDE handler 讀 status 解除裝置中斷，`sema_up` 喚醒執行緒；資料傳輸由執行緒完成。
避免在 ISR 取得會阻塞的 mutex、配置記憶體或大量輸出。失敗處理仍以教學核心 panic 為主，並非可恢復的驅動架構。

## 14. 如何判斷 stack 是否夠大？

每個執行緒使用一頁 4 KiB，包含 PCB；timer 檢查 `stack_magic` 只能發現部分越界，不能保證安全。
要量化可用 `-fstack-usage`、呼叫深度分析及 stack painting，並加上 IRQ frame 的空間。
目前沒有完整 worst-case stack 分析。

## 15. 誰清 .bss？

Loader 的 `kernel_decode_elf` 對每個 PT_LOAD 複製 `p_filesz` bytes，再清零其後
`p_memsz-p_filesz` bytes。舊版只複製，未初始化全域變數會依賴 RAM 初始內容；現在不再靠各模組碰巧歸零。

## 16. 每秒約十萬次 timer IRQ 合理嗎？

這是目前教學配置，成本偏高。名義 100 ms 排程時間片不需要如此高的頻率。
降低 tick 或做 tickless 前，應一起調整換算、測試與短延遲需求；本次未改變排程頻率。

## 尚未完成的能力

沒有 ring 3 程序、SMP、完整檔案 API、IDE timeout／recovery 或斷電恢復。
面試時應區分「已實作且測過」與「理解但未實作」，不要把 `inode.c` 草稿當成完整功能。
