/**
 * @file memory.c
 * @brief Kernel memory management implementation.
 *
 * Layering (top to bottom):
 *   sys_malloc / sys_free      — byte-granularity heap (arena + block)
 *   page_malloc / page_free    — page-granularity API (pool selection)
 *   page_acquire / page_release— wire virtual pages to physical frames
 *   vaddr_* / palloc / pfree   — bitmap allocation in each pool
 *   pde_ptr / pte_ptr          — page-table access via recursive mapping
 *
 * External function contracts are documented in memory.h.
 */
#include "memory.h"
#include "list.h"
#include "math.h"
#include "print.h"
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
// internal struct
//=========================
/**
 * @brief Arena header stored at the start of each allocated page.
 *
 * Tracks whether the page is used as a large allocation (page count)
 * or split into fixed-size blocks (block count).
 */
struct arena {
    struct mem_block_desc
        *p_mem_block; /* Descriptor defining block size and free list. */
    uint32_t cnt; /* Page count if is_page_cnt=true, else free block count. */
    bool is_page_cnt; /* true = large alloc (pages), false = small alloc
                         (blocks). */
};

/**
 * @brief View of one free block inside an arena.
 *
 * Only meaningful while the block is free: the list node lives in the
 * block's own storage and is overwritten by user data once allocated.
 */
struct mem_block {
    struct list_elem free_elem; /**< Node linked into the descriptor's
                                   free_list. */
};

//=========================
// global variable
//=========================
/** @brief Physical frame pools: kernel / user halves of available RAM. */
struct p_pool k_p_pool, u_p_pool;

/** @brief Kernel virtual address pool (heap starts at K_HEAP_START). */
struct v_pool k_v_pool;

/** @brief The seven kernel block descriptors (16 B ... 1024 B). */
struct mem_block_desc k_mem_block[MEM_BLOCK_CNT];

/** @brief Serialises page-table writes in page_table_add(). */
static struct mutex mlock_pgtable;

//=========================
// internal functions
//=========================
/**
 * @brief Returns the virtual address of the Page Directory Entry (PDE) for a
 * given virtual address.
 *
 * @details
 * Uses recursive page directory mapping, where PDE[1023] points back
 * to the page directory itself, making 0xFFFFF000 the virtual address
 * of the page directory base.
 *
 * Each page-directory entry is 4 bytes.
 *
 * PDE = 0xFFC0,0000 + 0x3FF * 0x1000 + vaddr[31:22] * 4
 *     = 0xFFFF,F000 + vaddr[31:22] * 4
 *
 * 0xffc0,0000 = Virtual starting address of all Page Table mapping regions
 * 0x3ff => PDE[1023] points to the page directory itself
 *
 * @param vaddr  Virtual address to look up.
 * @return       Pointer to the PDE corresponding to vaddr.
 */
static uint32_t *pde_ptr(void *vaddr) {
    uint32_t vaddr_val = (uint32_t)vaddr;
    uint32_t *pde = (uint32_t *)((0xfffff000) + PDE_IDX(vaddr_val) * 4);
    return pde;
}

/**
 * @brief Returns the virtual address of the Page Table Entry (PTE) for a given
 * virtual address.
 *
 * Formula: pde = 0xFFC0,0000 + vaddr[31:22] * 0x1000 + vaddr[21:12] * 4
 *
 * @param vaddr Virtual address to look up.
 * @return Pointer to the PTE corresponding to vaddr.
 */
static uint32_t *pte_ptr(void *vaddr) {
    uint32_t vaddr_val = (uint32_t)vaddr;
    uint32_t *pte = (uint32_t *)(0xffc00000 + ((vaddr_val & 0xffc00000) >> 10) +
                                 PTE_IDX(vaddr_val) * 4);

    return pte;
}

/**
 * @brief Returns the virtual address of the Page Physical Address for a given
 * virtual address.
 *
 * Formula: physical address = pte[31:12] + vaddr[11:0]
 *
 * @param vaddr
 * @return uint32_t
 */
static uint32_t addr_v2p(void *vaddr) {
    uint32_t *pte = pte_ptr(vaddr);
    uint32_t vaddr_val = (uint32_t)vaddr;
    return ((*pte & 0xfffff000) + (vaddr_val & 0x00000fff));
}

