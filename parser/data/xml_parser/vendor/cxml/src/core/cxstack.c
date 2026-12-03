/*
 * Copyright © 2021 Jeremiah Ikosin
 * Distributed under the terms of the MIT license.
 */

#include "core/cxstack.h"

void _cxml_stack_init(_cxml_stack *cxstack) {
    if (!cxstack) return;
    cxstack->count = 0;
    cxstack->capacity = CXML_STACK_INLINE_CAP;
    cxstack->items = cxstack->inline_items;
}

void _cxml_stack__push(_cxml_stack *cxstack, void *node) {
    if (!cxstack || !node) return;
    if (cxstack->count >= cxstack->capacity) {
        int new_cap = cxstack->capacity * 2;
        void **next;
        if (cxstack->items == cxstack->inline_items) {
            next = ALLOC(void *, new_cap);
            memcpy(next, cxstack->inline_items,
                   (size_t)cxstack->count * sizeof(void *));
        } else {
            next = RALLOC(void *, cxstack->items, new_cap);
        }
        cxstack->items = next;
        cxstack->capacity = new_cap;
    }
    cxstack->items[cxstack->count++] = node;
}

void *_cxml_stack__pop(_cxml_stack *cxstack) {
    if (!cxstack || cxstack->count <= 0) return NULL;
    return cxstack->items[--cxstack->count];
}

void *_cxml_stack__get(_cxml_stack *cxstack) {
    if (!cxstack || cxstack->count <= 0) return NULL;
    return cxstack->items[cxstack->count - 1];
}

bool _cxml_stack_is_empty(_cxml_stack *stack) {
    return !stack || stack->count == 0;
}

int _cxml_stack_size(_cxml_stack *stack) {
    return stack ? stack->count : 0;
}

void _cxml_stack_free(_cxml_stack *cxstack) {
    if (!cxstack) return;
    if (cxstack->items != cxstack->inline_items) {
        FREE(cxstack->items);
    }
    _cxml_stack_init(cxstack);
}
