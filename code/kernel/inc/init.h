#ifndef __KERNEL_INC_INIT_H
#define __KERNEL_INC_INIT_H
/**
 * @brief Initialise every kernel subsystem; call once from main().
 *
 * Order: mem_init -> intr_init -> syscall_init -> timer_init -> kthread_init
 *        -> printk_init -> enable interrupts -> ide_init -> fs_init.
 */
void kernel_init();
#endif