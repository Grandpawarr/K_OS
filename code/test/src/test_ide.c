#include "test.h"

/* Writes 257 sectors, then restores them; interrupted runs can lose data. */
void test_ide(void) {
    assert(!list_empty(&ptn_list));
    struct ide_ptn *ptn = elem2entry(struct ide_ptn, ptn_tag, ptn_list.head.next);
    const uint32_t count = 257;
    assert(ptn->sec_cnt >= count);
    uint32_t lba = ptn->start_lba + ptn->sec_cnt - count;
    uint32_t bytes = count * SECTOR_SIZE;
    uint8_t *saved = sys_malloc(bytes);
    uint8_t *written = sys_malloc(bytes);
    uint8_t *readback = sys_malloc(bytes);
    assert(saved != NULL && written != NULL && readback != NULL);
    /* Independent one-sector reads also catch repeated-LBA reads. */
    for (uint32_t i = 0; i < count; i++)
        ide_read(ptn->hd, lba + i, saved + i * SECTOR_SIZE, 1);
    for (uint32_t i = 0; i < bytes; i++)
        written[i] = (i / SECTOR_SIZE) ^ (i % SECTOR_SIZE);
    ide_write(ptn->hd, lba, written, count);
    ide_read(ptn->hd, lba, readback, count);
    bool ok = memcmp(written, readback, bytes) == 0;
    for (uint32_t i = 0; i < count; i++) {
        ide_read(ptn->hd, lba + i, readback, 1);
        ok = ok && memcmp(written + i * SECTOR_SIZE, readback, SECTOR_SIZE) == 0;
    }
    ide_write(ptn->hd, lba, saved, count);
    sys_free(saved);
    sys_free(written);
    sys_free(readback);
    assert(ok);
    printk("test_ide: OK (257 sectors)\n");
}
