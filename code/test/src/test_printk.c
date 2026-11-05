#include "stdbool.h"
#include "test.h"

static bool isPageMutex = true;

void test_printk() {
    int aaa = 9527;
    char *name = "srhuang";
    char c = 'S';
    printk("test_printk:%d, 0x%x, %s, [%c]\n", aaa, aaa, name, c);

    char buf[1024] = {0};
    sprintf(buf, "test_sprintf:%d, 0x%x, %s, [%c]\n", aaa, aaa, name, c);

    // test sprintf return
    char buf02[1024] = {0};
    int nums = sprintf(buf02, "the character number is 28\n");
    printk("sprintf return: %d\n", nums);
    put_str(buf);
}

static void allocation_worker(void *arg) {
    (void)arg;

    while (1) {
        /* Test mutex */
        if (isPageMutex) {
            // test page_malloc mutex
            void *vaddr = page_malloc(PF_KERNEL, NULL, 10);
            assert(vaddr != NULL);
            page_free(PF_KERNEL, vaddr, 10);
        } else {
            // test sys_malloc mutex
            void *vaddr = sys_malloc(31);
            assert(vaddr != NULL);
            sys_free(vaddr);
        }
    }
}

void test_concurrency() {
    struct task_struct *taskX = kthread_create(allocation_worker, "XXX", "kthreadX");
    struct task_struct *taskY = kthread_create(allocation_worker, "YYY", "kthreadY");
    struct task_struct *taskZ = kthread_create(allocation_worker, "ZZZ", "kthreadZ");

    kthread_run(taskX);
    kthread_run(taskY);
    kthread_run(taskZ);
}