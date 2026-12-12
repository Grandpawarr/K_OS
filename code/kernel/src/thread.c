/**
 * @file thread.c
 * @brief Kernel thread lifecycle and PCB management for K_OS.
 *
 * Implements thread creation, the per-thread fake-stack bootstrap used by
 * @ref switch_to, and the block/unblock/yield/exit state transitions that
 * drive the round-robin scheduler.
 */

#include "thread.h"
#include "assert.h"
#include "file.h"
#include "interrupt.h"
#include "list.h"
#include "memory.h"
#include "print.h"
#include "sched.h"
#include "stddef.h"
#include "string.h"

//=========================
// debugging
//=========================
#define DEBUG (0)
#define TRACE_STR(x)                                                           \
    do {                                                                       \
        if (DEBUG)                                                             \
            put_str(x);                                                        \
    } while (0)
#define TRACE_INT(x)                                                           \
    do {                                                                       \
        if (DEBUG)                                                             \
            put_int(x);                                                        \
    } while (0)

//=========================
// global variable
//=========================
struct list task_ready_list; /**< @copydoc task_ready_list */
static struct list dead_tasks;
struct list task_all_list;       /**< @copydoc task_all_list */
struct task_struct *g_main_task; /**< PCB of the bootstrap (main) thread. */
struct task_struct *g_idle_task; /**< @copydoc g_idle_task */

//=========================
// internal functions
//=========================

/**
 * @brief Trampoline that every new thread "returns" into on first switch.
 *
 * Enables interrupts (a freshly switched-in thread starts with them off) and
 * then calls the thread's payload. Invoked via the forged @ref kstack_switch
 * frame built in @ref kthread_create.
 *
 * @param fn     Thread payload function.
 * @param fn_arg Argument passed to @p fn.
 */
static void kernel_thread(threadfn fn, void *fn_arg) {
    TRACE_STR("kernel_thread intr status: ");
    TRACE_INT((int)intr_get_status());
    TRACE_STR("\n");

    intr_set_status(true);
    fn(fn_arg);
}

/**
 * @brief Adopt the current execution context as the @c main thread.
 *
 * The kernel's initial control flow is not created via @ref kthread_create,
 * so this synthesises a PCB for it from the live @c esp and enqueues it onto
 * the scheduler lists. Called once during @ref kthread_init.
 */
static void main_thread_init(void) {
    uint32_t esp;
    asm("mov %%esp, %0" : "=g"(esp));

    /* Init task_struct */
    g_main_task = kthread_current();
    memset(g_main_task, 0, sizeof(struct task_struct));
    g_main_task->kstack = (void *)esp;
    strcpy(g_main_task->name, "main");
    g_main_task->stack_magic = 0x19880802;

    /* init file descriptor */
    g_main_task->open_fd[0] = stdin_no;
    g_main_task->open_fd[1] = stdout_no;
    g_main_task->open_fd[2] = stderr_no;
    uint32_t task_fd_idx = 3;
    while (task_fd_idx < MAX_FD_PER_TASK) {
        g_main_task->open_fd[task_fd_idx] = -1;
        task_fd_idx++;
    }

    g_main_task->status = TASK_RUNNING;
    g_main_task->time_slice = SCHED_RR_TIME_SLICE;
    list_append(&task_all_list, &g_main_task->task_all_tag);
}

/* Reclaim dead stacks only after their owners have switched away. */
static void idle_thread(void *arg) {
    (void)arg;
    while (1) {
        kthread_block(TASK_BLOCKED);
        asm volatile("sti; hlt" : : : "memory");
    }
}

//=========================
// external functions
//=========================
struct task_struct *kthread_current(void) {
    uint32_t esp;
    asm("mov %%esp, %0" : "=g"(esp));

    /* Get the start address of PCB */
    return (struct task_struct *)(esp & 0xfffff000);
}

struct task_struct *kthread_create(threadfn fn, void *fn_arg, char *name) {
    struct task_struct *task = page_malloc(PF_KERNEL, NULL, 1);
    assert(task != NULL);
    assert(fn != NULL && name != NULL && strlen(name) < sizeof(task->name));

