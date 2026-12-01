/* search.c - linear, binary and substring search */
#include "search.h"

#include <ctype.h>
#include <string.h>

long search_linear_by_id(const Ticket *t, size_t n, int64_t id)
{
    size_t i;
    if (t == NULL) return -1;
    for (i = 0; i < n; i++)
        if (t[i].id == id) return (long)i;
    return -1;
}

long search_binary_by_number(const Ticket *t, size_t n, int64_t number)
{
    size_t lo = 0, hi = n;            /* search in [lo, hi) */
    if (t == NULL) return -1;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;  /* no overflow */
        if (t[mid].number == number) return (long)mid;
        if (t[mid].number < number) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

int search_contains_ci(const char *haystack, const char *needle)
{
    size_t i, j, hn, nn;
    if (needle == NULL || needle[0] == '\0') return 1;
    if (haystack == NULL) return 0;
    hn = strlen(haystack);
    nn = strlen(needle);
    for (i = 0; i + nn <= hn; i++) {
        for (j = 0; j < nn; j++) {
            if (tolower((unsigned char)haystack[i + j]) !=
                tolower((unsigned char)needle[j]))
                break;
        }
        if (j == nn) return 1;
    }
    return 0;
}

size_t search_services(const Service *s, size_t n, const char *query,
                       size_t *out_idx)
{
    size_t i, found = 0;
    if (s == NULL || out_idx == NULL) return 0;
    for (i = 0; i < n; i++)
        if (search_contains_ci(s[i].name, query)) out_idx[found++] = i;
    return found;
}
