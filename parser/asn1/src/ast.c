#include "ast.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

AstNode *new_node(ast_node_type_t type, const char *value, AstNode *left, AstNode *right) {
    AstNode *node = (AstNode *)malloc(sizeof(AstNode));
    if (!node) return NULL;

    node->type = type;
    node->value = NULL;
    if (value) {
        const size_t length = strlen(value);
        if (length == SIZE_MAX) { free(node); return NULL; }
        node->value = (char *)malloc(length + 1u);
        if (!node->value) { free(node); return NULL; }
        memcpy(node->value, value, length + 1u);
    }
    node->left = left;
    node->right = right;

    return node;
}

void free_tree(AstNode *node) {
    while (node) {
        AstNode *right = node->right;
        free_tree(node->left);
        free(node->value);
        free(node);
        node = right;
    }
}

void print_tree(AstNode *node, int indent) {
    static const char *const type_names[] = {
        "MODULE", "ASSIGNMENT", "SEQUENCE", "SEQUENCE_OF", "SET", "SET_OF",
        "CHOICE", "TYPE_DEF", "INTEGER", "BOOLEAN", "OCTET_STRING",
        "BIT_STRING", "NULL", "IDENTIFIER", "OBJECT_IDENTIFIER", "OID_ARC"
    };
    const size_t type_count = sizeof(type_names) / sizeof(type_names[0]);

    while (node) {
        const char *label = ((unsigned int)node->type < type_count)
                                ? type_names[(unsigned int)node->type]
                                : "UNKNOWN";
        for (int i = 0; i < indent; i++) {
            printf("  ");
        }
        printf("%s", label);
        if (node->value) {
            printf(": %s", node->value);
        }
        printf("\n");
        if (node->left) {
            print_tree(node->left, indent + 1);
        }
        node = node->right;
    }
}

void ast_traverse_preorder(AstNode *node, void (*callback)(AstNode *node, void *data), void *data) {
    if (!callback) return;
    while (node) {
        callback(node, data);
        ast_traverse_preorder(node->left, callback, data);
        node = node->right;
    }
}

void ast_traverse_postorder(AstNode *node, void (*callback)(AstNode *node, void *data), void *data) {
    if (!node || !callback) return;
    ast_traverse_postorder(node->left, callback, data);
    ast_traverse_postorder(node->right, callback, data);
    callback(node, data);
}

AstNode *ast_find_node_by_type(AstNode *root, ast_node_type_t type) {
    while (root) {
        if (root->type == type) return root;
        AstNode *found = ast_find_node_by_type(root->left, type);
        if (found) return found;
        root = root->right;
    }
    return NULL;
}

AstNode *ast_find_node_by_value(AstNode *root, const char *value) {
    if (!value) return NULL;
    while (root) {
        if (root->value && strcmp(root->value, value) == 0) return root;
        AstNode *found = ast_find_node_by_value(root->left, value);
        if (found) return found;
        root = root->right;
    }
    return NULL;
}
