#include "next_dma.h"

#include "next_machine.h"

#include <string.h>

enum {
    NEXT_DMA_RESET_CYCLE_LEN = 3,
    NEXT_DDMA_PHYSICAL = 1,
    NEXT_DDMA_RECTANGLE = 2,
    NEXT_DDMA_TRANSPARENT = 4,
    NEXT_DDMA_FILL = 8,
    NEXT_DDMA_LAYER2 = 16,
    NEXT_DDMA_SHADOW = 32
};

enum {
    NEXT_DDMA_WIDTH,
    NEXT_DDMA_HEIGHT,
    NEXT_DDMA_STRIDE_A,
    NEXT_DDMA_STRIDE_B
};

static void next_dma_clear_extension(NextDma *dma) {
    dma->ddma_flags = 0;
    dma->ddma_high_a = dma->ddma_high_b = 0;
    memset(dma->ddma_geometry, 0, sizeof(dma->ddma_geometry));
    dma->ddma_transparent = dma->ddma_fill = 0;
    dma->row_column = 0;
}

static uint8_t next_dma_cycle_len(uint8_t value) {
    switch (value & 0x03) {
    case 0x01:
        return 3;
    case 0x02:
        return 2;
    default:
        return 4;
    }
}

static uint8_t next_dma_addr_mode(uint8_t value) {
    if (value & 0x20) {
        return NEXT_DMA_ADDR_FIXED;
    }
    if (value & 0x10) {
        return NEXT_DMA_ADDR_INCREMENT;
    }
    return NEXT_DMA_ADDR_DECREMENT;
}

static uint32_t next_dma_step_addr(uint32_t address, uint8_t mode) {
    switch (mode) {
    case NEXT_DMA_ADDR_INCREMENT:
        return address + 1;
    case NEXT_DMA_ADDR_DECREMENT:
        return address - 1;
    default:
        return address;
    }
}

static void next_dma_push(NextDma *dma, uint8_t op) {
    if (dma->pending_count < NEXT_DMA_PENDING_CAPACITY) {
        dma->pending[dma->pending_count++] = op;
    }
}

static uint16_t next_dma_counter_init(const NextDma *dma) {
    return dma->z80_mode ? 0xFFFF : 0;
}

static int next_dma_first_read_reg(const NextDma *dma) {
    int reg;
    for (reg = 0; reg < 7; ++reg) {
        if (dma->read_mask & (1u << reg)) {
            return reg;
        }
    }
    return 0;
}

static int next_dma_next_read_reg(const NextDma *dma, int cur) {
    int i;
    for (i = 1; i <= 7; ++i) {
        int reg = (cur + i) % 7;
        if (dma->read_mask & (1u << reg)) {
            return reg;
        }
    }
    return 0;
}

void next_dma_init(NextDma *dma) {
    if (dma == NULL) return;
    for (size_t i = 0; i < sizeof(*dma); ++i) {
        ((uint8_t *)dma)[i] = 0;
    }
    dma->a_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
    dma->b_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
    dma->read_mask = 0x7F;
}

void next_dma_reset(NextDma *dma) {
    if (dma == NULL) return;
    dma->wedged = false;
    dma->pending_count = 0;
    dma->active_burst = false;
    dma->hold_cpu = false;
    dma->in_transfer = false;
    dma->remaining = 0;
    dma->next_due = 0;
    dma->counter = 0;
    dma->a_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
    dma->b_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
    dma->prescaler = 0;
    dma->mode = NEXT_DMA_MODE_CONTINUOUS;
    dma->auto_restart = false;
    dma->read_mask = 0x7F;
    dma->read_reg = 0;
    dma->end_of_block = false;
    dma->at_least_one = false;
    dma->pending_charge = 0;
    next_dma_clear_extension(dma);
}

void next_dma_set_z80_mode(NextDma *dma, bool on) {
    dma->z80_mode = on;
}

static uint8_t next_dma_flags(const NextDma *dma) {
    return dma->z80_mode ? 0 : dma->ddma_flags;
}

static void next_dma_load_addresses(NextDma *dma) {
    dma->cur_a = ((uint32_t)dma->ddma_high_a << 16) | dma->port_a_start;
    dma->cur_b = ((uint32_t)dma->ddma_high_b << 16) | dma->port_b_start;
    dma->row_a = dma->cur_a;
    dma->row_b = dma->cur_b;
    dma->row_column = 0;
}

