#include <stdio.h>
#include <stdlib.h>

#include "rv_emu.h"
    
// Initialize a cache structure with the specified parameters
// This sets up the cache for either direct-mapped or set-associative operation
void cache_init(struct cache_st *csp) {
    // Skip initialization if cache is disabled
    if (csp->type == CACHE_NONE) {
        return;
    }

    // Calculate masks for block offset and index bits
    // These masks are used to extract different parts of a memory address:
    // - block_mask: Used to get the offset within a cache block (which word we want)
    // - index_mask: Used to determine which set/line in the cache to check
    csp->block_mask = (csp->block_size) - 1;
    csp->index_mask = ((csp->size / csp->block_size) / csp->ways) - 1;

    // Calculate how many bits are needed for index and block offset
    // This is used later when we need to extract these fields from addresses
    // We count bits by shifting left until we find the highest set bit
    csp->index_bits = 0;
    while (csp->index_mask & (1 << csp->index_bits)) {
              csp->index_bits++;
    }

    csp->block_bits = 0;
    while (csp->block_mask & (1 << csp->block_bits)) {
              csp->block_bits++;
    }

    // Initialize all cache slots to an invalid state
    // Each slot can hold:
    // - valid bit: indicates if the slot contains valid data
    // - tag: identifies which memory block is stored here
    // - block: the actual data (multiple words)
    // - timestamp: used for LRU replacement in set-associative cache
    for (int i = 0; i < CACHE_MAX_SLOTS; i++) {
        csp->slots[i].valid = 0;
        csp->slots[i].tag = 0;
        for (int j = 0; j < CACHE_MAX_BLOCK_SIZE; j++) {
            csp->slots[i].block[j] = 0;
        }
        // timestamp used for LRU replacement in set-associative cache
        // tracks when this slot was last accessed
        csp->slots[i].timestamp = 0;
    }

    // Initialize cache performance statistics
    csp->refs = 0;      // Total number of cache accesses
    csp->hits = 0;      // Number of times data was found in cache
    csp->misses = 0;    // Number of times data had to be fetched from memory
    csp->misses_cold = 0;  // Misses when slot was invalid (first access)
    csp->misses_hot = 0;   // Misses when slot was valid but tag didn't match

    verbose("Cache initialized.\n");
}

// Print cache statistics and configuration
void cache_print(struct cache_st *csp, char *name) {
    // Count how many cache slots are currently in use
    int num_slots_used = 0;
    int i;

    for (i = 0; i < csp->size; i++) {
        if (csp->slots[i].valid == 1) {
            num_slots_used += 1;
        }
    }

    // Print detailed cache information
    printf("=== Cache %s\n", name);
    printf("Type          = ");
    if (csp->type == CACHE_DM) {
        printf("direct mapped\n");
    } else if (csp->type == CACHE_SA) {
        printf("set associative\n");
    }
    printf("Size          = %d slots\n", csp->size);
    printf("Block size    = %d words\n", csp->block_size);
    printf("Ways          = %d\n", csp->ways);
    printf("References    = %d\n", csp->refs);
    printf("Hits          = %d (%.2f%% hit ratio)\n", csp->hits, 
           ((double) csp->hits / (double) csp->refs) * 100.00);
    printf("Misses        = %d (%.2f%% miss ratio)\n", csp->misses,
           ((double) csp->misses / (double) csp->refs) * 100.00);    
    printf("Misses (cold) = %d\n", csp->misses_cold);
    printf("Misses (hot)  = %d\n", csp->misses_hot);
    printf("%% Used        = %.2f%%\n", ((double) num_slots_used / (double) csp->size) * 100.0);    
}

// Direct mapped cache lookup implementation
// In a direct-mapped cache, each memory address maps to exactly one cache slot
// This is simple but can lead to conflicts if multiple addresses map to the same slot
uint32_t cache_lookup_dm(struct cache_st *csp, uint64_t addr) {
    uint64_t tag;
    uint64_t index;
    uint64_t b_index;
    struct cache_slot_st *slot;
    uint32_t data;

    // Extract the three parts of the memory address:
    // 1. b_index: Block offset (which word within the cache block we want)
    // 2. index: Which cache slot to check
    // 3. tag: The remaining bits used to verify we have the right data
    b_index = (addr >> 2) & (csp->block_size - 1);  // Block offset
    index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    tag = addr >> (csp->index_bits + csp->block_bits + 2);

    slot = &csp->slots[index];

    csp->refs += 1;
    // Check if we have a hit:
    // 1. The slot must be valid (contains data)
    // 2. The tag must match (we have the right memory block)
    if (slot->valid && (slot->tag == tag)) {
        csp->hits += 1;
        data = slot->block[b_index];
        
        verbose("  cache tag hit for index %d tag %X addr %lX\n",
                index, tag, addr);
    } else {
        csp->misses += 1;
        // Distinguish between two types of misses:
        // - Cold miss: The slot was empty (first access)
        // - Hot miss: The slot had data but for a different address
        if (slot->valid == 0) {
            csp->misses_cold += 1;
            verbose("  cache tag (%X) miss for index %d tag %X addr %X (cold)\n",
                    slot->tag, index, tag, addr);
        } else {
            csp->misses_hot += 1;
            verbose("  cache tag (%X) miss for index %d tag %X addr %X (hot)\n",
                    slot->tag, index, tag, addr);
        }
        
        // On a miss, we need to load the entire block from memory
        // This implements spatial locality - loading adjacent words
        // that might be needed soon
        uint64_t block_base = addr & ~((1ULL << (csp->block_bits + 2)) - 1);
        for (int i = 0; i < csp->block_size; i++) {
            uint64_t block_addr = block_base + (i << 2);
            slot->block[i] = *((uint32_t *)block_addr);
        }
        
        slot->valid = 1;
        slot->tag = tag;
        data = slot->block[b_index];
    }
    
    return data;
}

