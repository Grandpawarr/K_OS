#include "lock.h"
#include "assert.h"
#include "interrupt.h"
#include "stddef.h"

/* Lives on the blocked caller's stack until removed by the waker. */
struct lock_waiter {
    struct task_struct *task;
    struct list_elem wait_tag;
};

void spin_lock_init(struct spinlock *lock) { lock->value = 0; }

bool spin_lock_irqsave(struct spinlock *lock) {
    bool enabled = intr_get_status();
    intr_set_status(false);
    while (xchg(&lock->value, 1))
        asm volatile("pause");
    return enabled;
}

void spin_unlock_irqrestore(struct spinlock *lock, bool enabled) {
    asm volatile("" ::: "memory");
    lock->value = 0;
    intr_set_status(enabled);
}

void mutex_init(struct mutex *mlock) {
    spin_lock_init(&mlock->slock);
    mlock->owner = NULL;
    list_init(&mlock->wait_list);
}

void mutex_lock(struct mutex *mlock) {
    struct lock_waiter waiter = {.task = kthread_current()};
    bool enabled = spin_lock_irqsave(&mlock->slock);
    while (mlock->owner != NULL) {
        assert(mlock->owner != waiter.task); /* Non-recursive mutex. */
        list_append(&mlock->wait_list, &waiter.wait_tag);
        /* Keep IRQs off between publishing the waiter and blocking. */
        spin_unlock_irqrestore(&mlock->slock, false);
        kthread_block(TASK_BLOCKED);
        spin_lock_irqsave(&mlock->slock);
    }
    mlock->owner = waiter.task;
    spin_unlock_irqrestore(&mlock->slock, enabled);
}

void mutex_unlock(struct mutex *mlock) {
    bool enabled = spin_lock_irqsave(&mlock->slock);
    assert(mlock->owner == kthread_current());
    mlock->owner = NULL;
    if (!list_empty(&mlock->wait_list)) {
        struct lock_waiter *waiter = elem2entry(
            struct lock_waiter, wait_tag, list_pop(&mlock->wait_list));
        kthread_unblock(waiter->task);
    }
    spin_unlock_irqrestore(&mlock->slock, enabled);
}

void sema_init(struct semaphore *sema, uint32_t value) {
    spin_lock_init(&sema->slock);
    sema->count = value;
    list_init(&sema->wait_list);
}

void sema_down(struct semaphore *sema) {
    struct lock_waiter waiter = {.task = kthread_current()};
    bool enabled = spin_lock_irqsave(&sema->slock);
    while (sema->count == 0) {
        list_append(&sema->wait_list, &waiter.wait_tag);
        spin_unlock_irqrestore(&sema->slock, false);
        kthread_block(TASK_BLOCKED);
        spin_lock_irqsave(&sema->slock);
    }
    sema->count--;
    spin_unlock_irqrestore(&sema->slock, enabled);
}

void sema_up(struct semaphore *sema) {
    bool enabled = spin_lock_irqsave(&sema->slock);
    sema->count++;
    if (!list_empty(&sema->wait_list)) {
        struct lock_waiter *waiter = elem2entry(
            struct lock_waiter, wait_tag, list_pop(&sema->wait_list));
        kthread_unblock(waiter->task);
    }
    spin_unlock_irqrestore(&sema->slock, enabled);
}