static void next_dma_transfer_byte(NextMachine *machine, NextDma *dma) {
    const uint8_t flags = next_dma_flags(dma);
    const bool physical = (flags & NEXT_DDMA_PHYSICAL) != 0;
    const bool fill = (flags & NEXT_DDMA_FILL) != 0;
    const uint32_t source = dma->a_to_b ? dma->cur_a : dma->cur_b;
    const uint32_t destination = dma->a_to_b ? dma->cur_b : dma->cur_a;
    const bool source_io = dma->a_to_b ? dma->a_is_io : dma->b_is_io;
    const bool destination_io = dma->a_to_b ? dma->b_is_io : dma->a_is_io;
    uint8_t value = dma->ddma_fill;
    if (!fill) {
        if (source_io && ((uint8_t)source == 0x6B || (uint8_t)source == 0x0B)) {
            /* The DMA command port is not decoded while the DMA owns
               the bus (zxnext.vhd port_dma_rd/wr gated by holds_bus);
               the read floats high and does not advance DMA state. */
            value = 0xFF;
        }
        else if (source_io)
            value = next_machine_read_port(machine, (uint16_t)source);
        else if (physical)
            value = next_machine_read_sram(machine, source);
        else
            value = next_machine_read_memory(machine, (uint16_t)source);
    }

    ++dma->counter;
    --dma->remaining;
    if (fill || (flags & NEXT_DDMA_TRANSPARENT) == 0 || value != dma->ddma_transparent) {
        if (destination_io &&
            ((uint8_t)destination == 0x6B || (uint8_t)destination == 0x0B)) {
            /* Self-write to the DMA command port is dropped while the
               DMA holds the bus. */
        }
        else if (destination_io)
            next_machine_write_port(machine, (uint16_t)destination, value);
        else if (physical)
            next_machine_write_sram(machine, destination, value);
        else
            next_machine_write_memory(machine, (uint16_t)destination, value);
    }
    if (!dma->in_transfer)
        return;

    if ((flags & NEXT_DDMA_RECTANGLE) != 0 &&
        ++dma->row_column >= dma->ddma_geometry[NEXT_DDMA_WIDTH]) {
        dma->row_column = 0;
        dma->row_a += dma->ddma_geometry[NEXT_DDMA_STRIDE_A];
        dma->row_b += dma->ddma_geometry[NEXT_DDMA_STRIDE_B];
        dma->cur_a = dma->row_a;
        dma->cur_b = dma->row_b;
    } else {
        if (!fill || !dma->a_to_b)
            dma->cur_a = next_dma_step_addr(dma->cur_a, dma->a_mode);
        if (!fill || dma->a_to_b)
            dma->cur_b = next_dma_step_addr(dma->cur_b, dma->b_mode);
    }
}

/* byteCycles: read cycle length + write cycle length, source/dest per
   direction. */
static uint64_t next_dma_byte_cycles_for(const NextDma *dma) {
    uint8_t src_cyc = dma->a_cycle_len;
    uint8_t dst_cyc = dma->b_cycle_len;
    if (!dma->a_to_b) {
        src_cyc = dma->b_cycle_len;
        dst_cyc = dma->a_cycle_len;
    }
    return (next_dma_flags(dma) & NEXT_DDMA_FILL) != 0 ? dst_cyc :
           (uint64_t)src_cyc + (uint64_t)dst_cyc;
}

static uint64_t next_dma_prescaler_tstates(const NextMachine *machine, const NextDma *dma) {
    uint64_t mul = 1;
    int speed = machine->cpu_speed_multiplier;
    if (speed > 0) {
        mul = (uint64_t)speed;
    }
    return 4ull * (uint64_t)dma->prescaler * mul;
}

static uint64_t next_dma_per_byte_cycles(const NextMachine *machine, const NextDma *dma) {
    uint64_t per = next_dma_byte_cycles_for(dma);
    uint64_t p = next_dma_prescaler_tstates(machine, dma);
    if (p > per) {
        per = p;
    }
    /* Prescaled transfers pay bus acquire/reacquire cycles per byte
       (WAITING_ACK in dma.vhd): 2 in burst mode, 1 in continuous. */
    if (dma->prescaler != 0) {
        per += dma->mode == NEXT_DMA_MODE_BURST ? 2 : 1;
    }
    return per;
}

