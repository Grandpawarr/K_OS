#include "test.h"

extern struct p_pool k_p_pool;
extern struct v_pool k_v_pool;
static uint32_t bss_probe[32];
static struct mutex counter_lock;
static struct semaphore done;
static uint32_t counter;

static uint32_t used_bits(struct bitmap *map) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < map->len * 8; i++)
        used += bitmap_check(map, i);
    return used;
}

static void worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 64; i++) {
        mutex_lock(&counter_lock);
        uint32_t value = counter;
        kthread_yield(); /* Force contention while owning the mutex. */
        counter = value + 1;
        mutex_unlock(&counter_lock);
    }
    sema_up(&done);
    /* Returning must terminate the thread safely. */
}

void test_regression(void) {
    test_list();
    for (uint32_t i = 0; i < 32; i++)
        assert(bss_probe[i] == 0);

    uint8_t bits[2] = {0xff, 0xff};
    struct bitmap map;
    bitmap_init(&map, bits, 2);
    assert(bitmap_acquire(&map, 1) == -1);
    assert(bitmap_acquire(&map, 0) == -1);
    bitmap_init(&map, bits, 0);
    assert(bitmap_acquire(&map, 1) == -1);
    bitmap_init(&map, bits, 2);
    bitmap_release(&map, 15, 1);
    assert(bitmap_acquire(&map, 1) == 15);
    assert(usecs_to_jiffies(0) == 0);
    assert(usecs_to_jiffies(1) == 1);
    assert(usecs_to_jiffies(SYS_TICK_US + 1) == 2);

    uint32_t physical = used_bits(&k_p_pool.paddr_bitmap);
    uint32_t virtual = used_bits(&k_v_pool.vaddr_bitmap);
    void *small = sys_malloc(1024);
    assert(small != NULL);
    sys_free(small); /* Last block can release its arena before unlock. */
    uint32_t *pages = page_malloc(PF_KERNEL, NULL, 3);
    assert(pages != NULL);
    pages[0] = 0x9527;
    page_free(PF_KERNEL, pages, 1);
    /* A later occupied page must not reserve the earlier free page. */
    assert(page_malloc(PF_KERNEL, pages, 3) == NULL);
    assert(page_malloc(PF_KERNEL, pages, 1) == pages);
    pages[0] = 0x9528;
    assert(pages[0] == 0x9528);
    page_free(PF_KERNEL, pages, 3);
    assert(page_malloc(PF_KERNEL, NULL, k_p_pool.paddr_bitmap.len * 8 + 1) == NULL);
    assert(used_bits(&k_p_pool.paddr_bitmap) == physical);
    assert(used_bits(&k_v_pool.vaddr_bitmap) == virtual);

    mutex_init(&counter_lock);
    sema_init(&done, 0);
    counter = 0;
    for (int i = 0; i < 3; i++)
        kthread_run(kthread_create(worker, NULL, "regression"));
    for (int i = 0; i < 3; i++)
        sema_down(&done);
    assert(counter == 192);
    /* Give idle a turn to reclaim all three exited stacks. */
    for (int i = 0; i < 100 && used_bits(&k_p_pool.paddr_bitmap) != physical; i++)
        msleep(1);
    assert(used_bits(&k_p_pool.paddr_bitmap) == physical);
    assert(used_bits(&k_v_pool.vaddr_bitmap) == virtual);
    printk("test_regression: OK\n");
}
