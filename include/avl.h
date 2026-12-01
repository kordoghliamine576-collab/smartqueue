/* avl.h - AVL tree (self-balancing binary search tree) keyed by int64_t.
 *
 * Used by notify.c to remember, for each ticket id, the highest alert level
 * already pushed. Ticket ids grow monotonically, so a plain binary search
 * tree would degenerate into a linked list (O(n) search); the AVL rotations
 * keep the height <= 1.44 log2(n), so put/get/remove stay O(log n). */
#ifndef SQ_AVL_H
#define SQ_AVL_H

#include <stddef.h>
#include <stdint.h>

typedef struct AvlNode {
    int64_t key;
    int value;
    int height;                 /* height of the subtree rooted here (leaf = 1) */
    struct AvlNode *left;       /* keys smaller than `key` */
    struct AvlNode *right;      /* keys greater than `key` */
} AvlNode;

typedef struct {
    AvlNode *root;
    size_t size;                /* number of nodes */
} AvlTree;

void avl_init(AvlTree *t);
/* Inserts or replaces. Returns 0, or -1 if malloc failed (tree unchanged). */
int  avl_put(AvlTree *t, int64_t key, int value);
/* Binary search down the tree: pointer to the stored value, or NULL. */
int *avl_get(const AvlTree *t, int64_t key);
/* Returns 1 if the key was removed, 0 if it was absent. */
int  avl_remove(AvlTree *t, int64_t key);
int  avl_height(const AvlTree *t);
/* Frees every node (post-order traversal). */
void avl_free(AvlTree *t);

#endif
