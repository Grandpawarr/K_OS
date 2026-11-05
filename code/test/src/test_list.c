#include "test.h"

struct test_item {
    int id;
    struct list_elem tag;
};

static bool check_id(struct list_elem *elem, int id) {
    struct test_item *item = elem2entry(struct test_item, tag, elem);
    return item->id == id;
}

void test_list(void) {
    struct list list;
    struct test_item first = {.id = 1}, second = {.id = 2};
    list_init(&list);
    assert(list_empty(&list));
    assert(list_pop(&list) == NULL);
    list_append(&list, &second.tag);
    list_push(&list, &first.tag);
    assert(list_len(&list) == 2);
    assert(list_find(&list, &second.tag));
    assert(list_traversal(&list, check_id, 2) == &second.tag);
    assert(list_pop(&list) == &first.tag);
    list_remove(&second.tag);
    assert(list_empty(&list));
}
