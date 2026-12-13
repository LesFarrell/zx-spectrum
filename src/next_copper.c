#include "next_copper.h"

static NextCopperInstruction next_copper_decode(uint16_t word)
{
    NextCopperInstruction inst;
    inst.op = NEXT_COPPER_OP_NOOP;
    inst.reg = 0;
    inst.value = 0;
    inst.y = 0;
    inst.x = 0;
    if ((word & 0x8000u) == 0)
    {
        const uint8_t reg = (uint8_t)((word >> 8) & 0x7F);
        const uint8_t value = (uint8_t)(word & 0xFF);
        if (word == 0)
        {
            return inst;
        }
        inst.op = NEXT_COPPER_OP_MOVE;
        inst.reg = reg;
        inst.value = value;
        return inst;
    }
    inst.op = NEXT_COPPER_OP_WAIT;
    inst.x = (uint8_t)((word >> 9) & 0x3F);
    inst.y = (uint16_t)(word & 0x01FF);
    return inst;
}

void next_copper_init(NextCopper *copper)
{
    if (copper == NULL) return;
    for (size_t i = 0; i < sizeof(*copper); ++i)
    {
        ((uint8_t *)copper)[i] = 0;
    }
    copper->stopped = true;
}

void next_copper_reset(NextCopper *copper)
{
    if (copper == NULL) return;
    copper->write_ptr = 0;
    copper->write_latch_msb = 0;
    copper->write_latch_valid = false;
    copper->mode = NEXT_COPPER_START_STOP;
    copper->restart_pending = false;
    copper->pc = 0;
    copper->stopped = true;
}

void next_copper_write_data16(NextCopper *copper, uint8_t value)
{
    if ((copper->write_ptr & 1) == 0)
    {
        /* First write: latch the MSB, commit nothing yet. */
        copper->write_latch_msb = value;
        copper->write_latch_valid = true;
    }
    else
    {
        const uint16_t word = (uint16_t)(copper->write_ptr >> 1);
        copper->program[word] = (uint16_t)(((uint16_t)copper->write_latch_msb << 8) | value);
        copper->write_latch_valid = false;
    }
    copper->write_ptr = (uint16_t)((copper->write_ptr + 1) & (NEXT_COPPER_RAM_BYTES - 1));
}

void next_copper_write_data(NextCopper *copper, uint8_t value)
{
    copper->write_latch_valid = false;
    const uint16_t word = (uint16_t)(copper->write_ptr >> 1);
    if ((copper->write_ptr & 1) == 0)
    {
        copper->program[word] = (uint16_t)((copper->program[word] & 0x00FF) |
                                           ((uint16_t)value << 8));
    }
    else
    {
        copper->program[word] = (uint16_t)((copper->program[word] & 0xFF00) |
                                           (uint16_t)value);
    }
    copper->write_ptr = (uint16_t)((copper->write_ptr + 1) & (NEXT_COPPER_RAM_BYTES - 1));
}

void next_copper_set_write_ptr_low(NextCopper *copper, uint8_t value)
{
    copper->write_latch_valid = false;
    copper->write_ptr = (uint16_t)((copper->write_ptr & 0x700) | value);
}

void next_copper_set_write_ptr_high_and_mode(NextCopper *copper, uint8_t value)
{
    copper->write_ptr = (uint16_t)((copper->write_ptr & 0xFF) |
                                   ((uint16_t)(value & 0x07) << 8));
    {
        const uint8_t new_mode = (uint8_t)((value >> 6) & 0x03);
        if (new_mode == NEXT_COPPER_START_STOP)
            copper->restart_pending = false;
        if (new_mode != copper->mode &&
            (new_mode == NEXT_COPPER_START_FROM_ZERO ||
             new_mode == NEXT_COPPER_START_ON_VBL))
        {
            copper->restart_pending = true;
        }
        copper->mode = new_mode;
        copper->stopped = new_mode == NEXT_COPPER_START_STOP;
    }
}

bool next_copper_idle(const NextCopper *copper)
{
    return copper->stopped && !copper->restart_pending;
}

NextCopperInstruction next_copper_step(
    NextCopper *copper, uint16_t scanline, uint16_t clock)
{
    if (copper->restart_pending ||
        (copper->mode == NEXT_COPPER_START_ON_VBL && scanline == 0 && clock == 0))
    {
        copper->pc = 0;
        copper->restart_pending = false;
        return (NextCopperInstruction){0};
    }
    if (copper->stopped)
        return (NextCopperInstruction){0};
    const NextCopperInstruction inst = next_copper_decode(copper->program[copper->pc]);
    if (inst.op != NEXT_COPPER_OP_WAIT ||
        (scanline == inst.y && clock >= (unsigned)inst.x * 32))
    {
        copper->pc = (uint16_t)((copper->pc + 1) % NEXT_COPPER_MAX_INSTRUCTIONS);
    }
    return inst;
}
