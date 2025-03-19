#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rv_emu.h"
#include "bits.h"

#define DEBUG 0

// Helper function to handle unsupported instructions
// s: String describing the unsupported instruction type
// n: The value that was unsupported (e.g. funct7 field)
// Prints error message and exits program
static void unsupported(char *s, uint32_t n) {
    printf("unsupported %s 0x%x\n", s, n);
    exit(-1);
}

static void emu_r_type(rv_state *state, uint32_t iw) {
    uint32_t rd = (iw >> 7) & 0b11111;
    uint32_t rs1 = (iw >> 15) & 0b11111;
    uint32_t rs2 = (iw >> 20) & 0b11111;
    uint32_t funct3 = (iw >> 12) & 0b111;
    uint32_t funct7 = (iw >> 25) & 0b1111111;

    if (funct3 == 0b000) {
        if (funct7 == 0b0000000) {
            // ADD
            state->regs[rd] = state->regs[rs1] + state->regs[rs2];
        } else if (funct7 == 0b0000001) {
            // MUL - signed multiplication
            state->regs[rd] = (int64_t)state->regs[rs1] * (int64_t)state->regs[rs2];
        } else if (funct7 == 0b0100000) {
            // SUB
            state->regs[rd] = state->regs[rs1] - state->regs[rs2];
        } else {
            unsupported("R-type funct7 ADD", funct7);
        }
    } else if (funct3 == 0b101) {
        if (funct7 == 0b0000000) {
            // SRL (Shift Right Logical)
            state->regs[rd] = state->regs[rs1] >> (state->regs[rs2] & 0x3F);
        } else {
            unsupported("R-type funct7 SRL", funct7);
        }
    } else if (funct3 == 0b001) {
        if (funct7 == 0b0000000) {
            // SLL (Shift Left Logical)
            state->regs[rd] = state->regs[rs1] << (state->regs[rs2] & 0x3F);
        } else {
            unsupported("R-type funct7 SLL", funct7);
        }
    } else if (funct3 == 0b111) {
        if (funct7 == 0b0000000) {
            // AND
            state->regs[rd] = state->regs[rs1] & state->regs[rs2];
        } else {
            unsupported("R-type funct7 AND", funct7);
        }
    } else if (funct3 == 0b110) {
        if (funct7 == 0b0000000) {
            // OR
            state->regs[rd] = state->regs[rs1] | state->regs[rs2];
        } else if (funct7 == 0b0000001) {
            // REM (Remainder)
            state->regs[rd] = (int64_t)state->regs[rs1] % (int64_t)state->regs[rs2];
        } else {
            unsupported("R-type funct7 OR", funct7);
        }
    } else if (funct3 == 0b100) {
        if (funct7 == 0b0000001) {
            // DIV (signed)
            state->regs[rd] = (int64_t)state->regs[rs1] / (int64_t)state->regs[rs2];
        } else {
            unsupported("R-type funct7 XOR", funct7);
        }
    } else {
        unsupported("R-type funct3", funct3);
    }
    state->pc += 4; // Next instruction
    if (state->analyze) state->analysis.ir_count++;
}

static void emu_i_type(rv_state *state, uint32_t iw) {
    uint32_t rd = (iw >> 7) & 0b11111;
    uint32_t rs1 = (iw >> 15) & 0b11111;
    uint32_t funct3 = (iw >> 12) & 0b111;
    int32_t imm = ((int32_t)iw) >> 20; // Sign-extended immediate

    if (funct3 == 0b000) {
        // ADDI (also handles LI and MV which are pseudo-instructions that use ADDI)
        state->regs[rd] = state->regs[rs1] + imm;
    } else if (funct3 == 0b101) {
        // SRLI - logical right shift by immediate
        uint32_t shamt = imm & 0b111111;
        state->regs[rd] = state->regs[rs1] >> shamt;
    } else if (funct3 == 0b111) {
        // ANDI
        state->regs[rd] = state->regs[rs1] & imm;
    } else if (funct3 == 0b001) {
        // SLLI - logical left shift by immediate
        uint32_t shamt = imm & 0b111111;
        state->regs[rd] = state->regs[rs1] << shamt;
    } else {
        unsupported("I-type funct3", funct3);
    }
    state->pc += 4;
    if (state->analyze) state->analysis.ir_count++;
}

