#include "test.h"

/* The default test only inspects mounted metadata. */
void test_fs(void) {
    assert(root_dir.inode->i_size >= 2 * sizeof(struct dirent));
    assert(!strcmp(root_blk[0].filename, "."));
    assert(!strcmp(root_blk[1].filename, ".."));
    for (struct list_elem *e = ptn_list.head.next; e != &ptn_list.tail; e = e->next) {
        struct ide_ptn *ptn = elem2entry(struct ide_ptn, ptn_tag, e);
        if (ptn->inode_btmp.bits == NULL)
            continue;
        assert(bitmap_check(&ptn->inode_btmp, 0));
        assert(bitmap_check(&ptn->blk_btmp, 0));
    }
    printk("test_fs: OK (read only)\n");
}

/* DESTRUCTIVE: enable only with disposable data-disk images. */
void test_fs_format(void) {
    for (struct list_elem *e = ptn_list.head.next; e != &ptn_list.tail; e = e->next) {
        struct ide_ptn *ptn = elem2entry(struct ide_ptn, ptn_tag, e);
        fs_unmount(ptn);
        fs_format(ptn);
        fs_mount(ptn);
    }
    test_fs();
}
