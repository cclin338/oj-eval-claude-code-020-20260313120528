#include "buddy.h"
#define NULL ((void *)0)

// Maximum rank (16) and maximum number of rank-1 pages
#define MAX_RANK 16
#define PAGE_SIZE 4096

// Global state
static void *base_addr = NULL;
static int total_pages = 0;

// Free list for each rank
typedef struct free_node {
    struct free_node *next;
} free_node_t;

static free_node_t *free_lists[MAX_RANK + 1]; // free_lists[1] to free_lists[16]

// Page metadata: track allocation status and rank
typedef struct {
    int rank;      // Current rank of this page (0 if part of larger block)
    int allocated; // 1 if allocated, 0 if free
} page_meta_t;

static page_meta_t *page_metadata = NULL;

// Helper: get page index from pointer
static int get_page_index(void *p) {
    if (p < base_addr) return -1;
    long offset = (char *)p - (char *)base_addr;
    if (offset < 0 || offset % PAGE_SIZE != 0) return -1;
    int idx = offset / PAGE_SIZE;
    if (idx >= total_pages) return -1;
    return idx;
}

// Helper: get pointer from page index
static void *get_page_ptr(int idx) {
    if (idx < 0 || idx >= total_pages) return NULL;
    return (char *)base_addr + idx * PAGE_SIZE;
}

// Helper: calculate number of pages for a given rank
static int pages_for_rank(int rank) {
    if (rank <= 0 || rank > MAX_RANK) return 0;
    int pages = 1;
    for (int i = 1; i < rank; i++) {
        pages *= 2;
    }
    return pages;
}

// Helper: add page to free list
static void add_to_free_list(int rank, int page_idx) {
    void *p = get_page_ptr(page_idx);
    free_node_t *node = (free_node_t *)p;
    node->next = free_lists[rank];
    free_lists[rank] = node;
}

// Helper: remove page from free list (returns 1 if found, 0 if not)
static int remove_from_free_list(int rank, int page_idx) {
    void *target = get_page_ptr(page_idx);
    free_node_t **curr = &free_lists[rank];

    while (*curr != NULL) {
        if ((void *)(*curr) == target) {
            *curr = (*curr)->next;
            return 1;
        }
        curr = &(*curr)->next;
    }
    return 0;
}

// Helper: get buddy index
static int get_buddy_index(int page_idx, int rank) {
    int pages = pages_for_rank(rank);
    int buddy_idx = page_idx ^ pages;
    return buddy_idx;
}

// Helper: is this page index the start of a block at given rank?
static int is_block_start(int page_idx, int rank) {
    int pages = pages_for_rank(rank);
    return (page_idx % pages) == 0;
}

int init_page(void *p, int pgcount) {
    base_addr = p;
    total_pages = pgcount;

    // Initialize free lists
    for (int i = 0; i <= MAX_RANK; i++) {
        free_lists[i] = NULL;
    }

    // Allocate metadata (we'll use some space from the memory pool)
    // For simplicity, we use static allocation or external memory
    // In this implementation, we'll track metadata separately
    static page_meta_t metadata[128 * 1024 / 4]; // Max pages possible
    page_metadata = metadata;

    for (int i = 0; i < total_pages; i++) {
        page_metadata[i].rank = 0;
        page_metadata[i].allocated = 0;
    }

    // Create initial free blocks by merging into largest possible ranks
    int idx = 0;
    while (idx < total_pages) {
        // Find largest rank that fits
        int rank = MAX_RANK;
        while (rank > 0) {
            int pages = pages_for_rank(rank);
            if (idx + pages <= total_pages && is_block_start(idx, rank)) {
                // Mark this block as free at this rank
                page_metadata[idx].rank = rank;
                page_metadata[idx].allocated = 0;
                add_to_free_list(rank, idx);
                idx += pages;
                break;
            }
            rank--;
        }
        if (rank == 0) break; // Safety
    }

    return OK;
}

void *alloc_pages(int rank) {
    if (rank < 1 || rank > MAX_RANK) {
        return ERR_PTR(-EINVAL);
    }

    // Find a free block of the requested rank or larger
    int found_rank = rank;
    while (found_rank <= MAX_RANK && free_lists[found_rank] == NULL) {
        found_rank++;
    }

    if (found_rank > MAX_RANK) {
        return ERR_PTR(-ENOSPC);
    }

    // Get the block
    free_node_t *node = free_lists[found_rank];
    free_lists[found_rank] = node->next;
    int page_idx = get_page_index((void *)node);

    // Split down to the requested rank
    while (found_rank > rank) {
        found_rank--;
        int pages = pages_for_rank(found_rank);
        int buddy_idx = page_idx + pages;

        // Add buddy to free list
        page_metadata[buddy_idx].rank = found_rank;
        page_metadata[buddy_idx].allocated = 0;
        add_to_free_list(found_rank, buddy_idx);
    }

    // Mark as allocated
    page_metadata[page_idx].rank = rank;
    page_metadata[page_idx].allocated = 1;

    return get_page_ptr(page_idx);
}

int return_pages(void *p) {
    if (p == NULL) {
        return -EINVAL;
    }

    int page_idx = get_page_index(p);
    if (page_idx < 0 || page_idx >= total_pages) {
        return -EINVAL;
    }

    // Check if this is a valid allocated block
    if (!page_metadata[page_idx].allocated) {
        return -EINVAL;
    }

    int rank = page_metadata[page_idx].rank;
    page_metadata[page_idx].allocated = 0;

    // Try to merge with buddy
    while (rank < MAX_RANK) {
        int buddy_idx = get_buddy_index(page_idx, rank);

        // Check if buddy exists and is free at the same rank
        if (buddy_idx < 0 || buddy_idx >= total_pages) break;
        if (page_metadata[buddy_idx].allocated) break;
        if (page_metadata[buddy_idx].rank != rank) break;

        // Remove buddy from free list
        if (!remove_from_free_list(rank, buddy_idx)) break;

        // Merge: the lower address becomes the new block
        if (buddy_idx < page_idx) {
            page_idx = buddy_idx;
        }
        rank++;
        page_metadata[page_idx].rank = rank;
    }

    // Add merged block to free list
    add_to_free_list(rank, page_idx);

    return OK;
}

int query_ranks(void *p) {
    int page_idx = get_page_index(p);
    if (page_idx < 0 || page_idx >= total_pages) {
        return -EINVAL;
    }

    // Find the rank of the block this page belongs to
    // Search backwards to find the block start
    for (int r = MAX_RANK; r >= 1; r--) {
        int pages = pages_for_rank(r);
        int block_start = (page_idx / pages) * pages;

        if (page_metadata[block_start].rank == r) {
            return r;
        }
    }

    return 1; // Default to rank 1
}

int query_page_counts(int rank) {
    if (rank < 1 || rank > MAX_RANK) {
        return -EINVAL;
    }

    int count = 0;
    free_node_t *curr = free_lists[rank];
    while (curr != NULL) {
        count++;
        curr = curr->next;
    }

    return count;
}
