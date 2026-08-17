# K_OS 面試自我檢測

> 針對本專案的核心機制，答案全部對應到 repo 裡的實際程式碼。
> 用法：先蓋住答案自己講一遍，講不出來再往下看。
>
> - **Q1–Q5**：OS 核心機制（context switch、分頁、鎖）
> - **Q6–Q16**：韌體工程師面試向（volatile、對齊、暫存器、中斷、toolchain）

---

## Q1. `switch.s` 只 push 了 esi/edi/ebx/ebp，為什麼不用存 eax/ecx/edx？

**相關檔案：** `kernel/src/switch.s`

System V i386 ABI 把暫存器分兩類：

| 類別 | 暫存器 | 誰負責保存 |
|---|---|---|
| callee-saved | `ebx esi edi ebp` | 被呼叫的函式 |
| caller-saved | `eax ecx edx` | 呼叫方 |

`switch_to` 是一個**正常的 C 函式**（prototype 為 `void switch_to(struct task_struct *cur, struct task_struct *next)`）。編譯器在呼叫它之前，已經自己把還需要用到的 eax/ecx/edx 存到自己的堆疊上了 —— 那是編譯器的責任，不是 `switch_to` 的責任。`switch_to` 只需要守好 callee-saved 那四個。

**關鍵洞見：** context switch 發生在**函式呼叫邊界**上，不是任意指令中間。所以「遵守 ABI」就等於「保存了完整的必要狀態」。其餘狀態本來就在該 thread 自己的 kernel stack 上，而整個 stack 會跟著 esp 一起被切走 → 自動保住。

**對照組（面試常接著問）：** 中斷 handler 不能這樣。中斷可以打在任意指令中間，沒有 ABI 保護，所以 `kernel/src/kernel.s` 的 handler 必須 `pushad` 存全部。

**另外兩個沒存的：**

- `eflags` — 不用存。沒有 C 程式碼會期待 flags 跨越函式呼叫存活。
- `cr3` — 不用存。目前全是 kernel thread，共用同一個 page directory。**做 user process 時就必須加上切 cr3**，這正是 `kernel/src/memory.c:575` 那些 `// TODO: user process` 的伏筆。

---

## Q2. `mov [eax], esp` 為什麼就等於寫進 `cur->kstack`？

**相關檔案：** `kernel/src/switch.s`、`kernel/inc/thread.h`

`eax` 是 `cur`，型別為 `struct task_struct *`。C 保證結構第一個成員的位址 == 結構本身的位址（前面不會有 padding）。而 `kstack` 是 `task_struct` 的第一個成員，所以：

```
&cur->kstack  ==  (void*)cur  ==  eax
```

`mov [eax], esp` 就是往結構開頭寫 4 bytes，剛好蓋在 `kstack` 上。組語裡不需要知道 struct 長什麼樣，只要知道 offset 是 0。

**如果 kstack 不是第一個成員會怎樣：** 這行會寫壞 `status` 欄位，而 esp 根本沒存到。下次切回來時 `mov esp, [eax]` 讀到的是 status 的值（0 或 1），拿去當堆疊指標 → 下一個 push 就爆掉。

`kernel/inc/thread.h` 註解裡的 `MUST remain the first member` 就是這個原因。這是「用 layout 約定換掉一次記憶體加法」的取捨，Linux 早期也是這樣做。

---

## Q3. 新 thread 第一次被切換時 `ret` 進 `kernel_thread` —— 那個 stack frame 是誰偽造的？為什麼 `kernel_thread` 要手動開中斷？

**相關檔案：** `kernel/src/thread.c`（`kthread_create`、`kernel_thread`）、`kernel/inc/thread.h`（`struct kstack_switch`）

### 誰偽造的

`kthread_create()`。三個步驟：

```c
task->kstack = (void *)((uint32_t)task + PG_SIZE);   // 堆疊從這一頁頂端往下長
task->kstack -= sizeof(struct kstack_switch);        // 往下挖出一個 frame
ks_sw->kthread = kernel_thread;                      // 填入進入點
ks_sw->fn = fn;  ks_sw->fn_arg = fn_arg;             // 填入參數
```

`struct kstack_switch` 這個 layout 是**刻意做成跟「`switch_to` 執行到一半時堆疊長什麼樣」一模一樣**。所以第一次被排到時：

```
mov esp, [eax]        → esp 指到偽造的 frame
pop ebp/ebx/edi/esi   → 拿到四個 0（新 thread 不在乎這些值）
ret                   → 把 kthread 欄位 pop 進 EIP → 跳進 kernel_thread
                        此時 esp 指著 unused_retaddr，往上是 fn、fn_arg
                        → 剛好符合 cdecl 的 kernel_thread(fn, fn_arg)
```

一句話：**你騙 CPU 相信這個 thread 之前呼叫過 `switch_to`，現在只是正常返回。** CPU 分不出來，因為堆疊上的 bytes 長得一模一樣。