/* True when the next byte's read or write cycle is stretched by ULA
   contention right now (FPGA wait_n stalls TRANSFERING_READ_4/WRITE_4). */
static bool next_dma_endpoint_waiting(const NextMachine *machine, const NextDma *dma) {
    const uint8_t flags = next_dma_flags(dma);
    const bool physical = (flags & NEXT_DDMA_PHYSICAL) != 0;
    const bool fill = (flags & NEXT_DDMA_FILL) != 0;
    const uint32_t source = dma->a_to_b ? dma->cur_a : dma->cur_b;
    const uint32_t destination = dma->a_to_b ? dma->cur_b : dma->cur_a;
    const bool source_io = dma->a_to_b ? dma->a_is_io : dma->b_is_io;
    const bool destination_io = dma->a_to_b ? dma->b_is_io : dma->a_is_io;
    if (physical)
        return false;
    if (!fill && !source_io &&
        next_machine_dma_wait(machine, (uint16_t)source, false) != 0) {
        return true;
    }
    return !destination_io &&
           next_machine_dma_wait(machine, (uint16_t)destination, true) != 0;
}

static void next_dma_finish_block(NextDma *dma) {
    dma->end_of_block = true;
    if (dma->auto_restart) {
        next_dma_load_addresses(dma);
        dma->counter = next_dma_counter_init(dma);
    }
    else {
        /* Entering IDLE clears the status T bit (dma.vhd IDLE state);
           auto-restarted blocks never enter IDLE, so T survives those. */
        dma->at_least_one = false;
    }
}

/* Bytes left in the block from the current counter position. */
static uint32_t next_dma_block_bytes(const NextDma *dma) {
    if ((next_dma_flags(dma) & NEXT_DDMA_RECTANGLE) != 0) {
        const uint16_t width = dma->ddma_geometry[NEXT_DDMA_WIDTH];
        const uint16_t height = dma->ddma_geometry[NEXT_DDMA_HEIGHT];
        if (width == 0 || height == 0)
            return 1;
        return (uint32_t)width * height;
    }
    /* Block length 0 transfers a single byte: the VHDL FSM always
       completes the first byte and only then compares the counter
       against the length (dma.vhd TRANSFERING_WRITE_4). */
    if (dma->block_len == 0)
        return 1;
    return dma->counter < dma->block_len ? (uint32_t)dma->block_len - dma->counter :
           dma->counter == 0xFFFF ? (uint32_t)dma->block_len + 1 : 1;
}

static void next_dma_trigger(NextMachine *machine, NextDma *dma) {
    if (dma->in_transfer || dma->active_burst) {
        return;
    }
    /* A prescaled burst yields the bus between bytes. All transfers run
       against the machine clock so video observes individual writes. */
    dma->active_burst = true;
    dma->hold_cpu = dma->mode == NEXT_DMA_MODE_CONTINUOUS || dma->prescaler == 0;
    dma->remaining = next_dma_block_bytes(dma);
    dma->next_due = machine->ticks + next_dma_per_byte_cycles(machine, dma);
}

void next_dma_step(NextMachine *machine, uint64_t now) {
    NextDma *dma = &machine->dma;
    uint64_t per;
    if (!dma->active_burst) {
        return;
    }
    per = next_dma_per_byte_cycles(machine, dma);
    dma->in_transfer = true;
    while (dma->remaining > 0 && now >= dma->next_due) {
        if (next_dma_endpoint_waiting(machine, dma)) {
            /* wait_n asserted: stall this byte one tick (charged to a
               burst-mode CPU like the other bus-wait cycles). */
            ++dma->next_due;
            if (!dma->hold_cpu) {
                ++dma->pending_charge;
            }
            break;
        }
        next_dma_transfer_byte(machine, dma);
        if (!dma->in_transfer) {
            return;
        }
        dma->at_least_one = true;
        if (!dma->hold_cpu) {
            /* A held CPU is not running, so the bus time is already spent.
               Prescaled burst bytes also charge the acquire cycles. */
            dma->pending_charge += next_dma_byte_cycles_for(dma) +
                (dma->prescaler != 0 ? 2 : 0);
        }
        dma->next_due += per;
    }
    dma->in_transfer = false;
    if (dma->remaining == 0) {
        next_dma_finish_block(dma);
        if (dma->auto_restart) {
            dma->remaining = next_dma_block_bytes(dma);
        } else {
            dma->active_burst = false;
            dma->hold_cpu = false;
        }
    }
}