/**
 * @brief Allocate pg_cnt consecutive virtual pages from a virtual address pool.
 *
 * @details
 * Two allocation modes depending on whether vaddr is NULL:
 *   - vaddr == NULL : auto-allocate; searches the bitmap for pg_cnt consecutive
 *                     free bits and returns the corresponding virtual address.
 *   - vaddr != NULL : fixed-address allocation; verifies that every page in
 *                     [vaddr, vaddr + pg_cnt * PG_SIZE) is free, then marks
 *                     them as used and returns vaddr.
 *
 * @param vp      Virtual address pool to allocate from.
 * @param vaddr   Desired starting virtual address, or NULL for auto-allocation.
 * @param pg_cnt  Number of consecutive pages to allocate.
 * @return void*  Starting virtual address of the allocated range,
 *                or NULL if allocation fails (no space or pages already in
 * use).
 */
static void *vaddr_acquire(struct v_pool *vp, void *vaddr, int pg_cnt) {
    void *vaddr_ret = NULL;
    uint32_t vaddr_val = (uint32_t)vaddr;
    int btmp_idx = -1;

    if (NULL == vaddr) {
        btmp_idx = bitmap_acquire(&vp->vaddr_bitmap, pg_cnt);
        if (-1 == btmp_idx) {
            return NULL;
        }
        vaddr_ret = (void *)vp->vaddr_start + (btmp_idx * PG_SIZE);
    } else {
        if (vaddr_val < vp->vaddr_start || vaddr_val % PG_SIZE != 0)
            return NULL;
        btmp_idx = (vaddr_val - vp->vaddr_start) / PG_SIZE;
        uint32_t pages = vp->vaddr_bitmap.len * 8;
        if ((uint32_t)btmp_idx >= pages || (uint32_t)pg_cnt > pages - btmp_idx)
            return NULL;
        for (int i = 0; i < pg_cnt; i++) {
            if (bitmap_check(&vp->vaddr_bitmap, btmp_idx + i))
                return NULL;
        }
        for (int i = 0; i < pg_cnt; i++)
            bitmap_set(&vp->vaddr_bitmap, btmp_idx + i, true);
        vaddr_ret = vaddr;
    }
    return vaddr_ret;
}

/**
 * @brief Release pg_cnt consecutive virtual pages back to a virtual address
 * pool.
 *
 * @details
 * Converts vaddr to a bitmap index via (vaddr - vp->vaddr_start) / PG_SIZE,
 * then clears pg_cnt bits starting at that index to mark the pages as free.
 * The caller is responsible for unmapping the corresponding physical pages
 * before calling this function.
 *
 * @param vp      Virtual address pool to release pages back to.
 * @param vaddr   Starting virtual address of the range to release.
 * @param pg_cnt  Number of consecutive pages to release.
 */
static void vaddr_release(struct v_pool *vp, void *vaddr, int pg_cnt) {
    uint32_t vaddr_val = (uint32_t)vaddr;
    int btmp_idx = 0;

    btmp_idx = (vaddr_val - vp->vaddr_start) / PG_SIZE;
    bitmap_release(&vp->vaddr_bitmap, btmp_idx, pg_cnt);
}

/**
 * @brief Allocate one physical frame from pool @p pp.
 *
 * @param pp  Physical pool to allocate from.
 * @return    Physical address of the frame, or NULL if the pool is full.
 */
static void *palloc(struct p_pool *pp) {
    void *paddr;
    int btmp_idx = -1;

    btmp_idx = bitmap_acquire(&pp->paddr_bitmap, 1);
    if (-1 == btmp_idx) {
        return NULL;
    }

    paddr = (void *)pp->paddr_start + (btmp_idx * PG_SIZE);
    return paddr;
}

/**
 * @brief Return one physical frame to pool @p pp.
 *
 * @param pp     Physical pool the frame was allocated from.
 * @param paddr  Physical address of the frame to free.
 */
static void pfree(struct p_pool *pp, void *paddr) {
    uint32_t paddr_val = (uint32_t)paddr;
    int bitmap_indx = 0;

    bitmap_indx = (paddr_val - pp->paddr_start) / PG_SIZE;
    bitmap_release(&pp->paddr_bitmap, bitmap_indx, 1);
}