### 為什麼要 `intr_set_status(true)`

所有進入 `schedule()` 的路徑（`kthread_run`、`kthread_block`、`kthread_yield`、timer 中斷 handler）都是**在中斷關閉的狀態下**呼叫 `switch_to` 的。既有的 thread 被切回來時，會沿著原本的呼叫路徑往回走，那些函式尾巴的 `intr_set_status(intr_stat)` 會幫它把中斷恢復。

但**新 thread 沒有「原本的呼叫路徑」**—— 它是憑空 `ret` 進來的，堆疊上根本沒有那段還原程式碼。沒人幫它開中斷。

如果不自己開，這個 thread 會在中斷全關的狀態下一直跑：timer 不會來 → 不會被搶佔 → 整個系統卡死在它身上。

**順帶（同樣是考點）：** `idle_thread` 裡的 `sti; hlt` 是同一個道理的變體，而且兩條必須連著寫 —— `sti` 有一個指令的延遲，保證 `hlt` 之前不會有中斷插進來，否則會永久睡死。

---

## Q4. Kernel 跑在 `0xC0001000`。開啟分頁那一瞬間 page directory 長什麼樣？為什麼低位址和 3GB 都要映射？最後一個 PDE 指回自己是在幹嘛？

**相關檔案：** `boot/loader.s`（`setup_page`）、`kernel/src/memory.c`（`pde_ptr` / `pte_ptr`）

### (a) 為什麼 entry 0 和 entry 768 指向同一張 page table

768 = `0xC0000000 >> 22`，就是 3GB 對應的 PDE index。

真正的原因在 `mov cr0, eax` 的**下一條指令**。開啟分頁的瞬間，CPU 立刻開始把所有位址當虛擬位址翻譯 —— 包括 EIP。而此時 EIP 還在低位址（loader 跑在 0xA00 附近）。

如果只映射了 768，下一條指令的位址就翻譯不出來 → page fault → 沒有 handler → triple fault → 重開機。

**entry 0 存在的唯一目的，是讓「開啟分頁」到「跳到高位址」之間那幾條指令活下來。** 進了 kernel 之後就沒用了，可以清掉（順便讓 NULL pointer deref 變成 page fault，而不是默默讀到 loader 的殘骸）。

### (b) 為什麼 kernel 放在高 1GB

3G/1G split：低 3GB 留給 user process，高 1GB 給 kernel。

每個 process 有自己的 page directory，但**高 1GB 那段的 PDE 全部指向同一批 kernel page table**。這樣 syscall / 中斷進 kernel 時不需要換 cr3 —— 換 cr3 會 flush 整個 TLB，代價很高。

### (c) 最後一個 PDE 指回 page directory 自己（recursive mapping）

**問題：** 分頁開了之後，你要修改 page table 就得先能「存取」到它。但你手上只有虛擬位址，而 page table 本身在物理位址 `0x101000`。你需要一個虛擬位址指到它。

**解法：** 讓 entry 1023 指向 page directory 自己。硬體查表時就會繞回來：

```
pde_ptr()  ── memory.c:104
0xFFFFF000 + i*4
  index[31:22] = 1023 → PDE 1023 → 指回 PD  ⇒ PD 被當成 page table 用
  index[21:12] = 1023 → 又指回 PD           ⇒ PD 被當成 page frame 用
  → 讀到的就是 PD 的第 i 個 entry

pte_ptr()  ── memory.c:119
0xFFC00000 + (vaddr[31:22] << 12) + (vaddr[21:12] << 2)
  只繞一圈 → 讀到某張 page table 的某個 entry
```

**代價：** 吃掉最後 4MB 虛擬位址空間（`0xFFC00000` ~ `0xFFFFFFFF`）。

**換來的：** 完全不需要另外維護「physical → virtual」對照表，就能修改自己的分頁結構。

這是 x86 OS 的經典技巧（Windows 有用；Linux 32-bit 改用 direct map）。

---

## Q5. 你的 lock 在 interrupt handler 裡為什麼不能直接用一般的作法？

**相關檔案：** `kernel/src/lock.c`、`kernel/inc/lock.h`

### atomic 不等於安全

單核心 kernel 裡，兩種機制防的是不同的東西：

| 機制 | 防什麼 | 單核心需要嗎 |
|---|---|---|
| `xchg`（atomic） | 兩顆 CPU 同時搶同一個字 | 用不到 |
| 關中斷 | 臨界區做到一半被 timer 搶走 | **這才是真正的問題** |

`xchg` 擋不住第二種。`xchg` 本身確實是 atomic 的（x86 對記憶體操作數隱含 lock），但臨界區是「檢查 owner → 設定 owner」**一整段**，不是單一指令。中斷可以插在中間。

### 現有實作的 bug：lost wakeup

