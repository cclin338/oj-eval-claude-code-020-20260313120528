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
    struct free_node *prev;
} free_node_t;

static free_node_t *free_lists[MAX_RANK + 1]; // free_lists[1] to free_lists[16]
static int free_counts[MAX_RANK + 1]; // Count of free blocks for each rank

// Page metadata: track allocation status and rank
typedef struct {
    int rank;      // Rank of the block starting at this page (or rank of block this belongs to)
    int allocated; // 1 if allocated, 0 if free
    int is_block_start; // 1 if this is the start of a block
} page_meta_t;

static page_meta_t *page_metadata = NULL;

// Helper: get page index from pointer
static inline int get_page_index(void *p) {
    if (p < base_addr) return -1;
    long offset = (char *)p - (char *)base_addr;
    if (offset < 0 || offset % PAGE_SIZE != 0) return -1;
    int idx = offset / PAGE_SIZE;
    if (idx >= total_pages) return -1;
    return idx;
}

// Helper: get pointer from page index
static inline void *get_page_ptr(int idx) {
    if (idx < 0 || idx >= total_pages) return NULL;
    return (char *)base_addr + idx * PAGE_SIZE;
}

// Helper: calculate number of pages for a given rank
static inline int pages_for_rank(int rank) {
    return 1 << (rank - 1);
}

// Helper: mark all pages in a block with rank info
static inline void mark_block(int page_idx, int rank, int allocated) {
    int pages = pages_for_rank(rank);
    for (int i = 0; i < pages; i++) {
        if (page_idx + i < total_pages) {
            page_metadata[page_idx + i].rank = rank;
            page_metadata[page_idx + i].allocated = allocated;
            page_metadata[page_idx + i].is_block_start = (i == 0) ? 1 : 0;
        }
    }
}

// Helper: add page to free list (doubly linked for O(1) removal)
static inline void add_to_free_list(int rank, int page_idx) {
    void *p = get_page_ptr(page_idx);
    free_node_t *node = (free_node_t *)p;
    node->next = free_lists[rank];
    node->prev = NULL;
    if (free_lists[rank] != NULL) {
        free_lists[rank]->prev = node;
    }
    free_lists[rank] = node;
    free_counts[rank]++;
}

// Helper: remove specific node from free list (O(1) with doubly linked list)
static inline void remove_node_from_free_list(int rank, free_node_t *node) {
    if (node->prev != NULL) {
        node->prev->next = node->next;
    } else {
        free_lists[rank] = node->next;
    }
    if (node->next != NULL) {
        node->next->prev = node->prev;
    }
    free_counts[rank]--;
}

// Helper: get buddy index
static inline int get_buddy_index(int page_idx, int rank) {
    int pages = pages_for_rank(rank);
    return page_idx ^ pages;
}

// Helper: is this page index the start of a block at given rank?
static inline int is_block_start(int page_idx, int rank) {
    int pages = pages_for_rank(rank);
    return (page_idx % pages) == 0;
}

int init_page(void *p, int pgcount) {
    base_addr = p;
    total_pages = pgcount;

    // Initialize free lists and counts
    for (int i = 0; i <= MAX_RANK; i++) {
        free_lists[i] = NULL;
        free_counts[i] = 0;
    }

    // Allocate metadata
    static page_meta_t metadata[128 * 1024 / 4]; // Max pages possible
    page_metadata = metadata;

    for (int i = 0; i < total_pages; i++) {
        page_metadata[i].rank = 0;
        page_metadata[i].allocated = 0;
        page_metadata[i].is_block_start = 0;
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
                mark_block(idx, rank, 0);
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
    remove_node_from_free_list(found_rank, node);
    int page_idx = get_page_index((void *)node);

    // Split down to the requested rank
    while (found_rank > rank) {
        found_rank--;
        int pages = pages_for_rank(found_rank);
        int buddy_idx = page_idx + pages;

        // Add buddy to free list
        mark_block(buddy_idx, found_rank, 0);
        add_to_free_list(found_rank, buddy_idx);
    }

    // Mark as allocated
    mark_block(page_idx, rank, 1);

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

    // Check if this is a valid allocated block start
    if (!page_metadata[page_idx].allocated || !page_metadata[page_idx].is_block_start) {
        return -EINVAL;
    }

    int rank = page_metadata[page_idx].rank;

    // Try to merge with buddy
    while (rank < MAX_RANK) {
        int buddy_idx = get_buddy_index(page_idx, rank);

        // Check if buddy exists and is free at the same rank
        if (buddy_idx < 0 || buddy_idx >= total_pages) break;
        if (page_metadata[buddy_idx].allocated) break;
        if (page_metadata[buddy_idx].rank != rank) break;
        if (!page_metadata[buddy_idx].is_block_start) break;

        // Remove buddy from free list
        free_node_t *buddy_node = (free_node_t *)get_page_ptr(buddy_idx);
        remove_node_from_free_list(rank, buddy_node);

        // Merge: the lower address becomes the new block
        if (buddy_idx < page_idx) {
            page_idx = buddy_idx;
        }
        rank++;
    }

    // Mark merged block as free
    mark_block(page_idx, rank, 0);
    add_to_free_list(rank, page_idx);

    return OK;
}

int query_ranks(void *p) {
    int page_idx = get_page_index(p);
    if (page_idx < 0 || page_idx >= total_pages) {
        return -EINVAL;
    }

    // Return the rank stored in metadata
    return page_metadata[page_idx].rank;
}

int query_page_counts(int rank) {
    if (rank < 1 || rank > MAX_RANK) {
        return -EINVAL;
    }

    return free_counts[rank];
}