/**
 * @brief Map a virtual address to a physical address in the page table.
 *
 * If the PDE is not present, allocates a new page table from the kernel
 * physical pool and initializes it to zero before mapping.
 *
 * @param vaddr Virtual address to map.
 * @param paddr Physical address to map to.
 */
static bool page_table_add(void *vaddr, void *paddr) {
    uint32_t paddr_val = (uint32_t)paddr;
    uint32_t *pde = pde_ptr(vaddr); /* PDE entry address for vaddr */
    uint32_t *pte = pte_ptr(vaddr); /* PTE entry address for vaddr */
    uint32_t pt_paddr;

    if (!(*pde & 0x00000001)) /* PDE not present */
    {
        /* Allocate a new page table from kernel pool */
        mutex_lock(&k_p_pool.mlock);
        pt_paddr = (uint32_t)palloc(&k_p_pool);
        mutex_unlock(&k_p_pool.mlock);
        if (pt_paddr == 0)
            return false;
        *pde = (pt_paddr | PG_US_U | PG_RW_W | PG_P_1);

        /* Zero out the new page table (4KB) */
        memset((void *)((int)pte & 0xfffff000), 0, PG_SIZE);
    }

    /* Map virtual address to physical address in PTE */
    *pte = (paddr_val | PG_US_U | PG_RW_W | PG_P_1);
    return true;
}

/**
 * @brief Removes the page table entry for a virtual address and invalidates
 *        the corresponding TLB entry via the invlpg instruction.
 *
 * @param vaddr Virtual address whose PTE is to be cleared.
 */
static void page_table_remove(void *vaddr) {
    uint32_t *pte = pte_ptr(vaddr);
    *pte &= ~PG_P_1;

    /* Update TLB */
    asm volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
}

/**
 * @brief Allocates @p pg_cnt pages by acquiring virtual addresses from @p vp,
 *        physical frames from @p pp, and wiring them together in the page
 * table.
 *
 * @param vp      Virtual address pool to allocate from.
 * @param pp      Physical address pool to allocate frames from.
 * @param vaddr   Requested starting virtual address; NULL lets the allocator
 * choose.
 * @param pg_cnt  Number of pages to allocate.
 * @return        Starting virtual address of the allocated region on success,
 *                or NULL if either virtual or physical allocation fails.
 */
static void page_release(struct v_pool *vp, struct p_pool *pp, void *vaddr,
                         int pg_cnt);

static void *page_acquire(struct v_pool *vp, struct p_pool *pp, void *vaddr,
                          int pg_cnt) {
    void *vaddr_ret = NULL;
    void *paddr = NULL;

    /* Acquire virtual address */
    mutex_lock(&vp->mlock);
    vaddr_ret = vaddr_acquire(vp, vaddr, pg_cnt);
    mutex_unlock(&vp->mlock);

    if (NULL == vaddr_ret) {
        return NULL;
    }

    int mapped = 0;
    for (; mapped < pg_cnt; mapped++) {
        mutex_lock(&pp->mlock);
        paddr = palloc(pp);
        mutex_unlock(&pp->mlock);
        if (paddr == NULL)
            break;
        mutex_lock(&mlock_pgtable);
        bool ok = page_table_add(vaddr_ret + mapped * PG_SIZE, paddr);
        mutex_unlock(&mlock_pgtable);
        if (!ok) {
            mutex_lock(&pp->mlock);
            pfree(pp, paddr);
            mutex_unlock(&pp->mlock);
            break;
        }
    }
    if (mapped != pg_cnt) {
        if (mapped != 0)
            page_release(vp, pp, vaddr_ret, mapped);
        mutex_lock(&vp->mlock);
        vaddr_release(vp, vaddr_ret + mapped * PG_SIZE, pg_cnt - mapped);
        mutex_unlock(&vp->mlock);
        return NULL;
    }

    return vaddr_ret;
}

/**
 * @brief Releases @p pg_cnt pages starting at @p vaddr: frees each physical
 *        frame back to @p pp, removes the corresponding page table entries,
 *        and returns the virtual address range to @p vp.
 *
 * @param vp      Virtual address pool the region belongs to.
 * @param pp      Physical address pool the frames were allocated from.
 * @param vaddr   Starting virtual address of the region to release.
 * @param pg_cnt  Number of pages to release.
 */