`mutex_lock()` 目前長這樣：

```c
spin_lock(&mlock->slock);
list_append(&mlock->wait_list, &waiter.wait_tag);
spin_unlock(&mlock->slock);     // ← 鎖放開了
                                // ← 窗口在這裡
kthread_block(TASK_BLOCKED);    // ← 還沒真正睡著
```

窗口期間如果 timer 中斷進來：

1. 切到持有者 → 持有者呼叫 `mutex_unlock`
2. 看到 wait_list 非空 → 把你 pop 出來 → `kthread_unblock(你)`
3. 但你此時 status 還是 `TASK_RUNNING`，`kthread_unblock` 開頭的 `if (BLOCKED || WAITING || HANGING)` 檢查直接 return，**什麼都沒做**
4. 而你已經被 pop 出 wait_list 了
5. 然後才輪到你執行 `kthread_block` → 睡下去 → **永遠不會醒**

`sema_down()` 有一模一樣的問題。

### 正解

把「登記到 wait_list」和「睡下去」做成**對中斷不可分割的一步**：在 `spin_unlock` **之前**關中斷，一路關到 `schedule()` 真的把你切走為止。

`kthread_block` 已經在關中斷了，問題是關得太晚 —— 中間留了一個窗口。

### 附帶問題：spinlock 裡不該 yield

`spin_lock()` 裡呼叫 `kthread_yield()` 也有問題。spinlock 的語意是「短、不可睡眠」，在裡面 yield 就等於把它變成可睡眠的鎖 —— 而它又被用來保護 mutex 的內部狀態，層次反過來了。

標準作法是 `spin_lock_irqsave` / `spin_unlock_irqrestore`：拿鎖時把中斷狀態存起來並關掉，放鎖時還原。

---

# 韌體工程師面試向（Q6–Q16）

> 這一區的問題韌體面試幾乎必考，而且本專案剛好都有對應的程式碼可以講。
> 有幾題的答案是「我的程式碼現在是錯的／有隱憂」—— **這種題答得好比答『我做對了』更加分**，因為它證明你知道為什麼。

---

## Q6. 你的 `jiffies` 被 ISR 修改、被 `msleep` 在迴圈裡讀，為什麼沒有加 `volatile`？

**相關檔案：** `kernel/src/timer.c:32`、`kernel/inc/timer.h:62`、`kernel/src/timer.c:107`

這是韌體面試的第一名考題，而我的程式碼**現在是有隱憂的**：

```c
uint32_t jiffies;                    // timer.c:32 —— 沒有 volatile

static void timer_handler(void) {    // ISR 裡改它
    jiffies++;
}

void msleep(uint32_t ms) {           // 一般執行緒在迴圈裡讀它
    uint32_t start_ticks = jiffies;
    while (jiffies - start_ticks < sleep_ticks) {
        kthread_yield();
    }
}
```

### 為什麼現在沒壞

兩個理由，兩個都不是「因為它是對的」：

1. **`makefile` 沒開最佳化**（`CFLAGS` 裡沒有 `-O`，GCC 預設 `-O0`）。`-O0` 下每次存取全域變數都老實回記憶體讀，等於免費送你 volatile 的效果。
2. 迴圈裡呼叫了 `kthread_yield()`。它是**外部函式**，編譯器無法證明它不會動到 `jiffies`，所以呼叫後一定要重新載入。

### 什麼時候會壞

把 `CFLAGS` 加上 `-O2`，且 `kthread_yield()` 被 inline 或換成空迴圈 —— 編譯器會發現迴圈內沒有任何東西可能改變 `jiffies`，於是把載入**提到迴圈外**：

```c
uint32_t tmp = jiffies;              // 提出迴圈，只讀一次
while (tmp - start_ticks < sleep_ticks) { }   // 永遠成立 → 系統卡死
```

ISR 改的是記憶體，執行緒看的是暫存器裡的舊值。這就是經典的 **infinite loop after enabling optimization**。

### 正解

```c
volatile uint32_t jiffies;
extern volatile uint32_t jiffies;    // 宣告與定義都要加，不然型別不一致
```

`volatile` 的意思是「**每次存取都真的去碰記憶體，不准快取到暫存器、不准合併、不准刪除**」。

### 面試官會追問：volatile 夠不夠？

**不夠**，而且這是分辨初中階的關鍵：

| 問題 | volatile 有沒有解決 |
|---|---|
| 編譯器把變數快取進暫存器 | ✅ 有 |
| 編譯器重排前後的存取 | ⚠️ 只保證 volatile 之間有序，volatile 與非 volatile 之間不保證 |
| **CPU 亂序執行 / store buffer** | ❌ **完全沒有**，那要 memory barrier |
| **原子性**（`jiffies++` 是 read-modify-write 三個動作） | ❌ **完全沒有**，那要關中斷或 atomic |

