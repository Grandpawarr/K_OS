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
static int32_t blk_acquire(struct ide_ptn *ptn) {}

//=========================
// global variable
//=========================

//=========================
// internal functions
//=========================