static void page_release(struct v_pool *vp, struct p_pool *pp, void *vaddr,
                         int pg_cnt) {
    void *vaddr_start = vaddr;
    void *paddr = NULL;

    void *vaddr_idx = vaddr_start;
    for (int i = 0; i < pg_cnt; vaddr_idx += PG_SIZE, i++) {
        mutex_lock(&mlock_pgtable);
        paddr = (void *)addr_v2p(vaddr_idx);
        page_table_remove(vaddr_idx);
        mutex_unlock(&mlock_pgtable);
        mutex_lock(&pp->mlock);
        pfree(pp, paddr);
        mutex_unlock(&pp->mlock);
    }

    /* Release virtual memory */
    mutex_lock(&vp->mlock);
    vaddr_release(vp, vaddr_start, pg_cnt);
    mutex_unlock(&vp->mlock);
}

/**
 * @brief Initializes the kernel and user physical memory pools as well as the
 *        kernel virtual address pool, including their backing bitmaps.
 *
 *        Physical memory layout assumed:
 *          [0, 1MB)              — reserved (BIOS, page tables, etc.)
 *          [1MB, 1MB+256*PG_SIZE) — page table area (256 pages)
 *          remainder             — split evenly between kernel and user pools,
 *                                  with the kernel pool capped at 1 GB.
 *
 * @param mem_total_size Total installed physical memory in bytes.
 */
static void pool_init(uint32_t mem_total_size) {
    TRACE_STR("memory total size: ");
    TRACE_INT(mem_total_size);
    TRACE_STR("\n");

    /* 1. Calculate the physical memory size for kernel and user. */
    uint32_t page_table_size = PG_SIZE * 256;
    uint32_t used_mem = page_table_size + 0x100000;
    uint32_t free_mem = mem_total_size - used_mem;
    uint32_t all_free_pages = free_mem / PG_SIZE;
    uint32_t kernel_free_pages = all_free_pages / 2;
    // The kernel physical space is limited to 1 GB = 0x40000 pages.
    if (kernel_free_pages > 0x40000) {
        kernel_free_pages = 0x40000;
    }
    uint32_t user_free_pages = all_free_pages - kernel_free_pages;

    TRACE_STR("kernel free pages: ");
    TRACE_INT(kernel_free_pages);
    TRACE_STR("\n");
    TRACE_STR("user free pages: ");
    TRACE_INT(user_free_pages);
    TRACE_STR("\n");

    /* 2a. Physical pool */
    uint32_t kp_start = used_mem;
    uint32_t up_start = kp_start + kernel_free_pages * PG_SIZE;
    k_p_pool.paddr_start = kp_start;
    u_p_pool.paddr_start = up_start;
    k_p_pool.size = kernel_free_pages * PG_SIZE;
    u_p_pool.size = user_free_pages * PG_SIZE;

    TRACE_STR("kernel physical pool start at ");
    TRACE_INT(k_p_pool.paddr_start);
    TRACE_STR("\n");
    TRACE_STR("user physical pool start at ");
    TRACE_INT(u_p_pool.paddr_start);
    TRACE_STR("\n");

    /* 2b. Physical pool bitmap */
    uint32_t kbm_length = kernel_free_pages / 8;
    uint32_t ubm_length = user_free_pages / 8;
    struct bitmap *btmp;
    void *btmp_addr;
    btmp = &k_p_pool.paddr_bitmap;
    btmp_addr = (void *)PADDR_BITMAP_BASE;
    bitmap_init(btmp, btmp_addr, kbm_length);
    bitmap_reset(btmp);

    btmp = &u_p_pool.paddr_bitmap;
    btmp_addr = (void *)PADDR_BITMAP_BASE + kbm_length;
    bitmap_init(btmp, btmp_addr, ubm_length);
    bitmap_reset(btmp);

    TRACE_STR("kernel physical pool bitmap: ");
    TRACE_INT((uint32_t)k_p_pool.paddr_bitmap.bits);
    TRACE_STR("\n");
    TRACE_STR("user physical pool bitmap: ");
    TRACE_INT((uint32_t)u_p_pool.paddr_bitmap.bits);
    TRACE_STR("\n");

    // physical pool lock
    mutex_init(&k_p_pool.mlock);
    mutex_init(&u_p_pool.mlock);

    /* 3a. Virtual pool */
    k_v_pool.vaddr_start = K_HEAP_START;

    TRACE_STR("kernel virtual pool start at ");
    TRACE_INT(k_v_pool.vaddr_start);
    TRACE_STR("\n");

    /* 3b. Virtual pool bitmap */
    btmp = &k_v_pool.vaddr_bitmap;
    btmp_addr = (void *)K_VADDR_BITMAP_BASE;
    // Stop before the recursive page-table mapping at 0xFFC00000.
    bitmap_init(btmp, btmp_addr, (0xFFC00000 - K_HEAP_START) / PG_SIZE / 8);
    bitmap_reset(btmp);

    TRACE_STR("kernel virtual pool bitmap: ");
    TRACE_INT((uint32_t)k_v_pool.vaddr_bitmap.bits);
    TRACE_STR("\n");

    // virtual pool lock
    mutex_init(&k_v_pool.mlock);
}