我這裡 `jiffies++` 只有 ISR 一個 writer，讀者只讀，32-bit 對齊存取在 x86 上單次讀寫是原子的，所以逃過一劫。**但如果 jiffies 是 64-bit**，在 32 位元機器上就是兩次 32-bit 存取，讀到一半被中斷插進來 → 讀到高位新、低位舊的撕裂值。Linux 早年就是為此有 `jiffies_64` 和 `get_jiffies_64()` 的 seqlock 保護。

---

## Q7. 為什麼是 `jiffies - start < n`，而不是 `jiffies < start + n`？

**相關檔案：** `kernel/src/timer.c:111`

這題我的程式碼**做對了**，而且要說得出為什麼。

`jiffies` 是 `uint32_t`，會溢位回繞。tick 週期 10 µs → 每秒 10 萬次 → `2^32 / 100000 ≈ 42950 秒 ≈ 約 12 小時`就繞一圈。

假設 `start = 0xFFFFFFF0`，要睡 32 tick（目標 `0x10`）：

| 寫法 | 回繞後的行為 |
|---|---|
| `jiffies < start + n` | `start + n` 自己先溢位成 `0x10`，而當下 `jiffies = 0xFFFFFFF0` 不小於 `0x10` → **一次都不睡，立刻返回** |
| `jiffies - start < n` | `0xFFFFFFF0 - 0xFFFFFFF0 = 0` < 32 → 正確。等到 `jiffies = 0x10` 時，`0x10 - 0xFFFFFFF0 = 0x20 = 32`，不小於 32 → 正確結束 |

**關鍵洞見：** 無號數的減法在回繞時**仍然給出正確的差值**（模 2³² 運算），但比較大小不會。所以韌體裡處理 timestamp 一律寫成「**算差值再比**」，永遠不要「算終點再比」。Linux 的 `time_after()` / `time_before()` 巨集就是把這件事包起來。

**延伸：** 這也是為什麼有號數不能拿來做這件事 —— 有號溢位在 C 裡是 **undefined behavior**，編譯器可以假設它不發生並據此最佳化掉你的判斷。

---

## Q8. `__attribute__((packed))` 為什麼要加？它有什麼代價？

**相關檔案：** `kernel/src/ide.c:54`（分割區表項）、`kernel/src/ide.c:66`（開機磁區）、`kernel/src/fs.c:64`（super block）

### 為什麼要加

這些結構是**硬體/磁碟規定死的位元組佈局**。MBR 分割區表項規定就是 16 bytes，欄位偏移是規格寫死的。編譯器預設會為了對齊插入 padding：

```c
struct partition_entry {
    uint8_t  bootable;      // offset 0
    uint8_t  start_head;    // offset 1
    // ... 若某個 uint32_t 落在 offset 5，編譯器會插 3 bytes padding 讓它對到 4
};
```

一旦插了 padding，`sizeof` 變成 20、欄位偏移全錯，直接把磁碟上的 512 bytes 套進來讀到的就是垃圾。`packed` 就是命令編譯器「一個 padding 都不准加」。

### 代價（這才是考點）

**成員變成未對齊存取。** 在 x86 上未對齊存取硬體會自動處理（慢一點但能跑），所以我的程式碼沒事 —— **但在 ARM 上就會炸**：

- Cortex-M0/M0+ 未對齊存取直接觸發 **HardFault**
- Cortex-M3/M4 單次 `LDR` 可以未對齊，但 `LDM`/`STM`/浮點載入不行，一樣 fault
- 編譯器對 packed 成員通常會自動改用逐 byte 組合的方式存取（安全但變慢好幾倍）

**更危險的是取位址：**

```c
uint32_t *p = &pe->start_lba;   // packed 成員的位址可能沒對齊
uint32_t v = *p;                // 透過一般指標解參考 → 未對齊存取 → ARM 上 fault
```

GCC 有 `-Waddress-of-packed-member` 專門警告這件事。正確做法是 `memcpy` 出來，或用 `get_unaligned_le32()` 這類存取器。

### 面試官可能追問：那位元欄位（bit-field）呢？

不要用來對硬體暫存器。C 標準**沒有規定** bit-field 的配置順序（先填高位還是低位）、跨儲存單元的行為、以及底層型別，換一個編譯器或換一個 endianness 佈局就變了。韌體正規做法是 `#define` 遮罩加位移，或 `(reg >> SHIFT) & MASK`。

---

## Q9. `CFLAGS` 那幾個旗標為什麼非加不可？

**相關檔案：** `code/makefile`

```make
CFLAGS  = -c -m32 -std=gnu11 -fno-stack-protector -fno-builtin -nostdinc
LDFLAGS = -m elf_i386 -Ttext 0xc0001000 -e main -z noexecstack
```

