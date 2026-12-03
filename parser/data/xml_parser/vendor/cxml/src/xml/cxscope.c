/*
 * Copyright © 2021 Jeremiah Ikosin
 * Distributed under the terms of the MIT license.
 */

#include "xml/cxscope.h"

void _cxml_scope_table_init(struct _cxml_scope_table *table){
    table->enclosing_scope = NULL;
    table->owner_elem = NULL;
    cxml_table_init(&table->symbols);
}

void _cxml_scope_table_free(struct _cxml_scope_table *table){
    if (!table) return ;
    cxml_table_free(&table->symbols);
    FREE(table);
}

struct _cxml_scope_table * _cxml_scope_table_new(){
    struct _cxml_scope_table *scope = ALLOC(struct _cxml_scope_table, 1);
    _cxml_scope_table_init(scope);
    return scope;
}

void* _cxml_scope_table_lookup(struct _cxml_scope_table *table, const char *name){
    while (table) {
        void *val = cxml_table_get(&table->symbols, name);
        if (val != NULL) return val;
        table = table->enclosing_scope;
    }
    return NULL;
}

void* _cxml_scope_table_lookup_len(struct _cxml_scope_table *table, const char *name, int len){
    while (table) {
        void *val = cxml_table_get_len(&table->symbols, name, len);
        if (val != NULL) return val;
        table = table->enclosing_scope;
    }
    return NULL;
}

int _cxml_scope_table_insert(struct _cxml_scope_table *table, const char *name, void *symbol){
    if (!table) return -1;
    return cxml_table_put(&table->symbols, name, symbol);
}