static void emu_b_type(rv_state *state, uint32_t iw) {
    uint32_t rs1 = (iw >> 15) & 0b11111;    // Source register 1
    uint32_t rs2 = (iw >> 20) & 0b11111;    // Source register 2
    uint32_t funct3 = (iw >> 12) & 0b111;   // Function field to determine branch type

    // B-type immediate is split into 4 parts in the instruction:
    // [12][10:5][4:1][11] - needs to be reordered to [12:1]
    uint32_t imm12 = (iw >> 31) & 0b1;      // Bit 12 (sign bit)
    uint32_t imm11 = (iw >> 7) & 0b1;       // Bit 11
    uint32_t imm10_5 = (iw >> 25) & 0b111111; // Bits 10-5
    uint32_t imm4_1 = (iw >> 8) & 0b1111;   // Bits 4-1

    // Reconstruct immediate in correct order and multiply by 2 (for byte addressing)
    // The << 1 is because branch offsets are in 2-byte units
    int32_t offset = ((imm12 << 12) | (imm11 << 11) | (imm10_5 << 5) | (imm4_1 << 1));
    
    // Sign extend the 13-bit offset to 32 bits
    // If imm12 is 1 (negative), fill upper 19 bits with 1s
    if (imm12) {
        offset |= 0xFFFFE000; // 0xFFFFE000 = 1111 1111 1111 1110 0000 0000 0000 0000
    }

    bool take_branch = false;
    if (funct3 == 0b100) {
        // BLT: Branch Less Than - signed comparison
        take_branch = (int64_t)state->regs[rs1] < (int64_t)state->regs[rs2];
    } else if (funct3 == 0b001) {
        // BNE - Branch if Not Equal - unsigned comparison
        take_branch = state->regs[rs1] != state->regs[rs2];
    } else if (funct3 == 0b000) {
        // BEQ - Branch if Equal - unsigned comparison
        take_branch = state->regs[rs1] == state->regs[rs2];
    } else if (funct3 == 0b101) {
        // BGE - Branch if Greater or Equal - signed comparison
        take_branch = (int64_t)state->regs[rs1] >= (int64_t)state->regs[rs2];
    } else {
        unsupported("B-type funct3", funct3);
    }

    if (take_branch) {
        state->pc = state->pc + offset;
        if (state->analyze) state->analysis.b_taken++;
    } else {
        state->pc += 4;
        if (state->analyze) state->analysis.b_not_taken++;
    }
}

static void emu_jalr(rv_state *state, uint32_t iw) {
    uint32_t rd = (iw >> 7) & 0b11111;      // Destination register for return address
    uint32_t rs1 = (iw >> 15) & 0b11111;    // Source register for jump target
    int32_t imm = ((int32_t)iw) >> 20;      // Sign-extended immediate

    uint64_t next_pc = state->pc + 4;        // Save next instruction address

    // Calculate target address: x[rs1] + sext(immediate)
    // The & ~1 ensures the target address is 2-byte aligned
    state->pc = (state->regs[rs1] + imm) & ~1;

    // Save return address if rd is not x0 (zero register)
    if (rd != 0) {
        state->regs[rd] = next_pc;
    }
    if (state->analyze) state->analysis.j_count++;
}

static void emu_load(rv_state *state, uint32_t iw) {
    uint32_t rd = (iw >> 7) & 0b11111;
    uint32_t rs1 = (iw >> 15) & 0b11111;
    uint32_t funct3 = (iw >> 12) & 0b111;
    int32_t imm = ((int32_t)iw) >> 20; // Sign-extended immediate

    uint64_t addr = state->regs[rs1] + imm;

    if (funct3 == 0b000) { // LB (byte, signed)
        state->regs[rd] = *(int8_t*)addr;
    } else if (funct3 == 0b010) { // LW (word, signed)
        state->regs[rd] = *(int32_t*)addr;
    } else if (funct3 == 0b011) { // LD (doubleword)
        state->regs[rd] = *(int64_t*)addr;
    } else if (funct3 == 0b100) { // LBU (byte, unsigned)
        state->regs[rd] = *(uint8_t*)addr;
    } else {
        unsupported("Load funct3", funct3);
    }

    state->pc += 4;
    if (state->analyze) {
        state->analysis.ld_count++;
    }
}

static void emu_store(rv_state *state, uint32_t iw) {
    uint32_t rs1 = (iw >> 15) & 0b11111;    // Base address register
    uint32_t rs2 = (iw >> 20) & 0b11111;    // Data to store
    uint32_t funct3 = (iw >> 12) & 0b111;   // Function field to determine store size

    // S-type immediate is split into two parts in the instruction:
    // [11:5][4:0] - needs to be reordered to [11:0]
    uint32_t imm11_5 = (iw >> 25) & 0b1111111;  // Upper 7 bits of immediate
    uint32_t imm4_0 = (iw >> 7) & 0b11111;      // Lower 5 bits of immediate
    
    // Reconstruct the 12-bit immediate
    int32_t imm = ((imm11_5 << 5) | imm4_0);
    
    // Sign extend the 12-bit immediate to 32 bits
    // If bit 11 is set (imm11_5 & 0x40), fill upper 20 bits with 1s
    if (imm11_5 & 0x40) {
        imm |= 0xFFFFF800; // 0xFFFFF800 = 1111 1111 1111 1111 1000 0000 0000 0000
    }

    uint64_t addr = state->regs[rs1] + imm;

    if (funct3 == 0b000) { // SB (store byte)
        *(uint8_t*)addr = state->regs[rs2] & 0xFF;  // Only store lowest byte
    } else if (funct3 == 0b010) { // SW (store word)
        *(uint32_t*)addr = state->regs[rs2] & 0xFFFFFFFF;  // Only store lowest 32 bits
    } else if (funct3 == 0b011) { // SD (store doubleword)
        *(uint64_t*)addr = state->regs[rs2];  // Store full 64-bit value
    } else {
        unsupported("Store funct3", funct3);
    }

    state->pc += 4;
    if (state->analyze) {
        state->analysis.st_count++;
    }
}