/**
 * @brief Return the address of the @p idx-th block inside arena @p a
 *        (blocks start right after the arena header).
 */
static struct mem_block *arena2block(struct arena *a, uint32_t idx) {
    return (struct mem_block *)((uint32_t)a + sizeof(struct arena) +
                                idx * a->p_mem_block->block_size);
}

/**
 * @brief Return the arena a block belongs to. Works because an arena is
 *        page-aligned and one page large, so masking off the low 12 bits
 *        of any block address yields its arena header.
 */
static struct arena *block2arena(struct mem_block *b) {
    return (struct arena *)((uint32_t)b & 0xfffff000);
}

/**
 * @brief Acquire a memory block from the pool.
 *
 * If the free list is empty, allocates a new arena (1 page),
 * splits it into blocks, and adds them to the free list.
 * Then pops one block from the free list and returns it.
 *
 * @param vp         Virtual memory pool.
 * @param pp         Physical memory pool.
 * @param mblock     Array of memory block descriptors, each entry represents a
 * block size spec (16, 32, 64, 128, 256, 512, 1024)
 * @param mblock_idx Index selecting which block size spec to use.
 * @return Pointer to allocated block, or NULL on failure.
 */
static void *mem_acquire(struct v_pool *vp, struct p_pool *pp,
                         struct mem_block_desc *mblock, uint32_t mblock_idx) {
    struct arena *a;
    struct mem_block *b;

    if (list_empty(&mblock[mblock_idx].free_list)) {
        /* Allocate a new page as arena. */
        a = (struct arena *)page_acquire(vp, pp, NULL, 1);
        if (NULL == a)
            return NULL;

        /* Initialize arena metadata. */
        memset(a, 0, PG_SIZE);
        a->p_mem_block = &mblock[mblock_idx];
        a->cnt = mblock[mblock_idx].blocks_per_arena;
        a->is_page_cnt = false;

        /* Split arena into blocks and add to free list. */
        for (uint32_t idx = 0; idx < mblock[mblock_idx].blocks_per_arena; idx++) {
            b = arena2block(a, idx);
            list_append(&a->p_mem_block->free_list, &b->free_elem);
        }
    }

    /* Pop one block from free list. */
    b = elem2entry(struct mem_block, free_elem,
                   list_pop(&mblock[mblock_idx].free_list));

    memset(b, 0, mblock[mblock_idx].block_size);

    /* Decrement arena's free block count. */
    a = block2arena(b);
    a->cnt--;

    return (void *)b;
}

/**
 * @brief Return one block to its arena's free list; when every block in
 *        the arena is free again, unlink them all and release the whole
 *        arena page back to the pools.
 *
 * @param vp     Virtual pool the arena page came from.
 * @param pp     Physical pool the arena page came from.
 * @param vaddr  Block previously returned by mem_acquire().
 */
static void mem_release(struct v_pool *vp, struct p_pool *pp, void *vaddr) {
    struct mem_block *b = vaddr;
    struct arena *a = block2arena(b);

    list_append(&a->p_mem_block->free_list, &b->free_elem);
    a->cnt++;

    /**
     * Check whether all memory blocks in this arena are free
     * if so, release the arena.
     */
    if (a->cnt == a->p_mem_block->blocks_per_arena) {
        uint32_t idx = 0;
        for (idx = 0; idx < a->p_mem_block->blocks_per_arena; idx++) {
            b = arena2block(a, idx);
            list_remove(&b->free_elem);
        }
        page_release(vp, pp, a, 1);
    }
}

