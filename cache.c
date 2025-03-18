#include <stdio.h>
#include <stdlib.h>

#include "rv_emu.h"
    
void cache_init(struct cache_st *csp) {
    if (csp->type == CACHE_NONE) {
        return;
    }

    // Calculate masks and bits for address decoding
    csp->block_mask = (csp->block_size) - 1;
    csp->index_mask = ((csp->size / csp->block_size) / csp->ways) - 1;

    // Calculate number of bits for index and block offset
    csp->index_bits = 0;
    while (csp->index_mask & (1 << csp->index_bits)) {
        csp->index_bits++;
    }

    csp->block_bits = 0;
    while (csp->block_mask & (1 << csp->block_bits)) {
        csp->block_bits++;
    }

    // Initialize all cache slots
    for (int i = 0; i < CACHE_MAX_SLOTS; i++) {
        csp->slots[i].valid = 0;
        csp->slots[i].tag = 0;
        for (int j = 0; j < CACHE_MAX_BLOCK_SIZE; j++) {
            csp->slots[i].block[j] = 0;
        }
        csp->slots[i].timestamp = 0;
    }

    // Initialize cache statistics
    csp->refs = 0;
    csp->hits = 0;
    csp->misses = 0;
    csp->misses_cold = 0;
    csp->misses_hot = 0;
    csp->slots_used = 0;

    verbose("Cache initialized with block size %d words\n", csp->block_size);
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

// Helper function to find LRU slot in a set
static struct cache_slot_st* find_lru_slot(struct cache_st *csp, int set_base, int ways) {
    struct cache_slot_st *lru_slot = &csp->slots[set_base];
    uint64_t oldest_timestamp = lru_slot->timestamp;

    for (int i = 1; i < ways; i++) {
        struct cache_slot_st *slot = &csp->slots[set_base + i];
        if (slot->timestamp < oldest_timestamp) {
            lru_slot = slot;
            oldest_timestamp = slot->timestamp;
        }
    }
    return lru_slot;
}

// Helper function to check if address is in stack
static bool is_stack_addr(uint64_t addr, uint8_t *stack, size_t stack_size) {
    return (addr >= (uint64_t)stack && addr < (uint64_t)(stack + stack_size));
}

// Helper function to check if address is in code region
static bool is_code_addr(uint64_t addr, uint32_t *code_start, size_t code_size) {
    return (addr >= (uint64_t)code_start && addr < (uint64_t)(code_start + code_size));
}

// Direct mapped lookup with block size support
uint32_t cache_lookup_dm(struct cache_st *csp, uint64_t addr) {
    uint64_t tag;
    uint64_t index;
    uint64_t b_index;
    struct cache_slot_st *slot;
    uint32_t data = 0;

    // Align address to word boundary
    addr = addr & ~3;

    // Calculate block index within the block
    b_index = (addr >> 2) & csp->block_mask;
    // Calculate cache index
    index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    // Calculate tag
    tag = addr >> (csp->index_bits + csp->block_bits + 2);

    slot = &csp->slots[index];

    csp->refs += 1;
    if (slot->valid && (slot->tag == tag)) {
        // hit
        csp->hits += 1;
        data = slot->block[b_index];
        verbose("  cache tag hit for index %d tag %X addr %lX\n",
                index, tag, addr);
    } else {
        // miss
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

        // Load the entire block from memory
        uint64_t block_addr = addr & ~(csp->block_mask << 2);
        for (int i = 0; i < csp->block_size; i++) {
            uint64_t curr_addr = block_addr + (i << 2);
            if (is_stack_addr(curr_addr, csp->stack, csp->stack_size)) {
                slot->block[i] = *((uint32_t *)curr_addr);
            } else if (is_code_addr(curr_addr, csp->code_start, csp->code_size)) {
                slot->block[i] = *((uint32_t *)curr_addr);
            } else {
                // For other memory regions, just read directly
                slot->block[i] = *((uint32_t *)curr_addr);
            }
        }
        
        slot->valid = 1;
        slot->tag = tag;
        data = slot->block[b_index];
    }
    
    return data;
}

// Set associative lookup with block size and LRU support
uint32_t cache_lookup_sa(struct cache_st *csp, uint64_t addr) {
    bool hit = false;
    uint32_t value;

    if (0 == csp->size) {
        csp->misses += 1;
        return *((uint32_t *) addr);
    }

    // Align address to word boundary
    addr = addr & ~3;

    csp->refs += 1;

    // Calculate block index within the block
    uint64_t b_index = (addr >> 2) & csp->block_mask;
    // Calculate tag
    uint64_t tag = addr >> (csp->index_bits + csp->block_bits + 2);
    // Calculate set index
    int set_index = (addr >> (csp->block_bits + 2)) & csp->index_mask;
    int set_base = set_index * csp->ways;

    struct cache_slot_st *slot = NULL;
    struct cache_slot_st *slot_found = NULL;
    struct cache_slot_st *slot_invalid = NULL;

    // Check each slot in the set
    for (int i = 0; i < csp->ways; i++) {
        slot = &csp->slots[set_base + i];
        if (slot->valid) {
            if (tag == slot->tag) {
                verbose("  cache tag hit for set %d way %d tag %X addr %lX\n",
                        set_index, i, tag, addr);
                hit = true;
                slot_found = slot;
                csp->hits++;
                break;
            }
        } else {
            slot_invalid = slot;
        }
    }

    if (!slot_found) {
        if (slot_invalid) {
            slot = slot_invalid;
            verbose("  cache tag (%X) miss for set %d tag %X addr %X (fill invalid slot)\n",
                    slot->tag, set_index, tag, addr);
            csp->misses += 1;
            csp->misses_cold += 1;
        } else {
            // Find LRU slot in the set
            slot = find_lru_slot(csp, set_base, csp->ways);
            verbose("  cache tag (%X) miss for set %d tag %X addr %X (evict LRU)\n",
                    slot->tag, set_index, tag, addr, 
                    ((slot->tag << (csp->index_bits + 2)) | (set_index << 2)));
            csp->misses += 1;
            csp->misses_hot += 1;
        }
    }

    if (!hit) {
        // Load the entire block from memory
        uint64_t block_addr = addr & ~(csp->block_mask << 2);
        for (int i = 0; i < csp->block_size; i++) {
            uint64_t curr_addr = block_addr + (i << 2);
            if (is_stack_addr(curr_addr, csp->stack, csp->stack_size)) {
                slot->block[i] = *((uint32_t *)curr_addr);
            } else if (is_code_addr(curr_addr, csp->code_start, csp->code_size)) {
                slot->block[i] = *((uint32_t *)curr_addr);
            } else {
                // For other memory regions, just read directly
                slot->block[i] = *((uint32_t *)curr_addr);
            }
        }
        slot->tag = tag;
        slot->valid = true;
    }

    value = slot->block[b_index];
    slot->timestamp = csp->refs;
    return value;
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