static void rv_one(rv_state *state) {
    uint32_t iw;
    
    // Always use cache lookup if cache simulation is enabled
    if (state->cache_sim) {
        iw = cache_lookup(&state->i_cache, state->pc);
    } else {
        iw = *((uint32_t*) state->pc);
    }

    uint32_t opcode = iw & 0b1111111;

    if (state->analyze) state->analysis.i_count++;

#if DEBUG
    printf("iw: %x\n", iw);
#endif

    switch (opcode) {
        case 0b0110011:
            // R-type instructions (add, mul, etc)
            emu_r_type(state, iw);
            break;
        case 0b0010011:
            // I-type instructions (addi, srli)
            emu_i_type(state, iw);
            break;
        case 0b0000011:
            // Load instructions
            emu_load(state, iw);
            break;
        case 0b0100011:
            // Store instructions
            emu_store(state, iw);
            break;
        case 0b1100011:
            // B-type instructions (bgt)
            emu_b_type(state, iw);
            break;
        case 0b1100111:
            // JALR (aka RET)
            emu_jalr(state, iw);
            break;
        case 0b1101111:
            // JAL (also handles J pseudo-instruction)
            {
                uint32_t rd = (iw >> 7) & 0b11111;
                // Reconstruct immediate for J-type instruction
                uint32_t imm20 = (iw >> 31) & 0b1;
                uint32_t imm10_1 = (iw >> 21) & 0b1111111111;
                uint32_t imm11 = (iw >> 20) & 0b1;
                uint32_t imm19_12 = (iw >> 12) & 0b11111111;

                // Assemble immediate in correct order and multiply by 2 for byte addressing
                int32_t offset = ((imm20 << 20) | (imm19_12 << 12) |
                                (imm11 << 11) | (imm10_1 << 1)) << 0;
                // Sign extend if necessary
                if (imm20) {
                    offset |= 0xFFE00000;
                }

                // Save return address if rd is not x0
                if (rd != 0) {
                    state->regs[rd] = state->pc + 4;
                }

                // Jump
                state->pc = state->pc + offset;
                if (state->analyze) state->analysis.j_count++;
            }
            break;
        default:
            unsupported("Unknown opcode", opcode);
    }
}

void rv_init(rv_state *state, uint32_t *target,
             uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    int i;

    // Initialize registers
    for (i = 0; i < RV_NUM_REGS; i++) {
        state->regs[i] = 0;
    }

    // Set initial register values
    state->regs[RV_A0] = a0;
    state->regs[RV_A1] = a1;
    state->regs[RV_A2] = a2;
    state->regs[RV_A3] = a3;
    state->regs[RV_SP] = (uint64_t)(state->stack + STACK_SIZE - 16);
    state->pc = (uint64_t)target;

    // Initialize analysis counters
    state->analysis.i_count = 0;
    state->analysis.ir_count = 0;
    state->analysis.ld_count = 0;
    state->analysis.st_count = 0;
    state->analysis.j_count = 0;
    state->analysis.b_taken = 0;
    state->analysis.b_not_taken = 0;

    // Initialize instruction cache if cache simulation is enabled
    if (state->cache_sim) {
        cache_init(&state->i_cache);
    }
}

// Main emulation loop that executes instructions until RV_STOP is reached
// Returns the value in register a0, which is conventionally used for function return values
uint64_t rv_emulate(rv_state *state) {
    while (state->pc != RV_STOP) {
        rv_one(state);  // Execute one instruction
    }
    return state->regs[RV_A0];  // Return value from a0 register
}

// Helper function to calculate and print percentages for instruction analysis
// fmt: Format string for printf (e.g., "Instructions = %d (%.2f%%)\n")
// numer: The count to calculate percentage for
// denom: The total count to calculate percentage against
static void print_pct(char *fmt, int numer, int denom) {
    double pct = 0.0;

    // Avoid division by zero
    if (denom)
        pct = (double) numer / (double) denom * 100.0;
    printf(fmt, numer, pct);
}

void rv_print(rv_analysis *a) {
    int b_total = a->b_taken + a->b_not_taken;

    printf("=== Analysis\n");
    print_pct("Instructions Executed  = %d\n", a->i_count, a->i_count);
    print_pct("R-type + I-type        = %d (%.2f%%)\n", a->ir_count, a->i_count);
    print_pct("Loads                  = %d (%.2f%%)\n", a->ld_count, a->i_count);
    print_pct("Stores                 = %d (%.2f%%)\n", a->st_count, a->i_count);
    print_pct("Jumps/JAL/JALR         = %d (%.2f%%)\n", a->j_count, a->i_count);
    print_pct("Conditional branches   = %d (%.2f%%)\n", b_total, a->i_count);
    print_pct("  Branches taken       = %d (%.2f%%)\n", a->b_taken, b_total);
    print_pct("  Branches not taken   = %d (%.2f%%)\n", a->b_not_taken, b_total);
}