//=========================
// external functions
//=========================

/** @brief Allocate whole pages from the selected pool. @see memory.h */
void *page_malloc(enum pool_flags pf, void *vaddr, int pg_cnt) {
    void *vaddr_start = NULL;
    if (pg_cnt <= 0)
        return NULL;

    if (PF_KERNEL == pf) {
        vaddr_start = page_acquire(&k_v_pool, &k_p_pool, vaddr, pg_cnt);
    } else if (PF_USER == pf) {
        // TODO: user process
    } else {
        // invalid pool flag
        return NULL;
    }

    return vaddr_start;
}

/** @brief Release whole pages back to the selected pool. @see memory.h */
void page_free(enum pool_flags pf, void *vaddr, int pg_cnt) {

    if (PF_KERNEL == pf) {
        page_release(&k_v_pool, &k_p_pool, vaddr, pg_cnt);
    } else if (PF_USER == pf) {
        // TODO: user process
    } else {
        // invalid pool flag
        return;
    }

    return;
}

/** @brief Kernel heap allocation (block or whole pages). @see memory.h */
void *sys_malloc(uint32_t size) {
    struct mem_block_desc *mblock = NULL;
    struct v_pool *vp;
    struct p_pool *pp;
    void *vaddr = NULL;

    // TODO: determine whether it is in kernel space or user space
    mblock = k_mem_block;
    vp = &k_v_pool;
    pp = &k_p_pool;

    if (size > 1024) {
        uint32_t page_cnt = DIV_ROUND_UP(size + sizeof(struct arena), PG_SIZE);
        struct arena *a = (struct arena *)page_acquire(vp, pp, NULL, page_cnt);
        if (NULL == a) {
            return NULL;
        }
        memset(a, 0, page_cnt * PG_SIZE);
        /* set arena info */
        a->p_mem_block = NULL;
        a->cnt = page_cnt;
        a->is_page_cnt = true;
        /* return arena info next block */
        vaddr = (void *)(a + 1);
    } else {
        /* using memory block and find a suitable size (size <= 1024) */
        uint8_t mblock_idx = 0;
        for (mblock_idx = 0; mblock_idx < MEM_BLOCK_CNT; mblock_idx++) {
            if (size <= mblock[mblock_idx].block_size) {
                break;
            }
        }

        mutex_lock(&mblock[mblock_idx].mlock);
        vaddr = mem_acquire(vp, pp, mblock, mblock_idx);
        mutex_unlock(&mblock[mblock_idx].mlock);
    }

    return vaddr;
}

/** @brief Free memory returned by sys_malloc(). @see memory.h */
void sys_free(void *vaddr) {
    struct v_pool *vp;
    struct p_pool *pp;
    struct arena *a = block2arena((struct mem_block *)vaddr);

    // TODO: determine whether it is in kernel space or user space
    vp = &k_v_pool;
    pp = &k_p_pool;

    if (a->is_page_cnt) {
        page_release(vp, pp, a, a->cnt);
    } else {
        /* memory block */
        struct mem_block_desc *desc = a->p_mem_block;
        mutex_lock(&desc->mlock);
        mem_release(vp, pp, vaddr);
        mutex_unlock(&desc->mlock);
    }
}

/** @brief Initialize the seven block-size descriptors. @see memory.h */
void mem_block_init(struct mem_block_desc *p_mem_block) {
    uint32_t block_size = 16;
    for (int idx = 0; idx < MEM_BLOCK_CNT; idx++, block_size *= 2) {
        p_mem_block[idx].block_size = block_size;
        p_mem_block[idx].blocks_per_arena =
            (PG_SIZE - sizeof(struct arena)) / block_size;
        list_init(&p_mem_block[idx].free_list);

        /* Lock init */
        mutex_init(&p_mem_block[idx].mlock);
    }
}

/** @brief Initialize the whole memory subsystem. @see memory.h */
void mem_init() {
    TRACE_STR("mem_init()\n");
    uint32_t mem_total_size = (*(uint32_t *)MEM_SIZE_ADDR);
    pool_init(mem_total_size);
    mem_block_init(k_mem_block);
    mutex_init(&mlock_pgtable);
}