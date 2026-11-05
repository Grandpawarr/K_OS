/* shortcut: inode APIs are unfinished and excluded from the build;
 * complete allocation rollback and API tests before enabling this module. */
#include "inode.h"
#include "assert.h"
#include "bitmap.h"
#include "math.h"
#include "memory.h"
#include "printk.h"
#include "stddef.h"
#include "string.h"

//=========================
// debugging
//=========================
#define DEBUG

#ifdef DEBUG
    #define pr_debug(fmt, ...) printk(fmt, ##__VA_ARGS__)
#else
    #define pr_debug(fmt, ...)                                                 \
        do {                                                                   \
        } while (0)
#endif

//=========================
// internal struct
//=========================
static int32_t blk_acquire(struct ide_ptn *ptn) {
    /* Acquire free block bitmap */
    int32_t blk_btmp_idx = bitmap_acquire(&ptn->blk_btmp, 1);
    if (-1 == blk_btmp_idx) {
        return -1;
    }

    /* Update block bitmap to hard disk */
    uint32_t blk_btmp_sec = blk_btmp_idx / (SECTOR_SIZE * 8);
    uint32_t blk_btmp_offset = blk_btmp_sec * SECTOR_SIZE;
    uint8_t *blk_btmp_addr = ptn->blk_btmp.bits + blk_btmp_offset;
    uint32_t blk_btmp_lba = ptn->blk_btmp_lba + blk_btmp_sec;
    ide_write(ptn->hd, blk_btmp_lba, blk_btmp_addr, 1);

    /* Clear block on hard disk */
    char *buf = (char *)sys_malloc(BLOCK_SIZE);
    assert(buf != NULL);
    memset(buf, 0, BLOCK_SIZE);
    uint32_t blk_sec = (blk_btmp_idx * BLOCK_SIZE) / SECTOR_SIZE;
    uint32_t blk_lba = ptn->blk_lba + blk_sec;
    ide_write(ptn->hd, blk_lba, buf, (BLOCK_SIZE / SECTOR_SIZE));
    sys_free(buf);

    pr_debug("%s:blk_lba(%d).\n", __func__, blk_lba);

    return blk_lba;
}

static void blk_release(struct ide_ptn *ptn, uint32_t blk_lba) {
    pr_debug("%s:blk_lba(%d).\n", __func__, blk_lba);

    /* Release block bitmap */
    uint32_t blk_btmp_idx = (blk_lba - ptn->blk_lba) * SECTOR_SIZE / BLOCK_SIZE;
    bitmap_release(&ptn->blk_btmp, blk_btmp_idx, 1);

    /* Update block bitmap to hard disk */
    uint32_t blk_btmp_sec = blk_btmp_idx / (SECTOR_SIZE * 8);
    uint32_t blk_btmp_offset = blk_btmp_sec * SECTOR_SIZE; // byte
    uint8_t *blk_btmp_addr = ptn->blk_btmp.bits + blk_btmp_offset;
    uint32_t blk_btmp_lba = ptn->blk_btmp_lba + blk_btmp_sec;
    ide_write(ptn->hd, blk_btmp_lba, blk_btmp_addr, 1);
}

static int32_t blk_read(struct inode_sys *inode, uint32_t blk_idx, uint8_t *dst,
                        uint32_t cnt) {
    uint32_t blk_lba;
    uint32_t *buf = NULL;
    int32_t ret = 0;

    /* Get partition */
    struct ide_ptn *ptn = inode_get_ptn(inode->i_no);
    assert(NULL != ptn);

    /* Check cnt */
    if (0 == cnt) {
        printk("%s:cnt MUST NOT be zero.\n", __func__);
        return -1;
    }

    /* Get max block index */
    if (inode->i_size == 0)
        return -1;
    uint32_t blk_idx_max = (inode->i_size - 1) / BLOCK_SIZE;

    /* Check blk_idx */
    if ((blk_idx > blk_idx_max) || (blk_idx >= SINGLE_IDX_MAX)) {
        printk("%s:blk_idx(%d) is invalid.\n", __func__, blk_idx);
        return -1;
    }

    // check cnt
    if (cnt > blk_idx_max - blk_idx + 1 || cnt > SINGLE_IDX_MAX - blk_idx) {
        printk("%s:cnt(%d) is invalid.\n", __func__, cnt);
        return -1;
    }

    // get the single indirect blocks
    if (blk_idx + cnt > DIRECT_IDX_MAX) {
        blk_lba = inode->i_block[DIRECT_IDX_MAX];
        if (0 == blk_lba) {
            printk("%s:There is NO single indirect blocks.\n", __func__);
            return -1;
        }
        buf = (uint32_t *)sys_malloc(BLOCK_SIZE);
        if (buf == NULL)
            return -1;
        ide_read(ptn->hd, blk_lba, buf, (BLOCK_SIZE / SECTOR_SIZE));
    }

    // read the data from hard disk
    uint32_t idx = blk_idx;
    while (idx < (blk_idx + cnt)) {
        // get LBA
        if (idx < DIRECT_IDX_MAX) {
            // direct blocks
            blk_lba = inode->i_block[idx];
        } else if ((DIRECT_IDX_MAX <= idx) && (idx < SINGLE_IDX_MAX)) {
            // single blocks
            blk_lba = *(buf + (idx - DIRECT_IDX_MAX));
        } else {
            printk("%s:Out of bounds for idx(%d).\n", __func__, idx);
            ret = -1;
            break;
        }
        if (0 == blk_lba) {
            printk("%s:Invalid LBA for idx(%d).\n", __func__, idx);
            ret = -1;
            break;
        }
        // read from hard disk
        ide_read(ptn->hd, blk_lba, dst, (BLOCK_SIZE / SECTOR_SIZE));
        dst += BLOCK_SIZE;
        ret += BLOCK_SIZE;
        idx++;
    }

    // release memory
    if (NULL != buf) {
        sys_free(buf);
    }
    return ret;
}