uint64_t next_dma_take_charge(NextDma *dma) {
    uint64_t charge = dma->pending_charge;
    dma->pending_charge = 0;
    return charge;
}

static void next_dma_apply_pending(NextMachine *machine, NextDma *dma, uint8_t op, uint8_t value) {
    switch (op) {
    case NEXT_DMA_OP_PORT_A_LOW:
        dma->port_a_start = (uint16_t)((dma->port_a_start & 0xFF00u) | value);
        break;
    case NEXT_DMA_OP_PORT_A_HIGH:
        dma->port_a_start = (uint16_t)((dma->port_a_start & 0x00FFu) | ((uint16_t)value << 8));
        break;
    case NEXT_DMA_OP_BLOCK_LEN_LOW:
        dma->block_len = (uint16_t)((dma->block_len & 0xFF00u) | value);
        if (dma->active_burst) {
            dma->remaining = next_dma_block_bytes(dma);
        }
        break;
    case NEXT_DMA_OP_BLOCK_LEN_HIGH:
        dma->block_len = (uint16_t)((dma->block_len & 0x00FFu) | ((uint16_t)value << 8));
        if (dma->active_burst) {
            dma->remaining = next_dma_block_bytes(dma);
        }
        break;
    case NEXT_DMA_OP_PORT_B_LOW:
        dma->port_b_start = (uint16_t)((dma->port_b_start & 0xFF00u) | value);
        break;
    case NEXT_DMA_OP_PORT_B_HIGH:
        dma->port_b_start = (uint16_t)((dma->port_b_start & 0x00FFu) | ((uint16_t)value << 8));
        break;
    case NEXT_DMA_OP_A_TIMING:
        dma->a_cycle_len = next_dma_cycle_len(value);
        if (value & 0x20) {
            /* A following byte is consumed but discarded (dma.vhd
               R1_BYTE_1); unlike Port B it does not set a prescaler. */
            next_dma_push(dma, NEXT_DMA_OP_IGNORE);
        }
        break;
    case NEXT_DMA_OP_B_TIMING:
        dma->b_cycle_len = next_dma_cycle_len(value);
        if (value & 0x20) {
            next_dma_push(dma, NEXT_DMA_OP_PRESCALER);
        }
        break;
    case NEXT_DMA_OP_PRESCALER:
        dma->prescaler = value;
        break;
    case NEXT_DMA_OP_READ_MASK:
        dma->read_mask = (uint8_t)(value & 0x7F);
        dma->read_reg = next_dma_first_read_reg(dma);
        break;
    case NEXT_DMA_OP_DDMA_BYTE:
        switch (dma->ddma_command) {
        case 0xD7: dma->ddma_high_a = value; break;
        case 0xDB: dma->ddma_high_b = value; break;
        case 0xDF:
            dma->ddma_flags = value & 0x3F;
            if ((value & NEXT_DDMA_LAYER2) != 0) {
                next_dma_push(dma, NEXT_DMA_OP_DDMA_X_LOW);
                next_dma_push(dma, NEXT_DMA_OP_DDMA_X_HIGH);
                next_dma_push(dma, NEXT_DMA_OP_DDMA_Y);
            }
            break;
        case 0xF3: dma->ddma_transparent = value; break;
        case 0xF7: dma->ddma_fill = value; break;
        }
        break;
    case NEXT_DMA_OP_DDMA_LOW:
        if (dma->ddma_command >= 0xE3 && dma->ddma_command <= 0xEF &&
            ((dma->ddma_command - 0xE3) & 3) == 0) {
            const unsigned idx = (dma->ddma_command - 0xE3) >> 2;
            dma->ddma_geometry[idx] =
                (uint16_t)((dma->ddma_geometry[idx] & 0xFF00u) | value);
        }
        break;
    case NEXT_DMA_OP_DDMA_HIGH:
        if (dma->ddma_command >= 0xE3 && dma->ddma_command <= 0xEF &&
            ((dma->ddma_command - 0xE3) & 3) == 0) {
            const unsigned idx = (dma->ddma_command - 0xE3) >> 2;
            dma->ddma_geometry[idx] =
                (uint16_t)((dma->ddma_geometry[idx] & 0xFFu) |
                           ((uint16_t)value << 8));
        }
        break;
    case NEXT_DMA_OP_DDMA_X_LOW:
        if (dma->ddma_command == 0xDF) {
            dma->ddma_x = (uint16_t)((dma->ddma_x & 0xFF00u) | value);
        }
        break;
    case NEXT_DMA_OP_DDMA_X_HIGH:
        if (dma->ddma_command == 0xDF) {
            dma->ddma_x = (uint16_t)((dma->ddma_x & 0xFFu) | ((uint16_t)(value & 1) << 8));
        }
        break;
    case NEXT_DMA_OP_DDMA_Y: {
        if (dma->ddma_command != 0xDF) {
            break;
        }
        const bool columns = (machine->nextregs[0x70] & 0x30) != 0;
        const uint8_t bank = machine->nextregs[(dma->ddma_flags & NEXT_DDMA_SHADOW) != 0
                                               ? 0x13 : 0x12] & 0x7F;
        const uint32_t address = 0x40000u + (uint32_t)bank * 0x4000u +
            (columns ? (uint32_t)dma->ddma_x * 256u + value
                     : (uint32_t)value * 256u + (uint8_t)dma->ddma_x);
        dma->port_b_start = (uint16_t)address;
        dma->ddma_high_b = (uint8_t)(address >> 16);
        dma->ddma_geometry[NEXT_DDMA_STRIDE_B] = 256;
        break;
    }
    default:
        break;
    }
}

