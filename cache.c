#include <stdio.h>
#include <stdlib.h>

#include "rv_emu.h"
    
void cache_init(struct cache_st *csp) {

    if (csp->type == CACHE_NONE) {
        return;
    }

    csp->block_mask = (csp->block_size) - 1;
    csp->index_mask = ((csp->size / csp->block_size) / csp->ways) - 1;

    csp->index_bits = 0;
    while (csp->index_mask & (1 << csp->index_bits)) {
              csp->index_bits++;
    }

    csp->block_bits = 0;
    while (csp->block_mask & (1 << csp->block_bits)) {
              csp->block_bits++;
    }

    for (int i = 0; i < CACHE_MAX_SLOTS; i++) {
        csp->slots[i].valid = 0;
        csp->slots[i].tag = 0;
        for (int j = 0; j < CACHE_MAX_BLOCK_SIZE; j++) {
            csp->slots[i].block[j] = 0;
        }
        // timestamp only used for SA cache
        csp->slots[i].timestamp = 0;
    }

    csp->refs = 0;
    csp->hits = 0;
    csp->misses = 0;
    csp->misses_cold = 0;
    csp->misses_hot = 0;

    verbose("Cache initialized.\n");
}

void cache_print(struct cache_st *csp, char *name) {
    int num_slots_used = 0;
    int i;

    for (i = 0; i < csp->size; i++) {
        if (csp->slots[i].valid == 1) {
            num_slots_used += 1;
        }
    }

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

// Direct mapped lookup
uint32_t cache_lookup_dm(struct cache_st *csp, uint64_t addr) {
    uint64_t tag;
    uint64_t index;
    uint64_t b_index;
    struct cache_slot_st *slot;
    uint32_t data;

    // Calculate block offset and index properly
    b_index = (addr >> 2) & (csp->block_size - 1);  // Block offset
    index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    tag = addr >> (csp->index_bits + csp->block_bits + 2);

    slot = &csp->slots[index];

    csp->refs += 1;
    if (slot->valid && (slot->tag == tag)) {
        csp->hits += 1;
        data = slot->block[b_index];
        
        verbose("  cache tag hit for index %d tag %X addr %lX\n",
                index, tag, addr);
    } else {
        csp->misses += 1;
        if (slot->valid == 0) {
            csp->misses_cold += 1;
            verbose("  cache tag (%X) miss for index %d tag %X addr %X (cold)\n",
                    slot->tag, index, tag, addr);
        } else {
            csp->misses_hot += 1;
            verbose("  cache tag (%X) miss for index %d tag %X addr %X (hot)\n",
                    slot->tag, index, tag, addr);
        }
        
        // On miss, load the entire block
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

uint32_t cache_lookup_sa(struct cache_st *csp, uint64_t addr) {
    uint64_t tag;
    uint64_t b_index;
    int set_index;
    struct cache_slot_st *slot;
    uint32_t data;

    if (0 == csp->size) {
        csp->misses += 1;
        return *((uint32_t *) addr);
    }

    csp->refs += 1;

    // Calculate block offset and index
    b_index = (addr >> 2) & (csp->block_size - 1);
    set_index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    tag = addr >> (csp->index_bits + csp->block_bits + 2);
    int set_base = set_index * csp->ways;

    // Check for hit
    for (int i = 0; i < csp->ways; i++) {
        slot = &csp->slots[set_base + i];
        if (slot->valid && slot->tag == tag) {
            csp->hits += 1;
            slot->timestamp = csp->refs;
            verbose("  cache tag hit for set %d way %d tag %X addr %lX\n",
                    set_index, i, tag, addr);
            return slot->block[b_index];
        }
    }

    // Cache miss - find invalid slot if any
    csp->misses += 1;
    slot = NULL;
    for (int i = 0; i < csp->ways; i++) {
        if (!csp->slots[set_base + i].valid) {
            slot = &csp->slots[set_base + i];
            csp->misses_cold += 1;
            verbose("  cache tag miss for set %d way %d tag %X addr %lX (cold)\n",
                    set_index, i, tag, addr);
            break;
        }
    }

    // No invalid slot, find LRU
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

    // Load the block
    uint64_t block_base = addr & ~((1ULL << (csp->block_bits + 2)) - 1);
    for (int i = 0; i < csp->block_size; i++) {
        uint64_t block_addr = block_base + (i << 2);
        slot->block[i] = *((uint32_t *)block_addr);
    }
    
    slot->tag = tag;
    slot->valid = true;
    slot->timestamp = csp->refs;
    data = slot->block[b_index];
    
    return data;
}


// Cache lookup
uint32_t cache_lookup(struct cache_st *csp, uint64_t addr) {
    uint32_t data;

    if (csp->type == CACHE_DM) {
        data = cache_lookup_dm(csp, addr);
    } else if (csp->type == CACHE_SA) {
        data = cache_lookup_sa(csp, addr);
    } else {
        data = *((uint32_t *) addr);
    }
    return data;
}