| 旗標 | 不加會怎樣 |
|---|---|
| `-m32` | 產生 64 位元碼，但我的核心跑在 32 位元保護模式 → 根本不能執行 |
| `-nostdinc` | 抓到主機的 `/usr/include`，那些 header 假設有 glibc、有作業系統。我自己寫了 `lib/inc/stdint.h`、`stddef.h`、`stdbool.h` 取代 |
| `-fno-builtin` | **最容易踩雷的一個**。GCC 會把某些模式自動轉成 libc 呼叫 —— 例如把 struct 賦值換成 `memcpy()`、把 `for` 清零迴圈換成 `memset()`。裸機沒有 libc 就是 link error；更糟的是**我自己寫的 `memcpy()` 被編譯器換成呼叫 `memcpy()` → 無窮遞迴爆堆疊** |
| `-fno-stack-protector` | GCC 插入 canary 檢查碼，它會參考 `__stack_chk_guard` 和 `__stack_chk_fail`，這兩個符號在裸機不存在 → link 失敗 |
| `-Ttext 0xc0001000` | 連結時的位址假設，決定所有絕對定址和全域變數的位址。必須和 loader 實際載入並映射的虛擬位址一致，否則跳過去就是亂碼 |
| `-e main` | 指定進入點符號。一般專案是 `_start`，我直接用 `main` |

**可以主動補一句：** 我目前用 `-fno-builtin`，更標準的做法是 `-ffreestanding`（= `-fno-builtin` + 告訴編譯器沒有 hosted 環境、`main` 沒有特殊語意），再搭配 `-nostdlib` 給連結器。這是我知道可以再改進的地方。

---

## Q10. 你的 tick 設 10 µs。實際上真的是 10 µs 嗎？

**相關檔案：** `kernel/inc/timer.h:19,25,28`、`kernel/src/timer.c:49-61`

**不是。這題我要主動講出誤差。**

PIT 的輸入時脈是固定的 `1193180 Hz`（歷史遺留：NTSC 彩色副載波 315/88 MHz 除以 3）。要 10 µs 得到的分頻值是：

```
US_TO_TICKS(10) = DIV_ROUND_UP(10 × 1193180, 1000000)
                = DIV_ROUND_UP(11.9318)
                = 12
```

**分頻器只能是整數**，所以實際週期是：

```
12 / 1193180 = 10.057 µs   →   誤差 +0.57%
```

意思是我的 `msleep(1000)` 實際會睡 1005.7 ms，**每小時累積漂移約 20 秒**。

### 這題的加分點

1. **這就是為什麼韌體不能只信軟體計時。** 需要準確絕對時間就得靠 RTC（外部晶振，通常 32.768 kHz）校正，或用更高頻的計時器降低量化誤差。
2. **除數只能整數這件事到處都是**：UART 的 baud rate divisor 也一樣，115200 bps 在很多時脈下湊不出整數除數，所以規格才允許 ±2% 的誤差；差太多就要換晶振或用小數分頻（fractional baud rate divider）。
3. **我程式碼裡有處理上限**（`timer.c:52`）：分頻值是 16-bit，最大 `0xFFFF` 對應約 54924 µs，超過就夾住，不然寫進去會被截斷成完全錯誤的週期。

### 順帶：為什麼要寫兩次 `outb`

```c
outb(CONTRER_PORT_0, (uint8_t)counter_data);         // 低位元組
outb(CONTRER_PORT_0, (uint8_t)(counter_data >> 8));  // 高位元組
```

PIT 的資料埠是 8-bit，但計數器是 16-bit，所以要分兩次寫，**順序由控制字組的 access mode 決定**（我用 `COUNTER_AC_ALL` = 先低後高）。寫反了就是完全不同的分頻值。這是硬體暫存器程式設計的通例：**寬度不匹配時，順序是規格的一部分，不是自由選擇**。

---

## Q11. `inb`/`outb` 和一般的記憶體存取差在哪？ARM 上要怎麼做？

**相關檔案：** `kernel/inc/io.h`

### x86 的特殊之處

x86 有**兩套獨立的位址空間**：記憶體空間，和一個 64 KB 的 I/O 埠空間。後者只能用 `IN`/`OUT` 指令存取，C 語言沒有對應語法，所以只能包 inline asm：

```c
static inline uint8_t inb(uint16_t port) {
    uint8_t data;
    asm volatile("inb %w1, %b0" : "=a"(data) : "d"(port));
    return data;
}
```

### ARM / RISC-V 上沒有這種東西

**全部都是 MMIO（memory-mapped I/O）** —— 週邊暫存器直接映射到實體位址空間，用一般的 load/store 存取：

```c
#define GPIOA_ODR (*(volatile uint32_t *)0x40020014)
GPIOA_ODR |= (1 << 5);
```

**這裡的 `volatile` 是生死攸關的**，理由和 Q6 同源但更嚴重：

