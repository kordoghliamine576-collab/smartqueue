/* avl.c - AVL tree: insertion, search, deletion with rebalancing */
#include "avl.h"

#include <stdlib.h>

static int height(const AvlNode *n) { return n ? n->height : 0; }

static void update(AvlNode *n)
{
    int hl = height(n->left), hr = height(n->right);
    n->height = 1 + (hl > hr ? hl : hr);
}

/*      y            x
 *     / \          / \
 *    x   C  -->   A   y
 *   / \              / \
 *  A   B            B   C      */
static AvlNode *rotate_right(AvlNode *y)
{
    AvlNode *x = y->left;
    y->left = x->right;
    x->right = y;
    update(y);
    update(x);
    return x;
}

static AvlNode *rotate_left(AvlNode *x)
{
    AvlNode *y = x->right;
    x->right = y->left;
    y->left = x;
    update(x);
    update(y);
    return y;
}

/* Restores the AVL property (|height(left) - height(right)| <= 1). */
static AvlNode *rebalance(AvlNode *n)
{
    int balance;

    update(n);
    balance = height(n->left) - height(n->right);
    if (balance > 1) {                                   /* left heavy */
        if (height(n->left->left) < height(n->left->right))
            n->left = rotate_left(n->left);              /* left-right case */
        return rotate_right(n);
    }
    if (balance < -1) {                                  /* right heavy */
        if (height(n->right->right) < height(n->right->left))
            n->right = rotate_right(n->right);           /* right-left case */
        return rotate_left(n);
    }
    return n;
}

static AvlNode *insert(AvlNode *n, int64_t key, int value, AvlTree *t, int *oom)
{
    if (n == NULL) {
        AvlNode *node = malloc(sizeof(*node));
        if (node == NULL) { *oom = 1; return NULL; }
        node->key = key;
        node->value = value;
        node->height = 1;
        node->left = node->right = NULL;
        t->size++;
        return node;
    }
    if (key < n->key)      n->left = insert(n->left, key, value, t, oom);
    else if (key > n->key) n->right = insert(n->right, key, value, t, oom);
    else { n->value = value; return n; }                 /* replace */
    return rebalance(n);
}

static AvlNode *erase(AvlNode *n, int64_t key, int *removed)
{
    AvlNode *child, *succ;

    if (n == NULL) return NULL;
    if (key < n->key) {
        n->left = erase(n->left, key, removed);
    } else if (key > n->key) {
        n->right = erase(n->right, key, removed);
    } else {
        *removed = 1;
        if (n->left == NULL || n->right == NULL) {      /* 0 or 1 child */
            child = n->left ? n->left : n->right;
            free(n);
            return child;
        }
        /* 2 children: copy the in-order successor, then delete it */
        succ = n->right;
        while (succ->left) succ = succ->left;
        n->key = succ->key;
        n->value = succ->value;
        {
            int dummy = 0;
            n->right = erase(n->right, succ->key, &dummy);
        }
    }
    return rebalance(n);
}

static void free_nodes(AvlNode *n)
{
    if (n == NULL) return;
    free_nodes(n->left);
    free_nodes(n->right);
    free(n);
}

void avl_init(AvlTree *t)
{
    t->root = NULL;
    t->size = 0;
}

int avl_put(AvlTree *t, int64_t key, int value)
{
    int oom = 0;
    AvlNode *root = insert(t->root, key, value, t, &oom);
    if (oom) return -1;    /* only the missing leaf failed: tree is intact */
    t->root = root;
    return 0;
}

int *avl_get(const AvlTree *t, int64_t key)
{
    AvlNode *n = t->root;
    while (n != NULL) {                    /* iterative binary search */
        if (key < n->key) n = n->left;
        else if (key > n->key) n = n->right;
        else return &n->value;
    }
    return NULL;
}

int avl_remove(AvlTree *t, int64_t key)
{
    int removed = 0;
    t->root = erase(t->root, key, &removed);
    if (removed) t->size--;
    return removed;
}

int avl_height(const AvlTree *t) { return height(t->root); }

void avl_free(AvlTree *t)
{
    free_nodes(t->root);
    t->root = NULL;
    t->size = 0;
}