    TRACE_STR("task_struct: 0x");
    TRACE_INT((uint32_t)task);
    TRACE_STR("\n");

    /* Init task_struct */
    memset(task, 0, sizeof(struct task_struct));
    task->kstack = (void *)((uint32_t)task + PG_SIZE);
    strcpy(task->name, name);
    task->stack_magic = 0x19880802;

    /* Init kstack */
    task->kstack -= sizeof(struct kstack_switch);
    struct kstack_switch *ks_sw = (struct kstack_switch *)task->kstack;
    ks_sw->ebp = 0;
    ks_sw->ebx = 0;
    ks_sw->edi = 0;
    ks_sw->esi = 0;
    ks_sw->kthread = kernel_thread;
    ks_sw->fn = fn;
    ks_sw->fn_arg = fn_arg;

    // init file descriptor
    task->open_fd[0] = stdin_no;
    task->open_fd[1] = stdout_no;
    task->open_fd[2] = stderr_no;
    uint32_t task_fd_idx = 3;
    while (task_fd_idx < MAX_FD_PER_TASK) {
        task->open_fd[task_fd_idx] = -1;
        task_fd_idx++;
    }

    return task;
}

void kthread_run(struct task_struct *task) {
    /* Backup status of interrupt */
    bool intr_stat = intr_get_status();
    /* Disable interrupt */
    intr_set_status(false);

    /* For scheduler */
    task->status = TASK_READY;
    task->time_slice = SCHED_RR_TIME_SLICE;
    list_append(&task_ready_list, &task->task_tag);
    list_append(&task_all_list, &task->task_all_tag);

    /* Restore status of interrupt */
    intr_set_status(intr_stat);
}

void kthread_exit(void) {
    // backup status of interrupt
    bool intr_stat = intr_get_status();
    // disable interrupt
    intr_set_status(false);

    struct task_struct *task = kthread_current();

    // for scheduler
    task->status = TASK_DIED;
    list_remove(&task->task_tag);
    list_remove(&task->task_all_tag);

    // free page for PCB
    if (task != g_main_task) {
        page_free(PF_KERNEL, task, 1);
    }

    // descheduled
    schedule();

    // restore status of interrupt
    intr_set_status(intr_stat);
}

void kthread_block(enum task_status stat) {
    /* Backup status of interrupt */
    bool intr_stat = intr_get_status();

    /* Disable interrupt */
    intr_set_status(false);

    if (TASK_BLOCKED == stat || TASK_WAITING == stat || TASK_HANGING == stat) {
        // update the status
        struct task_struct *task = kthread_current();
        task->status = stat;

        // descheduled
        schedule();
    }

    /* restore status of interrupt */
    intr_set_status(intr_stat);
}

void kthread_unblock(struct task_struct *task) {
    /* Backup status of interrupt */
    bool intr_stat = intr_get_status();

    /* Disable interrupt */
    intr_set_status(false);

    int stat = task->status;

    if (TASK_BLOCKED == stat || TASK_WAITING == stat || TASK_HANGING == stat) {
        // ready to schedule
        task->status = TASK_READY;
        list_push(&task_ready_list, &task->task_tag);
    }

    /* restore status of interrupt */
    intr_set_status(intr_stat);
}

void kthread_yield(void) {
    /* Backup status of interrupt */
    bool intr_stat = intr_get_status();

    /* Disable interrupt */
    intr_set_status(false);

    struct task_struct *task = kthread_current();
    task->status = TASK_READY;
    list_append(&task_ready_list, &task->task_tag);

    /* Reschedule */
    schedule();

    /* restore status of interrupt */
    intr_set_status(intr_stat);
}

void kthread_init(void) {
    list_init(&task_ready_list);
    list_init(&task_all_list);
    list_init(&dead_tasks);

    g_idle_task = kthread_create(idle_thread, NULL, "idle");
    kthread_run(g_idle_task);

    main_thread_init();
}