- 沒有 volatile，編譯器看到「寫進去又沒人讀」會**直接把整行刪掉**
- 連讀兩次同一個狀態暫存器，會被**合併成一次**（但硬體的意思是「我要輪詢兩次」）
- 有些暫存器**讀取本身就是副作用**（read-to-clear 的中斷旗標），被最佳化掉就等於中斷永遠清不掉

### 追問：volatile 就夠了嗎？（同 Q6 的答案，但這裡更致命）

不夠。`volatile` 只管編譯器，**管不了 CPU 的寫入緩衝與亂序**。ARM 上關掉週邊時鐘前要確保前面的暫存器寫入真的到了匯流排，得靠 `DSB`/`DMB` 記憶體屏障。x86 的 `IN`/`OUT` 本身有序列化語意，反而少一個坑。

### 我程式碼裡的兩個對應痕跡

- `io.h` 的 `asm volatile`：`volatile` 阻止編譯器把這段 asm 移位置或整段刪掉（因為它「看起來沒有輸出」）
- `memory.c:282` 的 `invlpg`：`asm volatile("invlpg %0" ::"m"(vaddr) : "memory")` —— 多了一個 **`"memory"` clobber**，意思是「這段 asm 可能改了任何記憶體，你快取在暫存器裡的值全部作廢，重新載入」。它同時也是一道**編譯器屏障**（不是 CPU 屏障）

---

## Q12. 8259A PIC 為什麼一定要 remap 到 0x20？

**相關檔案：** `kernel/src/interrupt.c:280`（`pic_init`）、`interrupt.c:93`（spurious IRQ）

### 為什麼

x86 的中斷向量 **0–31 被 CPU 保留給例外（exception）**：0 除以零、6 無效指令、13 一般保護錯誤、14 分頁錯誤……

而 8259A **開機預設** IRQ0–7 對應向量 `0x08–0x0F`。這代表：

> 時鐘中斷 IRQ0 = 向量 0x08 = **`#DF` Double Fault**

硬體時鐘每跳一次，CPU 就以為發生了雙重錯誤。所以必須用 ICW2 把主片重新映射到 `0x20`（第一個非保留向量）、從片到 `0x28`：

```c
outb(PIC_M_DATA, 0x20);   // interrupt.c:283 —— ICW2：主片起始向量
```

### 一定會追問的三件事

1. **EOI（End Of Interrupt）**：8259A 送出中斷後會把該條線的 ISR 位元設起來擋住同級與低優先權中斷，**handler 結束前必須寫 EOI 清掉，否則之後那條 IRQ 再也不會來**。從片的中斷要送**兩次** EOI（主片、從片各一次），因為它是串接在主片 IRQ2 上的。
2. **Spurious IRQ**（我程式碼有處理，`interrupt.c:93`）：中斷訊號在 PIC 鎖存之前就消失（雜訊、突波）時，8259A 仍會回報一個向量，固定是該片的 IRQ7（主片 `0x27`）或 IRQ15（從片 `0x2F`）。這種要**直接忽略且不能送 EOI 給從片**，不然會誤清掉真正的中斷狀態。
3. **為什麼現代不用它**：8259A 只有 15 條線、無法對應多核心。現代是 APIC/x2APIC（本地 APIC + I/O APIC），可以把中斷導向指定的 CPU、支援 MSI（PCIe 裝置用寫記憶體的方式送中斷，不需要實體中斷線）。ARM 對應的是 GIC（Generic Interrupt Controller）。

---

## Q13. 在 ISR 裡面，什麼能做什麼不能做？

**相關檔案：** `kernel/src/ide.c:210`（IRQ 內 `sema_up`）、`kernel/src/ide.c:253`（執行緒端 `sema_down`）

我的 IDE 驅動剛好是標準示範：

```c
/* 中斷處理常式 —— ide.c:210 */
sema_up(&g_ide_ch[idx].sema);       // ✅ 只「釋放」，不會阻塞

/* 一般執行緒 —— ide.c:253 */
sema_down(&hd->ch->sema);           // ✅ 阻塞等待，但這裡是執行緒脈絡
```

### 規則與原因

| 動作 | ISR 裡 | 為什麼 |
|---|---|---|
| `sema_up` / post / 設旗標 | ✅ | 只喚醒別人，自己不會停下來 |
| `sema_down` / `mutex_lock` / 任何會睡的呼叫 | ❌ | **中斷脈絡沒有「執行緒」可以被切走**。你把誰放進 wait list？誰來喚醒？直接死鎖 |
| `malloc` / 動態配置 | ❌ | 內部通常有鎖，而且延遲不可預測 |
| `printf` / 長迴圈 | ❌ | ISR 執行期間該優先權以下的中斷都被擋住，會拉高整體中斷延遲（interrupt latency）並造成事件遺漏 |

### 標準解法：Top half / Bottom half

