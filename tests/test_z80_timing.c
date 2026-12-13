#define CHIPS_IMPL
#include "chips/z80.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static unsigned run_instruction(const uint8_t *program, size_t size, z80_t *cpu)
{
    uint8_t memory[65536] = {0};
    uint64_t pins = z80_init(cpu);
    unsigned ticks = 0;
    bool armed = false;
    memcpy(memory, program, size);
    pins = z80_prefetch(cpu, 0);
    while (ticks < 100) {
        if ((pins & Z80_MREQ) != 0 && (pins & Z80_RD) != 0)
            Z80_SET_DATA(pins, memory[Z80_GET_ADDR(pins)]);
        pins = z80_tick(cpu, pins);
        ++ticks;
        if (!z80_opdone(cpu))
            armed = true;
        else if (armed)
            break;
    }
    CHECK(ticks < 100);
    /* z80_prefetch() has already issued the first M1/T1 cycle. */
    return ticks > 0 ? ticks - 1 : 0;
}

static void expect(const uint8_t *program, size_t size, unsigned expected)
{
    z80_t cpu;
    const unsigned actual = run_instruction(program, size, &cpu);
    if (actual != expected)
        fprintf(stderr, "timing mismatch opcode %02X: got %u expected %u\n", program[0], actual, expected);
    CHECK(actual == expected);
}

/* A maskable interrupt that arrives with IFF1 clear is not taken, but on
   real hardware it still ends a HALT: execution resumes at the instruction
   following HALT. Check that DI; HALT; INC A wakes and increments A. */
static void test_halt_wakes_when_interrupts_disabled(void)
{
    static const uint8_t program[] = { 0xF3, 0x76, 0x3C, 0xC3, 0x03, 0x00 };
    uint8_t memory[65536] = {0};
    z80_t cpu;
    uint64_t pins = z80_init(&cpu);
    cpu.a = 0;
    memcpy(memory, program, sizeof(program));
    pins = z80_prefetch(&cpu, 0);
    for (unsigned tick = 0; tick < 500; ++tick) {
        uint64_t input = pins;
        if (tick >= 100 && tick < 200)
            input |= Z80_INT;
        else
            input &= ~Z80_INT;
        if ((input & Z80_MREQ) != 0 && (input & Z80_RD) != 0)
            Z80_SET_DATA(input, memory[Z80_GET_ADDR(input)]);
        pins = z80_tick(&cpu, input);
    }
    CHECK(cpu.a == 1);
    CHECK((pins & Z80_HALT) == 0);
}

/* ZX Spectrum Next ED-prefixed instructions (z80n extensions): measured
   with the same ticks-1 method. Expected values from the Next Assembly
   Developer Guide timing tables. */
static unsigned run_z80n_instruction(const uint8_t *program, size_t size, z80_t *cpu,
                                     uint16_t hl, uint16_t bc, uint8_t a, uint8_t f)
{
    uint8_t memory[65536] = {0};
    uint64_t pins = z80_init(cpu);
    unsigned ticks = 0;
    bool armed = false;
    z80_set_z80n_enabled(cpu, true);
    memcpy(memory, program, size);
    memory[0x8000] = 0x42;
    cpu->hl = hl;
    cpu->bc = bc;
    cpu->a = a;
    cpu->f = f;
    pins = z80_prefetch(cpu, 0);
    while (ticks < 200) {
        if ((pins & Z80_MREQ) != 0 && (pins & Z80_RD) != 0)
            Z80_SET_DATA(pins, memory[Z80_GET_ADDR(pins)]);
        pins = z80_tick(cpu, pins);
        ++ticks;
        if (!z80_opdone(cpu))
            armed = true;
        else if (armed)
            break;
    }
    CHECK(ticks < 200);
    return ticks > 0 ? ticks - 1 : 0;
}

static void expect_z80n(const uint8_t *program, size_t size, unsigned expected,
                        uint16_t hl, uint16_t bc, uint8_t a)
{
    z80_t cpu;
    const unsigned actual = run_z80n_instruction(program, size, &cpu, hl, bc, a, 0);
    if (actual != expected)
        fprintf(stderr, "z80n timing mismatch opcode %02X %02X: got %u expected %u\n",
                program[0], program[1], actual, expected);
    CHECK(actual == expected);
}

