/**
 * @file assert.c
 * @brief kernel_panic(): print file/line/function/condition and halt.
 *
 * Used by the assert() macro in assert.h.
 */
#include "assert.h"
#include "interrupt.h"
#include "printk.h"
#include "stdbool.h"

void kernel_panic(char *filename, int line, const char *func,
                  const char *condition) {
    intr_set_status(false);
    printk("\n!!!!! error !!!!!\n");
    printk("Filename: %s\n", filename);
    printk("Line: %d\n", line);
    printk("Function: %s\n", func);
    printk("Condition: %s\n", condition);
    while (1)
        ;
}