// Set-associative cache lookup implementation
// In a set-associative cache, each memory address maps to a set of cache slots
// This provides more flexibility than direct-mapped but requires more complex
// replacement logic
uint32_t cache_lookup_sa(struct cache_st *csp, uint64_t addr) {
    uint64_t tag;
    uint64_t b_index;
    int set_index;
    struct cache_slot_st *slot;
    uint32_t data;

    // Handle case where cache is disabled
    if (0 == csp->size) {
        csp->misses += 1;
        return *((uint32_t *) addr);
    }

    csp->refs += 1;

    // Extract address fields similar to direct-mapped cache
    // The main difference is that set_index points to a set of slots
    // rather than a single slot
    b_index = (addr >> 2) & (csp->block_size - 1);
    set_index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    tag = addr >> (csp->index_bits + csp->block_bits + 2);
    int set_base = set_index * csp->ways;  // Calculate starting index of the set

    // Check all ways in the set for a hit
    // In set-associative cache, we must check multiple slots
    // to see if any of them contain our data
    for (int i = 0; i < csp->ways; i++) {
        slot = &csp->slots[set_base + i];
        if (slot->valid && slot->tag == tag) {
            csp->hits += 1;
            slot->timestamp = csp->refs;  // Update LRU timestamp
            verbose("  cache tag hit for set %d way %d tag %X addr %lX\n",
                    set_index, i, tag, addr);
            return slot->block[b_index];
        }
    }

    // Cache miss - implement LRU replacement policy
    csp->misses += 1;
    slot = NULL;
    
    // First try to find an invalid slot in the set
    // This is preferred over replacing valid data
    for (int i = 0; i < csp->ways; i++) {
        if (!csp->slots[set_base + i].valid) {
            slot = &csp->slots[set_base + i];
            csp->misses_cold += 1;
            verbose("  cache tag miss for set %d way %d tag %X addr %lX (cold)\n",
                    set_index, i, tag, addr);
            break;
        }
    }

    // If no invalid slot found, find the least recently used slot
    // This implements the LRU (Least Recently Used) replacement policy
    if (!slot) {
        int lru = 0;
        uint64_t oldest_time = csp->slots[set_base].timestamp;
        for (int i = 1; i < csp->ways; i++) {
            if (csp->slots[set_base + i].timestamp < oldest_time) {
                oldest_time = csp->slots[set_base + i].timestamp;
                lru = i;
            }
        }
        slot = &csp->slots[set_base + lru];
        csp->misses_hot += 1;
        verbose("  cache tag miss for set %d way %d tag %X addr %lX (hot)\n",
                set_index, lru, tag, addr);
    }

    // Load the entire block from memory on miss
    // This implements spatial locality by loading adjacent words
    uint64_t block_base = addr & ~((1ULL << (csp->block_bits + 2)) - 1);
    for (int i = 0; i < csp->block_size; i++) {
        uint64_t block_addr = block_base + (i << 2);
        slot->block[i] = *((uint32_t *)block_addr);
    }
    
    slot->tag = tag;
    slot->valid = true;
    slot->timestamp = csp->refs;  // Update LRU timestamp
    data = slot->block[b_index];
    
    return data;
}

// Main cache lookup function that routes to appropriate implementation
// This is the entry point for all cache accesses
uint32_t cache_lookup(struct cache_st *csp, uint64_t addr) {
    uint32_t data;

    if (csp->type == CACHE_DM) {
        data = cache_lookup_dm(csp, addr);
    } else if (csp->type == CACHE_SA) {
        data = cache_lookup_sa(csp, addr);
    } else {
        // If cache is disabled, access memory directly
        data = *((uint32_t *) addr);
    }
    return data;
}