static void next_dma_command(NextMachine *machine, NextDma *dma, uint8_t value) {
    switch (value) {
    case 0xC3:
        next_dma_clear_extension(dma);
        dma->pending_count = 0;
        dma->in_transfer = false;
        dma->active_burst = false;
        dma->hold_cpu = false;
        dma->remaining = 0;
        dma->end_of_block = false;
        dma->at_least_one = false;
        dma->a_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
        dma->b_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
        dma->prescaler = 0;
        dma->auto_restart = false;
        break;
    case 0xD7:
    case 0xDB:
    case 0xDF:
    case 0xF3:
    case 0xF7:
        if (!dma->z80_mode) {
            dma->ddma_command = value;
            next_dma_push(dma, NEXT_DMA_OP_DDMA_BYTE);
        }
        break;
    case 0xE3:
    case 0xE7:
    case 0xEB:
    case 0xEF:
        if (!dma->z80_mode) {
            dma->ddma_command = value;
            next_dma_push(dma, NEXT_DMA_OP_DDMA_LOW);
            next_dma_push(dma, NEXT_DMA_OP_DDMA_HIGH);
        }
        break;
    case 0xCF:
        next_dma_load_addresses(dma);
        dma->counter = next_dma_counter_init(dma);
        dma->end_of_block = false;
        if (dma->active_burst) {
            /* Live reload: the FSM continues against the new
               addresses and a fresh count (dma.vhd $CF handling). */
            dma->remaining = next_dma_block_bytes(dma);
        }
        break;
    case 0xD3:
        dma->counter = next_dma_counter_init(dma);
        dma->end_of_block = false;
        if (dma->active_burst) {
            dma->remaining = next_dma_block_bytes(dma);
        }
        break;
    case 0x87:
        next_dma_trigger(machine, dma);
        break;
    case 0xC7:
        /* Only the Port A timing byte resets (to 01); the prescaler is
           untouched (dma.vhd). */
        dma->a_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
        break;
    case 0xCB:
        dma->b_cycle_len = NEXT_DMA_RESET_CYCLE_LEN;
        break;
    case 0xBB:
        dma->pending_count = 0;
        next_dma_push(dma, NEXT_DMA_OP_READ_MASK);
        break;
    case 0xA7:
        dma->read_reg = next_dma_first_read_reg(dma);
        break;
    case 0xBF:
        dma->read_reg = 0;
        break;
    case 0x8B:
        dma->end_of_block = false;
        dma->at_least_one = false;
        break;
    case 0x83:
        dma->active_burst = false;
        dma->hold_cpu = false;
        dma->remaining = 0;
        dma->in_transfer = false;
        dma->at_least_one = false;
        break;
    default:
        break;
    }
}

