# K_OS 面試自我檢測：五題與解答

> 針對本專案的核心機制，答案全部對應到 repo 裡的實際程式碼。
> 用法：先蓋住答案自己講一遍，講不出來再往下看。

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

## 待辦

- [ ] 修掉 `mutex_lock` / `sema_down` 的 lost wakeup
- [ ] `spin_lock` 改成 irqsave/irqrestore 形式
- [ ] 修完後把過程寫進 README（「發現 lost wakeup → 如何定位 → 怎麼修」比「實作了 mutex」有價值得多）