static int32_t blk_write(struct inode_sys *inode, uint32_t blk_idx,
                         uint8_t *src, uint32_t cnt) {
    uint32_t blk_lba;
    uint32_t *buf = NULL;

    /* Get partition */
    struct ide_ptn *ptn = inode_get_ptn(inode->i_no);
    assert(NULL != ptn);

    /* Check cnt */
    if (0 == cnt) {
        printk("%s:cnt MUST NOT be zero.\n", __func__);
        return -1;
    }

    /* Check max block index */
    uint32_t blk_idx_max = blk_idx + cnt;
    if (blk_idx >= SINGLE_IDX_MAX || cnt > SINGLE_IDX_MAX - blk_idx) {
        printk("%s:blk_idx(%d) + cnt(%d) is out of bound.\n", __func__, blk_idx,
               cnt);
        return -1;
    }

    /* Get the single indirect blocks */
    if (blk_idx_max > DIRECT_IDX_MAX) {
        buf = (uint32_t *)sys_malloc(BLOCK_SIZE);
        if (buf == NULL)
            return -1;
        memset(buf, 0, BLOCK_SIZE);
        if (0 != inode->i_block[DIRECT_IDX_MAX]) {
            // already acquired
            blk_lba = inode->i_block[DIRECT_IDX_MAX];
            ide_read(ptn->hd, blk_lba, buf, (BLOCK_SIZE / SECTOR_SIZE));
        } else {
            // need acquire new block
            blk_lba = blk_acquire(ptn);
            if (blk_lba == (uint32_t)-1)
                goto failed;
            inode->i_block[DIRECT_IDX_MAX] = blk_lba;
        }
    }

    /* Write the data to hard disk */
    uint32_t idx = blk_idx;
    while (idx < (blk_idx + cnt)) {
        // get LBA
        if (idx < DIRECT_IDX_MAX) {
            // direct blocks
            blk_lba = inode->i_block[idx];
            if (0 == blk_lba) {
                blk_lba = blk_acquire(ptn);
                if (blk_lba == (uint32_t)-1)
                    goto failed;
                inode->i_block[idx] = blk_lba;
            }
        } else if ((DIRECT_IDX_MAX <= idx) && (idx < SINGLE_IDX_MAX)) {
            // single blocks
            blk_lba = *(buf + (idx - DIRECT_IDX_MAX));
            if (0 == blk_lba) {
                blk_lba = blk_acquire(ptn);
                if (blk_lba == (uint32_t)-1)
                    goto failed;
                *(buf + (idx - DIRECT_IDX_MAX)) = blk_lba;
            }
        } else {
            printk("%s:Out of bounds for idx(%d).\n", __func__, idx);
            break;
        }

        // write to hard disk
        ide_write(ptn->hd, blk_lba, src, (BLOCK_SIZE / SECTOR_SIZE));
        src += BLOCK_SIZE;
        idx++;
    }

    /* Update single indirect index */
    if (blk_idx_max > DIRECT_IDX_MAX) {
        blk_lba = inode->i_block[DIRECT_IDX_MAX];
        ide_write(ptn->hd, blk_lba, buf, BLOCK_SIZE / SECTOR_SIZE);
    }

    /* Release memory */
    if (NULL != buf) {
        sys_free(buf);
    }

    return 0;
failed:
    if (buf != NULL)
        sys_free(buf);
    return -1;
}

static void inode_table_update(struct inode_sys *inode) {
    /* Get partition */
    struct ide_ptn *ptn = inode_get_ptn(inode->i_no);

    /* Transfer inode number */
    uint32_t inode_no_hd = inode->i_no - ptn->inode_base;

    /* Update inode table to hard disk */
    char *buf = (char *)sys_malloc(SECTOR_SIZE);
    uint32_t inode_sec = inode_no_hd / INODE_PER_SEC;
    uint32_t inode_offset =
        (inode_no_hd % INODE_PER_SEC) * sizeof(struct inode_hd);
    uint32_t inode_lba = ptn->inode_table_lba + inode_sec;

    pr_debug("inode_sec=%d, inode_offset=%d, inode_lba=%d\n", inode_sec,
             inode_offset, inode_lba);

    ide_read(ptn->hd, inode_lba, buf, 1);
    memcpy(buf + inode_offset, inode, sizeof(struct inode_hd));
    ((struct inode_hd *)(buf + inode_offset))->i_no = inode_no_hd;
    ide_write(ptn->hd, inode_lba, buf, 1);
    sys_free(buf);
}
//=========================
// global variable
//=========================

//=========================
// internal functions
//=========================