ISR（top half）只做**最短、必須立刻做的事** —— 讀走硬體 FIFO（不讀會 overrun）、清中斷旗標、送 EOI、然後 `sema_up` 或排一個工作 —— 剩下的處理丟給執行緒脈絡（bottom half / tasklet / workqueue，RTOS 裡叫 deferred interrupt handling）去做。

**我的 `ide_read()` 正是這個結構**：ISR 只 `sema_up`，真正把 512 bytes 從資料埠搬出來是在執行緒裡用 `insw` 做的。

### 我程式碼裡一個可以被電的點

`timer_handler()` 裡呼叫了 `assert()`。assert 失敗會直接 panic 停機 —— 在教學核心可以，但**量產韌體不該在 ISR 裡停機**，正規做法是記錄錯誤碼到不會被清掉的記憶體區（noinit section），然後讓 watchdog 重開，重開後再回報。

---

## Q14. `stack_magic = 0x19880802` 是在做什麼？你怎麼決定 stack 要開多大？

**相關檔案：** `kernel/inc/thread.h:63`、`kernel/src/thread.c:130`、`kernel/src/timer.c` 的 `timer_handler`

### 機制

每個執行緒的 PCB（`task_struct`）放在一個 4 KB 頁的**開頭**，堆疊從**同一頁的頂端往下長**：

```
0xXXXXX000  ┌──────────────┐ ← PCB 起點（kstack 是第一個成員）
            │ task_struct  │
            │   ...        │
            │ stack_magic  │ ← PCB 的最後一個成員 = 堆疊往下長會第一個撞到的東西
            ├──────────────┤
            │      ↑       │
            │   未使用      │
            │      ↑       │
            │    堆疊       │
0xXXXXXFFF  └──────────────┘ ← 堆疊起點，往下長
```

堆疊一旦用超過，最先被蓋掉的就是 `stack_magic`。所以它 **MUST be the last member**（和 Q2 的 `kstack` MUST be first 是同一種 layout 約定）。

然後在**時鐘中斷裡每個 tick 檢查一次**：

```c
assert(0x19880802 == cur_task->stack_magic);   // timer_handler
```

### 這在韌體叫什麼

**stack canary / stack painting**，是嵌入式的標準技巧。差別在：

| 手法 | 做法 | 能得到什麼 |
|---|---|---|
| 我用的 canary | 邊界放一個魔數，定期檢查 | 知道「爆了」 |
| stack painting | 開機時把整段 stack 填滿 `0xDEADBEEF`，執行一陣子後掃描還有多少沒被覆蓋 | 知道「**用了多少**」→ 可以據此調整大小（high-water mark） |

### 「怎麼決定大小」的完整答案

1. **靜態分析**：GCC 的 `-fstack-usage` 會為每個函式產生 `.su` 檔列出 frame 大小；配合呼叫圖可以算出最壞路徑的總和。前提是**沒有遞迴、沒有函式指標**（有的話靜態分析就失效，這也是韌體規範如 MISRA 禁止遞迴的原因之一）
2. **加上中斷的量**：ISR 是借用當下執行緒的堆疊（我的實作就是），所以最壞情況要**再加上最深的中斷巢狀深度所需的空間**
3. **實測驗證**：stack painting 量 high-water mark
4. **留餘裕**：通常抓實測最大值的 1.5～2 倍

我目前是一律 4 KB 一頁，沒有做上述估算 —— 這是簡化，因為所有 kernel thread 的呼叫深度都很淺且可控。

---

## Q15. 誰負責把 `.bss` 清零？

**相關檔案：** `code/makefile`、`boot/loader.s`

**我的專案沒有人做這件事。** 這題我會誠實講，然後講出正規做法 —— 因為這正是韌體工程師 day 1 就要碰的東西。

### 一般韌體的 C runtime startup（crt0 / Reset_Handler）

C 語言標準保證「未初始化的全域變數初始值為 0」、「有初值的全域變數在 `main` 之前就有那個值」。這兩件事**不是魔法，是啟動碼手動做的**：

```
Reset_Handler:
    1. 設定堆疊指標 SP
    2. 把 .data 從 Flash 複製到 RAM      ← 有初值的全域變數，初值存在 Flash
    3. 把 .bss 整段清零                  ← 無初值的全域變數
    4. 呼叫 SystemInit（時脈、PLL、FPU）
    5. 呼叫 main()
```

段的起訖位址由 **linker script** 匯出符號（`_sdata`/`_edata`/`_sbss`/`_ebss`）給啟動碼用。

### 我的專案為什麼還能跑

因為我在每個模組的 `init` 裡**手動歸零**（例如 `timer_init()` 明確把 `jiffies` 設 0），繞過了這個問題。但這是靠自律，不是靠機制 —— 只要哪天有人加了一個全域變數而忘了在 init 裡清，就會拿到開機時 RAM 裡的隨機值，而且**症狀會隨每次開機不同**，是最難除錯的一類 bug。

### 順帶可以講的

