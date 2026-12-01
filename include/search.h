/* search.h - search algorithms used by the queue and the API.
 *   - linear search      : O(n), any order          (ticket by id)
 *   - binary search      : O(log n), sorted array   (ticket by number)
 *   - substring search   : O(n*m), case-insensitive (service by name)
 * (The AVL tree in avl.h provides tree search, O(log n).) */
#ifndef SQ_SEARCH_H
#define SQ_SEARCH_H

#include <stddef.h>
#include <stdint.h>
#include "db.h"
#include "ticket.h"

/* Index of the ticket with this id, or -1. */
long search_linear_by_id(const Ticket *t, size_t n, int64_t id);

/* `t` must be sorted by increasing number. Index or -1. */
long search_binary_by_number(const Ticket *t, size_t n, int64_t number);

/* 1 if `needle` occurs in `haystack`, ignoring ASCII case. Empty needle = 1. */
int search_contains_ci(const char *haystack, const char *needle);

/* Writes in out_idx (capacity n) the indexes of the services whose name
 * contains `query`; returns how many were found. */
size_t search_services(const Service *s, size_t n, const char *query,
                       size_t *out_idx);

#endif