static void next_dma_decode_base(NextMachine *machine, NextDma *dma, uint8_t value) {
    if ((value & 0x80) == 0) {
        if ((value & 0x03) != 0) {
            dma->a_to_b = (value & 0x04) != 0;
            dma->pending_count = 0;
            if (value & 0x08) {
                next_dma_push(dma, NEXT_DMA_OP_PORT_A_LOW);
            }
            if (value & 0x10) {
                next_dma_push(dma, NEXT_DMA_OP_PORT_A_HIGH);
            }
            if (value & 0x20) {
                next_dma_push(dma, NEXT_DMA_OP_BLOCK_LEN_LOW);
            }
            if (value & 0x40) {
                next_dma_push(dma, NEXT_DMA_OP_BLOCK_LEN_HIGH);
            }
        } else if ((value & 0x07) == 0x04) {
            dma->a_mode = next_dma_addr_mode(value);
            dma->a_is_io = (value & 0x08) != 0;
            if (value & 0x40) {
                dma->pending_count = 0;
                next_dma_push(dma, NEXT_DMA_OP_A_TIMING);
            }
        } else if ((value & 0x07) == 0x00) {
            dma->b_mode = next_dma_addr_mode(value);
            dma->b_is_io = (value & 0x08) != 0;
            if (value & 0x40) {
                dma->pending_count = 0;
                next_dma_push(dma, NEXT_DMA_OP_B_TIMING);
            }
        }
        return;
    }
    switch (value & 0x03) {
    case 0x00:
        dma->pending_count = 0;
        if (value & 0x08) {
            next_dma_push(dma, NEXT_DMA_OP_IGNORE);
        }
        if (value & 0x10) {
            next_dma_push(dma, NEXT_DMA_OP_IGNORE);
        }
        if (value & 0x40) {
            next_dma_trigger(machine, dma);
        }
        break;
    case 0x01: {
        unsigned bits = (value >> 5) & 0x03u;
        dma->mode = (bits == 0x02) ? NEXT_DMA_MODE_BURST : NEXT_DMA_MODE_CONTINUOUS;
        dma->pending_count = 0;
        if (value & 0x04) {
            next_dma_push(dma, NEXT_DMA_OP_PORT_B_LOW);
        }
        if (value & 0x08) {
            next_dma_push(dma, NEXT_DMA_OP_PORT_B_HIGH);
        }
        if (dma->pending_count == 0 && (value & 0x10)) {
            dma->wedged = true;
        }
        break;
    }
    case 0x02:
        /* R5 decodes only 10xx xx10 with bits 2:0 = 010 (dma.vhd);
           other 1xxxxxx10 values are not commands and are ignored. */
        if ((value & 0xC7) == 0x82) {
            dma->auto_restart = (value & 0x20) != 0;
        }
        break;
    default:
        next_dma_command(machine, dma, value);
        break;
    }
}

void next_dma_write_command(NextMachine *machine, uint8_t value) {
    NextDma *dma = &machine->dma;
    if (dma->wedged) {
        /* The write sequencer is stuck in a dead state (dma.vhd
           R4_BYTE_2): no command is decoded until a machine reset. */
        return;
    }
    if (dma->pending_count > 0) {
        uint8_t op = dma->pending[0];
        unsigned i;
        for (i = 1; i < dma->pending_count; ++i) {
            dma->pending[i - 1] = dma->pending[i];
        }
        dma->pending_count--;
        next_dma_apply_pending(machine, dma, op, value);
        return;
    }
    next_dma_decode_base(machine, dma, value);
}

static uint8_t next_dma_status_byte(const NextDma *dma) {
    uint8_t s = 0x1A;
    if (!dma->end_of_block) {
        s |= 0x20;
    }
    if (dma->at_least_one) {
        s |= 0x01;
    }
    return s;
}

static uint8_t next_dma_reg_value(const NextDma *dma, int reg) {
    switch (reg) {
    case 1:
        return (uint8_t)dma->counter;
    case 2:
        return (uint8_t)(dma->counter >> 8);
    case 3:
        return (uint8_t)dma->cur_a;
    case 4:
        return (uint8_t)(dma->cur_a >> 8);
    case 5:
        return (uint8_t)dma->cur_b;
    case 6:
        return (uint8_t)(dma->cur_b >> 8);
    default:
        return next_dma_status_byte(dma);
    }
}

uint8_t next_dma_read_command(NextMachine *machine) {
    NextDma *dma = &machine->dma;
    uint8_t v = next_dma_reg_value(dma, dma->read_reg);
    dma->read_reg = next_dma_next_read_reg(dma, dma->read_reg);
    return v;
}