- 我的核心是 `ld -Ttext 0xc0001000` 直接指定位址，沒有寫完整的 linker script。韌體專案幾乎一定會有一個（GNU ld script 或 ARM 的 scatter file），用來切 Flash/RAM/CCM、放向量表、對齊、以及匯出上面那些符號。
- ARM Cortex-M 的**向量表必須放在位址 0**（或由 VTOR 指定），第 0 個字是初始 SP、第 1 個字是 Reset_Handler 位址 —— **CPU 硬體直接讀這兩個值**，所以 linker script 必須保證它在正確位置。

---

## Q16. 你的 tick 是 10 µs，也就是每秒 10 萬次中斷。這樣設計合理嗎？

**相關檔案：** `kernel/inc/timer.h:28`、`kernel/inc/sched.h:20`

**這題要主動承認不合理**，並且說得出量化的理由。這是最能展現「有系統效能觀念」的一題。

### 算給面試官看

```
SYS_TICK_US          = 10 µs      → 每秒 100,000 次中斷
SCHED_RR_TIME_SLICE  = 100 × 1000 / 10 = 10,000 ticks → 100 ms 時間片
```

一次中斷從進到出，保守估計（存暫存器、跳表、handler 本體、EOI、還原）大概數百個 cycle。假設 500 cycle、CPU 100 MHz：

```
500 cycle × 100,000 次/秒 = 5×10⁷ cycle/秒 = 整顆 CPU 的 50%
```

**光是時鐘中斷就吃掉一半的 CPU。** 而我的排程時間片是 100 ms，代表這 10 萬次中斷裡有 9999 次只是把 `time_slice--`，什麼實質工作都沒做。

### 合理的設計

| 方案 | 說明 |
|---|---|
| 降低 tick 頻率 | Linux 傳統是 100–1000 Hz。1 ms tick 就足以支撐 100 ms 的時間片，中斷次數少 100 倍 |
| **Tickless（動態 tick）** | 不要固定週期中斷。算出「下一個要處理的事件在什麼時候」，把計時器設成那個時間點才中斷。現代 Linux（`NO_HZ`）和多數低功耗 RTOS 都這樣做 |
| 分開兩個計時器 | 一個高解析度給 `usleep` 之類的短延遲，一個低頻給排程 |

### 為什麼這在韌體特別重要

**功耗。** 嵌入式裝置大部分時間應該待在 sleep/stop mode，靠中斷喚醒。每秒 10 萬次中斷代表**永遠醒著**，電池裝置直接出局。Tickless 的真正目的不只是省 CPU，是**讓 CPU 有機會長時間睡著**。

---

# 面試前檢查清單

## 一定要能白板畫出來的

- [ ] 開機流程：BIOS → MBR(0x7C00) → Loader → 保護模式 → 分頁 → Kernel(0xC0001000)
- [ ] 分頁的位址轉換：虛擬位址 32 bits 怎麼切成 10/10/12
- [ ] context switch 前後的堆疊長相
- [ ] 執行緒狀態機：RUNNING / READY / BLOCKED 誰把誰推到哪

## 一定要能誠實講的弱點（先講先贏）

- [ ] `jiffies` 沒有 `volatile`（Q6）
- [ ] `mutex_lock` / `sema_down` 的 lost wakeup（Q5）
- [ ] `spin_lock` 沒有 irqsave 版本（Q5）
- [ ] tick 頻率過高（Q16）
- [ ] 沒有 startup code 清 `.bss`（Q15）
- [ ] 目前全是 kernel thread，還沒有 user process 與 cr3 切換（Q1）

## 這個專案沒涵蓋、但韌體職缺常問的

先知道自己沒有，被問到時說「這部分我沒實作過，但我理解的是……」遠好過硬掰：

- **通訊介面**：UART（鮑率誤差、framing error）、I2C（開汲極、ACK/NACK、clock stretching）、SPI（CPOL/CPHA 四種模式）
- **DMA**：為什麼要用、cache coherency 問題（DMA 寫完 RAM 但 CPU 讀到舊的 cache）
- **低功耗**：sleep/stop/standby 模式差異、喚醒源
- **除錯**：JTAG/SWD、`printf` 以外的手段（ITM trace、GPIO 打點配示波器、post-mortem dump）
- **RTOS**：FreeRTOS 的優先權搶佔、priority inversion 與 priority inheritance（我的 mutex 沒有做 —— 這題可以接回本專案講）
- **韌體更新**：bootloader + application 雙區、A/B partition、CRC 校驗、更新失敗的回滾

---

## 待辦

- [ ] 修掉 `mutex_lock` / `sema_down` 的 lost wakeup
- [ ] `spin_lock` 改成 irqsave/irqrestore 形式
- [ ] 修完後把過程寫進 README（「發現 lost wakeup → 如何定位 → 怎麼修」比「實作了 mutex」有價值得多）