static void test_z80n_timings(void)
{
    static const uint8_t pushnn[] = { 0xED, 0x8A, 0x34, 0x12 };
    static const uint8_t outinb[] = { 0xED, 0x90 };
    static const uint8_t nextregnn[] = { 0xED, 0x91, 0x12, 0x34 };
    static const uint8_t nextrega[] = { 0xED, 0x92, 0x12 };
    static const uint8_t jpc[] = { 0xED, 0x98 };
    static const uint8_t ldix[] = { 0xED, 0xA4 };
    static const uint8_t lddx[] = { 0xED, 0xAC };
    static const uint8_t ldws[] = { 0xED, 0xA5 };
    static const uint8_t ldirx[] = { 0xED, 0xB4 };
    static const uint8_t lddrx[] = { 0xED, 0xBC };
    static const uint8_t ldpix[] = { 0xED, 0xB7 };
    static const uint8_t add_hl_a[] = { 0xED, 0x31 };

    expect_z80n(pushnn, sizeof(pushnn), 23, 0x8000, 0, 0);
    expect_z80n(outinb, sizeof(outinb), 16, 0x8000, 0x1234, 0);
    expect_z80n(nextregnn, sizeof(nextregnn), 20, 0x8000, 0, 0);
    expect_z80n(nextrega, sizeof(nextrega), 17, 0x8000, 0, 0);
    expect_z80n(jpc, sizeof(jpc), 13, 0x8000, 0x1234, 0);
    expect_z80n(ldix, sizeof(ldix), 16, 0x8000, 0, 0x11);
    expect_z80n(ldix, sizeof(ldix), 16, 0x8000, 0, 0x42);
    expect_z80n(lddx, sizeof(lddx), 16, 0x8000, 0, 0x11);
    expect_z80n(ldws, sizeof(ldws), 14, 0x8000, 0, 0);
    expect_z80n(ldirx, sizeof(ldirx), 16, 0x8000, 1, 0x11);
    expect_z80n(ldirx, sizeof(ldirx), 21, 0x8000, 2, 0x11);
    expect_z80n(lddrx, sizeof(lddrx), 16, 0x8000, 1, 0x11);
    expect_z80n(lddrx, sizeof(lddrx), 21, 0x8000, 2, 0x11);
    expect_z80n(ldpix, sizeof(ldpix), 16, 0x8000, 1, 0x11);
    expect_z80n(ldpix, sizeof(ldpix), 21, 0x8000, 2, 0x11);

    /* ADD HL,A: the T80N core clears carry (other flags preserved). */
    {
        z80_t cpu;
        const unsigned actual = run_z80n_instruction(add_hl_a, sizeof(add_hl_a), &cpu,
                                                     0xFFFF, 0, 1, Z80_CF);
        CHECK(actual == 8);
        CHECK(cpu.hl == 0);
        CHECK((cpu.f & Z80_CF) == 0);
    }

    /* PIXELDN: T80N increments the packed Y field, so Y=255 wraps within
       the same screen third (5FE0h -> 4000h), unlike classic INC H. */
    {
        static const uint8_t pixeldn[] = { 0xED, 0x93 };
        static const struct { uint16_t hl, expected; } cases[] = {
            { 0x4000, 0x4100 }, { 0x43E0, 0x44E0 }, { 0x5FE0, 0x4000 },
            { 0x47E0, 0x4800 }, { 0x4838, 0x4938 },
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        {
            z80_t cpu;
            (void)run_z80n_instruction(pixeldn, sizeof(pixeldn), &cpu,
                                       cases[i].hl, 0, 0, 0);
            if (cpu.hl != cases[i].expected)
                fprintf(stderr, "PIXELDN %04X: got %04X expected %04X\n",
                        cases[i].hl, cpu.hl, cases[i].expected);
            CHECK(cpu.hl == cases[i].expected);
        }
    }
}

/* SCF/CCF Y/X: on NMOS Z80 the Q factor applies (copy from A after a
   flag writer, preserve-or-A otherwise, DD prefix resets Q). The
   Next's T80N has no Q: t80n.vhd always forms Y/X from A alone. */
static void test_scf_ccf_q_factor(void)
{
    static const uint8_t preserved[] = { 0x3E, 0x28, 0xB7, 0x3E, 0x00, 0x37, 0x76 };
    static const uint8_t modified[] = { 0x3E, 0x28, 0xB7, 0x37, 0x76 };
    static const uint8_t ccf_preserved[] = { 0xAF, 0x3E, 0x00, 0x3F, 0x76 };
    static const uint8_t ccf_or_a[] = { 0xAF, 0x3E, 0x28, 0x3F, 0x76 };
    static const uint8_t dd_scf[] = { 0x3E, 0x28, 0xB7, 0x3E, 0x00, 0xDD, 0x37, 0x76 };
    /* OUTINB and ADD HL,nn touch no flags in T80N, so SCF after them takes
       the preserve path (F|A), not copy-from-A (value 0x05). */
    static const uint8_t outinb_scf[] = { 0x3E, 0x28, 0xB7, 0x3E, 0x00, 0xED, 0x90, 0x37, 0x76 };
    static const uint8_t addhl_nn_scf[] = { 0x3E, 0x28, 0xB7, 0x3E, 0x00, 0xED, 0x34, 0x00, 0x00, 0x37, 0x76 };
    static const struct { const uint8_t *program; size_t size; uint8_t expected; uint8_t expected_next; } cases[] = {
        { preserved, sizeof(preserved), 0x2D, 0x05 },
        { modified, sizeof(modified), 0x2D, 0x2D },
        { ccf_preserved, sizeof(ccf_preserved), 0x45, 0x45 },
        { ccf_or_a, sizeof(ccf_or_a), 0x6D, 0x6D },
        { dd_scf, sizeof(dd_scf), 0x2D, 0x05 },
        { outinb_scf, sizeof(outinb_scf), 0x2D, 0x05 },
        { addhl_nn_scf, sizeof(addhl_nn_scf), 0x2D, 0x05 },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        for (int next_mode = 0; next_mode <= 1; ++next_mode)
        {
            const uint8_t expected = next_mode ? cases[i].expected_next : cases[i].expected;
            uint8_t memory[65536] = {0};
            z80_t cpu;
            uint64_t pins = z80_init(&cpu);
            z80_set_z80n_enabled(&cpu, next_mode != 0);
            memcpy(memory, cases[i].program, cases[i].size);
            pins = z80_prefetch(&cpu, 0);
            for (unsigned tick = 0; tick < 300; ++tick) {
                if ((pins & Z80_MREQ) != 0 && (pins & Z80_RD) != 0)
                    Z80_SET_DATA(pins, memory[Z80_GET_ADDR(pins)]);
                pins = z80_tick(&cpu, pins);
            }
            if (cpu.f != expected)
                fprintf(stderr, "SCF case %zu (%s): got F=%02X expected %02X\n",
                        i, next_mode ? "next" : "classic", cpu.f, expected);
            CHECK(cpu.f == expected);
        }
    }
}

int main(void)
{
    static const uint8_t nop[] = { 0x00 };
    static const uint8_t ld_bc[] = { 0x01, 0x34, 0x12 };
    static const uint8_t ld_mem_a[] = { 0x32, 0x00, 0x80 };
    static const uint8_t ld_a_mem[] = { 0x3A, 0x00, 0x80 };
    static const uint8_t jr[] = { 0x18, 0x00 };
    static const uint8_t jp[] = { 0xC3, 0x00, 0x00 };
    static const uint8_t call[] = { 0xCD, 0x00, 0x00 };
    static const uint8_t ret[] = { 0xC9 };
    static const uint8_t cb_reg[] = { 0xCB, 0x00 };
    static const uint8_t cb_mem[] = { 0xCB, 0x46 };
    static const uint8_t ed_ldi[] = { 0xED, 0xA0 };
    static const uint8_t dd_ld[] = { 0xDD, 0x21, 0x34, 0x12 };
    static const uint8_t dd_mem[] = { 0xDD, 0x36, 0x01, 0x7F };

    expect(nop, sizeof(nop), 4);
    expect(ld_bc, sizeof(ld_bc), 10);
    expect(ld_mem_a, sizeof(ld_mem_a), 13);
    expect(ld_a_mem, sizeof(ld_a_mem), 13);
    expect(jr, sizeof(jr), 12);
    expect(jp, sizeof(jp), 10);
    expect(call, sizeof(call), 17);
    expect(ret, sizeof(ret), 10);
    expect(cb_reg, sizeof(cb_reg), 8);
    expect(cb_mem, sizeof(cb_mem), 12);
    expect(ed_ldi, sizeof(ed_ldi), 16);
    expect(dd_ld, sizeof(dd_ld), 14);
    expect(dd_mem, sizeof(dd_mem), 19);
    test_halt_wakes_when_interrupts_disabled();
    test_z80n_timings();
    test_scf_ccf_q_factor();

    if (failures != 0) {
        fprintf(stderr, "%d Z80 timing checks failed.\n", failures);
        return 1;
    }
    puts("All Z80 timing checks passed.");
    return 0;
}
