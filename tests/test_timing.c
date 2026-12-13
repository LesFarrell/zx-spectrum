#define CHIPS_IMPL
#include "chips/chips_common.h"
#include "chips/z80.h"
#include "chips/beeper.h"
#include "chips/ay38910.h"
#include "chips/sp0256.h"
#include "chips/mem.h"
#include "chips/kbd.h"
#include "chips/clk.h"
#include "systems/zx.h"

#include <stdio.h>
#include <math.h>
#include <string.h>

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

typedef struct AudioCapture {
    unsigned callbacks;
    unsigned samples;
    float first;
    float last;
    bool changed;
    bool finite;
} AudioCapture;

static void capture_audio(const float *samples, int num_samples, void *user_data)
{
    AudioCapture *capture = (AudioCapture *)user_data;
    for (int i = 0; i < num_samples; ++i) {
        if (capture->samples == 0)
            capture->first = samples[i];
        if (!isfinite(samples[i]))
            capture->finite = false;
        if (capture->samples > 0 && samples[i] != capture->last)
            capture->changed = true;
        capture->last = samples[i];
        ++capture->samples;
    }
    ++capture->callbacks;
}

static uint8_t test_ay_port_in(int port_id, void *user_data)
{
    (void)port_id;
    (void)user_data;
    return 0x5A;
}

static uint8_t test_ay_port_out_last;
static unsigned test_ay_port_out_calls;

static void test_ay_port_out(int port_id, uint8_t data, void *user_data)
{
    (void)port_id;
    (void)user_data;
    test_ay_port_out_last = data;
    ++test_ay_port_out_calls;
}

static void test_audio_waveforms(void)
{
    uint8_t rom[0x4000] = {0};
    AudioCapture capture = {0, 0, 0.0f, 0.0f, false, true};
    zx_t machine;
    zx_desc_t desc;

    memset(&desc, 0, sizeof(desc));
    desc.type = ZX_TYPE_128;
    desc.audio.callback.func = capture_audio;
    desc.audio.callback.user_data = &capture;
    desc.audio.num_samples = 8;
    desc.audio.sample_rate = 44100;
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
    desc.roms.zx128_0 = (chips_range_t){ rom, sizeof(rom) };
    desc.roms.zx128_1 = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);

    beeper_set(&machine.beeper, true);
    zx_exec_ticks(&machine, 3000);
    beeper_set(&machine.beeper, false);
    zx_exec_ticks(&machine, 3000);

    CHECK(capture.callbacks >= 2);
    CHECK(capture.samples == capture.callbacks * 8);
    CHECK(capture.finite);
    CHECK(capture.changed);
    CHECK(capture.first != capture.last);
    zx_discard(&machine);
}

static void test_specdrum_dac(void)
{
    uint8_t rom[0x4000] = {0x3E, 0xC0, 0xD3, 0xDF, 0x76};
    AudioCapture capture = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    desc.audio.callback.func = capture_audio;
    desc.audio.callback.user_data = &capture;
    desc.audio.num_samples = 1;
    desc.expansion.specdrum = true;
    desc.roms.zx48k = (chips_range_t){rom, sizeof(rom)};
    zx_init(&machine, &desc);
    zx_exec_ticks(&machine, 400);
    CHECK(machine.specdrum_value == 0x40 && fabsf(capture.last - 0.1f) < 0.001f);
    zx_reset(&machine);
    machine.rom[0][1] = 0x80;
    capture = (AudioCapture){0};
    zx_exec_ticks(&machine, 400);
    CHECK(machine.specdrum_value == 0 && capture.samples > 0 && capture.last == 0.0f);
    zx_discard(&machine);
}

static void test_contention_timing(void)
{
    static const zx_type_t types[] = {
        ZX_TYPE_48K, ZX_TYPE_128, ZX_TYPE_PLUS2A, ZX_TYPE_PLUS3
    };
    static const uint32_t starts[] = { 14335u, 14361u, 14361u, 14361u };
    static const uint8_t patterns[][8] = {
        { 6, 5, 4, 3, 2, 1, 0, 0 },
        { 6, 5, 4, 3, 2, 1, 0, 0 },
        { 1, 0, 7, 6, 5, 4, 3, 2 },
        { 1, 0, 7, 6, 5, 4, 3, 2 },
    };

    /* One shared machine object: two zx_t locals in this frame would
       overflow the default 1 MB stack. */
    zx_t machine;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        memset(&machine, 0, sizeof(machine));
        machine.type = types[i];

        CHECK(_zx_contention_delay_at(&machine, starts[i] - 1u) == 0);
        for (unsigned phase = 0; phase < 8; ++phase)
            CHECK(_zx_contention_delay_at(&machine, starts[i] + phase) == patterns[i][phase]);
        CHECK(_zx_contention_delay_at(&machine, starts[i] + 128u) == 0);
        CHECK(_zx_contention_delay_at(&machine, starts[i] + 192u *
            (types[i] == ZX_TYPE_48K ? 224u : 228u)) == 0);
    }

    /* EARLY is the baseline phase on Ferranti machines and has no
       effect on the gate array; LATE shifts Ferranti by +1 only. */
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        const bool gate_array = types[i] == ZX_TYPE_PLUS2A || types[i] == ZX_TYPE_PLUS3;
        memset(&machine, 0, sizeof(machine));
        machine.type = types[i];

        machine.ula_timing = ZX_ULA_TIMING_EARLY;
        CHECK(_zx_contention_delay_at(&machine, starts[i] - 1u) == 0);
        for (unsigned phase = 0; phase < 8; ++phase)
            CHECK(_zx_contention_delay_at(&machine, starts[i] + phase) == patterns[i][phase]);

        machine.ula_timing = ZX_ULA_TIMING_LATE;
        if (gate_array) {
            CHECK(_zx_contention_delay_at(&machine, starts[i] - 1u) == 0);
            for (unsigned phase = 0; phase < 8; ++phase)
                CHECK(_zx_contention_delay_at(&machine, starts[i] + phase) == patterns[i][phase]);
        }
        else {
            CHECK(_zx_contention_delay_at(&machine, starts[i]) == 0);
            for (unsigned phase = 0; phase < 8; ++phase)
                CHECK(_zx_contention_delay_at(&machine, starts[i] + 1u + phase) == patterns[i][phase]);
        }
    }
}

/* Currah uSpeech: any access to 0038h toggles the 2 KB BIOS ROM at
   0000h-07FFh; the allophone register mirrors across 1000h-1FFFh with
   LRQ (busy) in bit 0, and 3000h/3001h select the intonation pitch. */
static void test_uspeech(void)
{
    static const uint8_t program[] = {
        0x3A, 0x38, 0x00, /* LD A,(0038h) - toggle uSpeech ROM on */
        0x3A, 0x39, 0x00, /* LD A,(0039h) */
        0x32, 0x00, 0x90, /* LD (9000h),A */
        0x3E, 0x18,       /* LD A,18h (/AA/) */
        0x32, 0x00, 0x10, /* LD (1000h),A */
        0x3A, 0x00, 0x10, /* LD A,(1000h) */
        0x32, 0x01, 0x90, /* LD (9001h),A */
        0x3E, 0x00,       /* LD A,0 */
        0x32, 0x01, 0x30, /* LD (3001h),A - high intonation */
        0x3A, 0x38, 0x00, /* LD A,(0038h) - toggle ROM off */
        0x3A, 0x39, 0x00, /* LD A,(0039h) */
        0x32, 0x02, 0x90, /* LD (9002h),A */
        0x76,             /* HALT */
        0x18, 0xFE        /* JR $ */
    };
    uint8_t rom[0x4000] = {0};
    uint8_t uspeech_rom[0x800] = {0};
    AudioCapture capture = {0, 0, 0.0f, 0.0f, false, true};
    zx_t machine;
    zx_desc_t desc = {0};

    uspeech_rom[0x39] = 0xF1; /* POP AF in the real BIOS, vs 00h here in the Spectrum ROM */
    desc.type = ZX_TYPE_48K;
    desc.audio.callback.func = capture_audio;
    desc.audio.callback.user_data = &capture;
    desc.audio.num_samples = 8;
    desc.audio.sample_rate = 44100;
    desc.expansion.uspeech_enabled = true;
    desc.expansion.uspeech_rom = (chips_range_t){ uspeech_rom, sizeof(uspeech_rom) };
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);
    /* Run the programme from RAM: paging the uSpeech ROM in replaces
       0000h-07FFh, which is exactly where zx_init leaves the CPU. */
    memcpy(machine.ram[0] + 0x4000, program, sizeof(program));
    machine.pins = z80_prefetch(&machine.cpu, 0x8000);
    zx_exec_ticks(&machine, 400000);

    CHECK(machine.ram[0][0x5000] == 0xF1);      /* 9000h: uSpeech ROM byte while paged in */
    CHECK((machine.ram[0][0x5001] & 1) == 1);   /* 9001h: LRQ busy right after /AA/ load */
    CHECK(machine.ram[0][0x5002] == 0);         /* 9002h: Spectrum ROM byte after toggle out */
    CHECK(!machine.uspeech_paged);
    CHECK(capture.samples > 0);
    CHECK(capture.changed);                     /* speech reached the audio callback */
    zx_discard(&machine);
}

/* Sound-chip regressions: the beeper sample is the 128-tick moving
   average of the 1-bit level (a held beeper settles at full level and a
   toggled beeper keeps its tone amplitude), writing the AY envelope
   shape restarts at its first level immediately, envelope period 0 runs
   at twice the period-1 rate, large envelope periods still step (the
   step counter must not wrap at 16 bits), and a period-1 tone averages
   to a steady level instead of aliasing at the host sample rate. */
static void test_sound_chips(void)
{
    {
        beeper_t beeper;
        beeper_init(&beeper, &(beeper_desc_t){ .tick_hz = 3500000, .sound_hz = 44100,
                                               .base_volume = 0.35f });
        beeper_set(&beeper, true);
        float tail = 0.0f;
        for (int i = 0; i < 200000; ++i)
        {
            if (beeper_tick(&beeper))
                tail = beeper.sample;
        }
        CHECK(fabsf(tail - 0.35f) < 0.02f);

        /* A 440 Hz square wave must survive: about half the samples sit
           near full level (a level-minus-average output would leave
           only brief spikes at the transitions). */
        beeper_reset(&beeper);
        unsigned samples = 0, loud = 0;
        for (int i = 0; i < 700000; ++i)
        {
            beeper_set(&beeper, ((i / 3977) & 1) == 0);
            if (beeper_tick(&beeper))
            {
                ++samples;
                if (beeper.sample > 0.25f)
                    ++loud;
            }
        }
        CHECK(samples > 8000);
        CHECK(loud * 10 > samples * 3);
    }
    {
        ay38910_t ay;
        ay38910_init(&ay, &(ay38910_desc_t){ .type = AY38910_TYPE_8912,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f });
        ay38910_set_register(&ay, 11, 0);
        ay38910_set_register(&ay, 12, 0);
        ay38910_set_register(&ay, 13, 0x00); /* decay, hold at 0 */
        for (int i = 0; i < 200000; ++i)
            (void)ay38910_tick(&ay);
        CHECK(ay.env.shape_state == 0);
        ay38910_set_register(&ay, 11, 0xFF);
        ay38910_set_register(&ay, 12, 0xFF);
        ay38910_set_register(&ay, 13, 0x09); /* decay loop: first level 15 */
        CHECK(ay.env.shape_state == 15);

        /* Period 0xFFFF steps after 65535*16 ticks (a 16-bit counter
           would wrap and never reach the threshold). */
        ay38910_set_register(&ay, 13, 0x09);
        for (int i = 0; i < 1100000; ++i)
            (void)ay38910_tick(&ay);
        CHECK(ay.env.shape_state == 14);

        /* Period 0 steps twice as often as period 1. */
        ay38910_set_register(&ay, 13, 0x08);
        ay38910_set_register(&ay, 11, 1);
        ay38910_set_register(&ay, 12, 0);
        for (int i = 0; i < 1600; ++i)
            (void)ay38910_tick(&ay);
        const unsigned steps_period1 = ay.env.shape_counter;
        ay38910_set_register(&ay, 13, 0x08);
        ay38910_set_register(&ay, 11, 0);
        ay38910_set_register(&ay, 12, 0);
        for (int i = 0; i < 1600; ++i)
            (void)ay38910_tick(&ay);
        CHECK(ay.env.shape_counter >= steps_period1 * 2 - 1 &&
              ay.env.shape_counter <= steps_period1 * 2 + 1);

        /* Period-1 tone: averaged output is steady after DC settle. */
        ay38910_set_register(&ay, 0, 1);
        ay38910_set_register(&ay, 1, 0);
        ay38910_set_register(&ay, 7, 0x3E); /* tone A only */
        ay38910_set_register(&ay, 8, 15);
        double sum = 0.0;
        unsigned count = 0;
        for (int i = 0; i < 300000; ++i)
        {
            if (ay38910_tick(&ay) && i > 100000)
            {
                sum += ay.sample;
                ++count;
            }
        }
        CHECK(count > 1000);
        CHECK(fabs(sum / (double)count) < 0.02);
    }

    /* YM2149 envelope (MAME model): step counts down 31..0, alternate
       shapes sweep straight back up 0..31, hold shapes stay constant. */
    {
        ay38910_t ym;
        ay38910_init(&ym, &(ay38910_desc_t){ .type = AY38910_TYPE_YM2149,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f });
        ay38910_set_register(&ym, 11, 1);
        ay38910_set_register(&ym, 12, 0); /* envelope period 1 */
        ay38910_set_register(&ym, 13, 0x0A); /* decay / attack alternate */
        unsigned alternate[64];
        for (unsigned step = 0; step < 64; ++step)
        {
            alternate[step] = ym.env.shape_state;
            for (int i = 0; i < 8; ++i)
                (void)ay38910_tick(&ym);
        }
        for (unsigned step = 0; step < 64; ++step)
            CHECK(alternate[step] == (step < 32 ? 31 - step : step - 32));

        ay38910_set_register(&ym, 13, 0x0B); /* decay, hold at top */
        unsigned hold_top[40];
        for (unsigned step = 0; step < 40; ++step)
        {
            hold_top[step] = ym.env.shape_state;
            for (int i = 0; i < 8; ++i)
                (void)ay38910_tick(&ym);
        }
        for (unsigned step = 32; step < 40; ++step)
            CHECK(hold_top[step] == 31);

        ay38910_set_register(&ym, 13, 0x09); /* decay, hold at zero */
        unsigned hold_zero[40];
        for (unsigned step = 0; step < 40; ++step)
        {
            hold_zero[step] = ym.env.shape_state;
            for (int i = 0; i < 8; ++i)
                (void)ay38910_tick(&ym);
        }
        for (unsigned step = 0; step < 40; ++step)
            CHECK(hold_zero[step] == (step < 32 ? 31u - step : 0u));

        /* YM envelope period 0 steps at the period-1 rate (8 ticks),
           matching MAME's executable model and the FPGA ena_div
           cadence, unlike the AY half-rate rule. */
        ay38910_set_register(&ym, 11, 0);
        ay38910_set_register(&ym, 12, 0);
        ay38910_set_register(&ym, 13, 0x08); /* decay loop */
        for (int i = 0; i < 80; ++i)
            (void)ay38910_tick(&ym);
        const unsigned ym_period0_counter = ym.env.shape_counter;
        ay38910_set_register(&ym, 11, 1);
        ay38910_set_register(&ym, 12, 0);
        ay38910_set_register(&ym, 13, 0x08);
        for (int i = 0; i < 80; ++i)
            (void)ay38910_tick(&ym);
        CHECK(ym_period0_counter == ym.env.shape_counter);
        CHECK(ym.env.shape_counter == 21);
    }

    /* Noise prescaler: the LFSR first shifts at the second period
       expiry after reset (MAME/ayumi), not the first. */
    {
        ay38910_t ay;
        ay38910_init(&ay, &(ay38910_desc_t){ .type = AY38910_TYPE_8912,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f });
        ay38910_set_register(&ay, 6, 1); /* noise period 1 */
        for (int i = 0; i < 8; ++i)
            (void)ay38910_tick(&ay);
        CHECK(ay.noise.rng == 1);
        for (int i = 0; i < 8; ++i)
            (void)ay38910_tick(&ay);
        CHECK(ay.noise.rng == 0x10000);
    }

    /* Register readback masking and invalid-latch behaviour: AY types
       mask unused bits, YM2149 returns the full stored byte; a latch
       above 15 reads back high-impedance (0xFF). */
    {
        ay38910_t ym;
        ay38910_t ay;
        uint64_t pins;
        ay38910_init(&ym, &(ay38910_desc_t){ .type = AY38910_TYPE_YM2149,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f });
        ay38910_set_register(&ym, 0, 0xFF);
        ay38910_set_register(&ym, 1, 0xFF);
        ay38910_set_addr_latch(&ym, 1);
        pins = ay38910_iorq(&ym, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == 0xFF);
        CHECK(ym.tone[0].period == 0xFFF); /* functional coarse mask */
        ay38910_set_addr_latch(&ym, 0x10);
        pins = ay38910_iorq(&ym, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == 0xFF);

        ay38910_init(&ay, &(ay38910_desc_t){ .type = AY38910_TYPE_8912,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f });
        ay38910_set_register(&ay, 1, 0xFF);
        ay38910_set_addr_latch(&ay, 1);
        pins = ay38910_iorq(&ay, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == 0x0F);

        /* IO port A readback (Fuse ay.c / ym2149.vhd): input mode returns
           the pin value; output mode returns latch AND pin value, and
           reads never overwrite the latch. */
        test_ay_port_out_calls = 0;
        test_ay_port_out_last = 0;
        ay38910_init(&ay, &(ay38910_desc_t){ .type = AY38910_TYPE_8912,
                                             .tick_hz = 1750000, .sound_hz = 44100,
                                             .magnitude = 0.5f,
                                             .in_cb = test_ay_port_in,
                                             .out_cb = test_ay_port_out });
        ay38910_set_register(&ay, 7, 0x40); /* port A output */
        test_ay_port_out_calls = 0; /* ignore direction-change notify */
        ay38910_set_register(&ay, 14, 0x11);
        CHECK(test_ay_port_out_calls == 1 && test_ay_port_out_last == 0x11);
        ay38910_set_addr_latch(&ay, 14);
        pins = ay38910_iorq(&ay, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == (0x11 & 0x5A));
        ay38910_set_register(&ay, 7, 0x00); /* port A input */
        pins = ay38910_iorq(&ay, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == 0x5A);
        ay38910_set_register(&ay, 7, 0x40); /* output again: latch intact */
        pins = ay38910_iorq(&ay, AY38910_BC1);
        CHECK(AY38910_GET_DATA(pins) == (0x11 & 0x5A));
    }
}

/* The classic mix removes the beeper's DC (AC-coupled speaker); a held
   or low-frequency beeper must average to ~0 with symmetric peaks. */
typedef struct DcCapture {
    double sum;
    unsigned samples;
    float max;
    float min;
} DcCapture;

static void capture_dc(const float *samples, int num_samples, void *user_data)
{
    DcCapture *capture = (DcCapture *)user_data;
    for (int i = 0; i < num_samples; ++i)
    {
        capture->sum += samples[i];
        if (samples[i] > capture->max) capture->max = samples[i];
        if (samples[i] < capture->min) capture->min = samples[i];
        ++capture->samples;
    }
}

static void test_classic_beeper_dc(void)
{
    uint8_t rom[0x4000] = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    DcCapture capture = {0};
    desc.type = ZX_TYPE_128;
    desc.audio.callback.func = capture_dc;
    desc.audio.callback.user_data = &capture;
    desc.audio.num_samples = 8;
    desc.audio.sample_rate = 44100;
    desc.roms.zx128_0 = (chips_range_t){ rom, sizeof(rom) };
    desc.roms.zx128_1 = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);

    beeper_set(&machine.beeper, true);
    zx_exec_ticks(&machine, 200000); /* settle the DC follower */
    memset(&capture, 0, sizeof(capture));
    zx_exec_ticks(&machine, 100000); /* still held on: steady-state DC */
    CHECK(capture.samples > 1000);
    CHECK(fabs(capture.sum / (double)capture.samples) < 0.005);

    /* Warm up the follower on the 440 Hz square, then measure. */
    for (unsigned tick = 0; tick < 200000u; tick += 3977u)
    {
        beeper_set(&machine.beeper, ((tick / 3977u) & 1u) == 0);
        zx_exec_ticks(&machine, 3977);
    }
    memset(&capture, 0, sizeof(capture));
    for (unsigned tick = 0; tick < 700000u; tick += 3977u)
    {
        beeper_set(&machine.beeper, ((tick / 3977u) & 1u) == 0);
        zx_exec_ticks(&machine, 3977);
    }
    CHECK(capture.samples > 8000);
    CHECK(fabs(capture.sum / (double)capture.samples) < 0.005);
    CHECK(capture.max > 0.1f && capture.min < -0.1f);
    zx_discard(&machine);
}

/* Fuller Box: register port $3F is readable, data port $5F is
   write-only, and the AY runs at its own 1.63819 MHz clock. */
static void test_fuller_ay(void)
{
    static const uint8_t port_program[] = {
        0x3E, 0x08,       /* LD A,08 */
        0xD3, 0x3F,       /* OUT (3Fh),A - latch reg 8 */
        0x3E, 0x0F,       /* LD A,0Fh */
        0xD3, 0x5F,       /* OUT (5Fh),A - write volume 15 */
        0xDB, 0x3F,       /* IN A,(3Fh) */
        0x32, 0x00, 0x90, /* LD (9000h),A */
        0xDB, 0x5F,       /* IN A,(5Fh) */
        0x32, 0x01, 0x90, /* LD (9001h),A */
        0x76              /* HALT */
    };
    uint8_t rom[0x4000] = {0};
    uint8_t fuller_read = 0, fuller_data = 0, plain_read = 0, plain_data = 0;
    for (int run = 0; run < 2; ++run)
    {
        zx_t machine;
        zx_desc_t desc = {0};
        desc.type = ZX_TYPE_48K;
        desc.expansion.fuller_audio = run == 0;
        desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
        zx_init(&machine, &desc);
        memcpy(machine.ram[1], port_program, sizeof(port_program));
        machine.pins = z80_prefetch(&machine.cpu, 0x8000);
        zx_exec_ticks(&machine, 40000);
        if (run == 0)
        {
            fuller_read = machine.ram[1][0x1000];
            fuller_data = machine.ram[1][0x1001];
            /* 350000 CPU ticks at 1.63819/3.5 MHz => ~163819 AY ticks. */
            zx_exec_ticks(&machine, 310000);
            CHECK(machine.ay.tick >= 163818u && machine.ay.tick <= 163822u);
        }
        else
        {
            plain_read = machine.ram[1][0x1000];
            plain_data = machine.ram[1][0x1001];
        }
        zx_discard(&machine);
    }
    CHECK(fuller_read == 15);
    CHECK(plain_read != 15);
    CHECK(fuller_data == plain_data); /* $5F read floats either way */
}

/* AY $BFFD read: register on +2A/+3 (gate array), floating bus on
   128/+2. $FFFD reads the register on both. */
static void test_ay_bffd_read(void)
{
    static const uint8_t program[] = {
        0x3E, 0x08, 0x01, 0xFD, 0xFF, 0xED, 0x79, /* latch reg 8 via FFFDh */
        0x3E, 0x0F, 0x01, 0xFD, 0xBF, 0xED, 0x79, /* write 15 via BFFDh */
        0x01, 0xFD, 0xFF, 0xED, 0x78, 0x32, 0x00, 0x90, /* IN FFFDh -> 9000h */
        0x01, 0xFD, 0xBF, 0xED, 0x78, 0x32, 0x01, 0x90, /* IN BFFDh -> 9001h */
        0x76
    };
    uint8_t rom[0x4000] = {0};
    for (int run = 0; run < 2; ++run)
    {
        zx_t machine;
        zx_desc_t desc = {0};
        desc.type = run == 0 ? ZX_TYPE_128 : ZX_TYPE_PLUS3;
        desc.roms.zx128_0 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zx128_1 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_0 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_1 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_2 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_3 = (chips_range_t){ rom, sizeof(rom) };
        zx_init(&machine, &desc);
        memcpy(machine.ram[2], program, sizeof(program));
        machine.pins = z80_prefetch(&machine.cpu, 0x8000);
        zx_exec_ticks(&machine, 40000);
        CHECK(machine.ram[2][0x1000] == 15);
        if (run == 0)
        {
            CHECK(machine.ram[2][0x1001] != 15);
        }
        else
        {
            CHECK(machine.ram[2][0x1001] == 15);
        }
        zx_discard(&machine);
    }
}

/* Classic 128K AY port A strapping (Fuse ay.c): input mode reads 0xBF
   (RS232 DTR held low), output mode reads latch & 0xBF. Reads via
   $FFFD, which returns the selected register on the 128. */
static void test_classic_ay_port_a(void)
{
    static const uint8_t program[] = {
        0x3E, 0x0E, 0x01, 0xFD, 0xFF, 0xED, 0x79, /* select reg 14 */
        0xED, 0x78, 0x32, 0x00, 0x90,             /* IN FFFDh -> 9000h: BF */
        0x06, 0xBF, 0x3E, 0x00, 0xED, 0x79,       /* write reg14 = 00 */
        0x01, 0xFD, 0xFF, 0xED, 0x78, 0x32, 0x01, 0x90, /* -> 9001h: BF */
        0x3E, 0x07, 0x01, 0xFD, 0xFF, 0xED, 0x79, /* select reg 7 */
        0x06, 0xBF, 0x3E, 0x40, 0xED, 0x79,       /* reg7 = 40h: port A out */
        0x3E, 0x0E, 0x01, 0xFD, 0xFF, 0xED, 0x79, /* select reg 14 */
        0x06, 0xBF, 0x3E, 0xFF, 0xED, 0x79,       /* write reg14 = FFh */
        0x01, 0xFD, 0xFF, 0xED, 0x78, 0x32, 0x02, 0x90, /* -> 9002h: BF */
        0x06, 0xBF, 0x3E, 0x0F, 0xED, 0x79,       /* write reg14 = 0Fh */
        0x01, 0xFD, 0xFF, 0xED, 0x78, 0x32, 0x03, 0x90, /* -> 9003h: 0Fh */
        0x76
    };
    uint8_t rom[0x4000] = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    desc.type = ZX_TYPE_128;
    desc.roms.zx128_0 = (chips_range_t){rom, sizeof(rom)};
    desc.roms.zx128_1 = (chips_range_t){rom, sizeof(rom)};
    zx_init(&machine, &desc);
    memcpy(machine.ram[2], program, sizeof(program));
    machine.pins = z80_prefetch(&machine.cpu, 0x8000);
    zx_exec_ticks(&machine, 60000);
    CHECK(machine.ram[2][0x1000] == 0xBF);
    CHECK(machine.ram[2][0x1001] == 0xBF);
    CHECK(machine.ram[2][0x1002] == 0xBF);
    CHECK(machine.ram[2][0x1003] == 0x0F);
    zx_discard(&machine);
}

/* uSpeech address space while paged: ROM mirrored at 0800h, Spectrum
   ROM fully disabled at 1000h-3FFFh (busy at 1000h, FF elsewhere). */
static void test_uspeech_mirror(void)
{
    static const uint8_t program[] = {
        0x3A, 0x38, 0x00, /* LD A,(0038h) - page uSpeech in */
        0x3A, 0x00, 0x00, 0x32, 0x00, 0x90,
        0x3A, 0x00, 0x08, 0x32, 0x01, 0x90,
        0x3A, 0x00, 0x20, 0x32, 0x02, 0x90,
        0x3A, 0x00, 0x30, 0x32, 0x03, 0x90,
        0x76
    };
    uint8_t rom[0x4000];
    uint8_t uspeech_rom[0x800] = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    memset(rom, 0x11, sizeof(rom));
    uspeech_rom[0] = 0x5A;
    desc.type = ZX_TYPE_48K;
    desc.expansion.uspeech_enabled = true;
    desc.expansion.uspeech_rom = (chips_range_t){ uspeech_rom, sizeof(uspeech_rom) };
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);
    memcpy(machine.ram[1], program, sizeof(program));
    machine.pins = z80_prefetch(&machine.cpu, 0x8000);
    zx_exec_ticks(&machine, 400000);
    CHECK(machine.ram[1][0x1000] == 0x5A);
    CHECK(machine.ram[1][0x1001] == 0x5A); /* mirror, not Spectrum ROM 11h */
    CHECK(machine.ram[1][0x1002] == 0xFF);
    CHECK(machine.ram[1][0x1003] == 0xFF);
    zx_discard(&machine);
}

/* Unpaging uSpeech must restore other paged overlays (PlusD here). */
static void test_uspeech_unpage_overlays(void)
{
    uint8_t rom[0x4000] = {0};
    uint8_t plusd_rom[0x2000] = {0};
    uint8_t plusd_ram[0x2000] = {0};
    uint8_t uspeech_rom[0x800] = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    rom[0] = 0x11;
    plusd_rom[0] = 0xA5;
    uspeech_rom[0] = 0x5A;
    desc.type = ZX_TYPE_48K;
    desc.expansion.plusd_enabled = true;
    desc.expansion.plusd_rom = (chips_range_t){ plusd_rom, sizeof(plusd_rom) };
    desc.expansion.plusd_ram = (chips_range_t){ plusd_ram, sizeof(plusd_ram) };
    desc.expansion.uspeech_enabled = true;
    desc.expansion.uspeech_rom = (chips_range_t){ uspeech_rom, sizeof(uspeech_rom) };
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);
    _zx_plusd_page(&machine);
    CHECK(mem_rd(&machine.mem, 0) == 0xA5);
    _zx_uspeech_toggle(&machine);
    CHECK(machine.uspeech_paged && mem_rd(&machine.mem, 0) == 0x5A);
    _zx_uspeech_toggle(&machine);
    CHECK(!machine.uspeech_paged && machine.plusd_paged);
    CHECK(mem_rd(&machine.mem, 0) == 0xA5);
    zx_discard(&machine);
}

/* DISCiPLE paging maps its ROM at 0000-1FFF and RAM at 2000-3FFF, and
   unpaging restores the Spectrum ROM. */
static void test_disciple_paging(void)
{
    uint8_t rom[0x4000] = {0};
    uint8_t disciple_rom[0x2000] = {0};
    uint8_t disciple_ram[0x2000] = {0};
    zx_t machine;
    zx_desc_t desc = {0};
    rom[0] = 0x11;
    disciple_rom[0] = 0xD5;
    disciple_rom[0x1FFF] = 0x5D;
    disciple_ram[0] = 0xA5;
    desc.type = ZX_TYPE_48K;
    desc.expansion.disciple_enabled = true;
    desc.expansion.disciple_rom = (chips_range_t){ disciple_rom, sizeof(disciple_rom) };
    desc.expansion.disciple_ram = (chips_range_t){ disciple_ram, sizeof(disciple_ram) };
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
    zx_init(&machine, &desc);
    CHECK(mem_rd(&machine.mem, 0) == 0x11);
    _zx_disciple_page(&machine);
    CHECK(machine.disciple_paged);
    CHECK(mem_rd(&machine.mem, 0) == 0xD5);
    CHECK(mem_rd(&machine.mem, 0x1FFF) == 0x5D);
    CHECK(mem_rd(&machine.mem, 0x2000) == 0xA5);
    _zx_disciple_unpage(&machine);
    CHECK(!machine.disciple_paged);
    CHECK(mem_rd(&machine.mem, 0) == 0x11);
    zx_discard(&machine);
}

/* SP0256: busy pulses briefly at each sustained-tail repeat, and the
   voiced impulse fires exactly once per pitch cycle even when the
   pitch scale moves mid-cycle. */
static void test_sp0256_tail_and_impulse(void)
{
    {
        sp0256_t chip;
        bool seen_busy = false, seen_idle = false;
        sp0256_init(&chip);
        sp0256_set_allophone(&chip, 1); /* PA2: one 4-cycle frame */
        for (int i = 0; i < 300; ++i)
            (void)sp0256_tick(&chip);
        for (int i = 0; i < 2000; ++i)
        {
            (void)sp0256_tick(&chip);
            if (sp0256_busy(&chip)) seen_busy = true; else seen_idle = true;
        }
        CHECK(seen_busy && seen_idle);
    }
    {
        sp0256_t chip;
        const voice_t *frame = &voice[5]; /* first OY frame: vol 320, tim 91 */
        int32_t expected = 0;
        sp0256_init(&chip);
        chip.active = true;
        chip.frame_index = 5;
        chip.frames_left = 10;
        chip.cycles_left = 10;
        chip.samples_left = 91;
        chip.cycle_period = 91;
        chip.pitch_scale = 0.9946f;
        (void)sp0256_tick(&chip);
        CHECK(chip.out == 320);
        for (int i = 0; i < NSPFLT; ++i)
            expected += ((int32_t)frame->fa[i] * 320 >> 8) +
                        ((int32_t)frame->fb[i] * 0 >> 9);
        if (expected > 2047) expected = 2047;
        if (expected < -2047) expected = -2047;
        chip.pitch_scale = 0.9944f; /* live period would now round to 90 */
        (void)sp0256_tick(&chip);
        CHECK(chip.out == expected);
    }
}

static void test_dummy_nextreg(void *user_data, uint8_t reg, uint8_t value)
{
    (void)user_data;
    (void)reg;
    (void)value;
}

/* .z80 quickload hardening: IM3 rejected in v1 files, frame phase from
   the extended header restored, snapshot callback sanitisation and
   runtime-state clamps. */
static void test_z80_quickload_hardening(void)
{
    static zx_t machine;
    static zx_t saved;
    static uint8_t rom[0x4000] = {0};
    static uint8_t file[30 + 57 + 0xC000];
    zx_desc_t desc = {0};

    desc.type = ZX_TYPE_48K;
    desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };

    /* Version 1 (no extended header) with IM=3 in flags1 must reject. */
    memset(file, 0, sizeof(file));
    file[6] = 0x00;
    file[7] = 0x40; /* PC = 4000h */
    file[29] = 0x03; /* flags1: IM=3 */
    zx_init(&machine, &desc);
    CHECK(!zx_quickload(&machine, (chips_range_t){ file, 30 + 0xC000 }));
    zx_discard(&machine);

    /* Version 1 with IM=1 loads. */
    file[29] = 0x01;
    zx_init(&machine, &desc);
    CHECK(zx_quickload(&machine, (chips_range_t){ file, 30 + 0xC000 }));
    CHECK(machine.cpu.im == 1);
    zx_discard(&machine);

    /* Version 2+: frame T-state from the extended header is restored. */
    memset(file, 0, sizeof(file));
    file[29] = 0xFF; /* flags1: IM1 default */
    file[30] = 55;   /* ext len low */
    file[32] = 0x00; /* ext PC = 8000h */
    file[33] = 0x80;
    file[34] = 0;    /* hw_mode 0 = 48K for len>=54 */
    file[55] = 0x20; /* tlow_l */
    file[56] = 0x4E; /* tlow_h -> tstate 20000 */
    zx_init(&machine, &desc);
    CHECK(zx_quickload(&machine, (chips_range_t){ file, 30 + 57 }));
    CHECK(machine.frame_tstate == 20000);
    CHECK(machine.scanline_y == 20000 / 224);
    CHECK(machine.scanline_counter == 224 - (int)(20000 % 224));
    zx_discard(&machine);

    /* Snapshot save strips host NEXTREG callbacks; load keeps the
       live machine's callback and clamps corrupt index fields. */
    zx_init(&machine, &desc);
    z80_set_z80n_enabled(&machine.cpu, true);
    z80_set_z80n_nextreg_callback(&machine.cpu, test_dummy_nextreg, &machine);
    {
        const uint32_t version = zx_save_snapshot(&machine, &saved);
        CHECK(saved.cpu.z80n_nextreg_write == NULL);
        CHECK(saved.cpu.z80n_user_data == NULL);
        CHECK(!saved.cpu.z80n_enabled);

        saved.display_ram_bank = 0x1234;
        saved.audio.sample_pos = 5000;
        saved.audio.num_samples = 99999;
        saved.cpu.im = 3;
        saved.cpu.hlx_idx = 9;
        saved.cpu.step = 9999;
        saved.plus3_fdc.transfer_size = 0xFFFFFF;
        saved.plus3_fdc.transfer_pos = 0xFFFFFF;
        saved.plus3_fdc.result_count = 200;
        saved.plus3_fdc.result_index = 200;
        saved.plus3_fdc.last_drive = 0xFF;
        saved.ulaplus_line_event_count = 200;
        saved.scanline_counter = -50;
        {
            const uint32_t big_index = 70000u;
            saved.amx_event_head = (uint16_t)big_index;
            saved.amx_event_count = (uint16_t)big_index;
        }
        CHECK(zx_load_snapshot(&machine, version, &saved));
        CHECK(machine.cpu.z80n_nextreg_write == test_dummy_nextreg);
        CHECK(machine.display_ram_bank <= 7);
        CHECK(machine.audio.num_samples >= 1 &&
              machine.audio.num_samples <= ZX_MAX_AUDIO_SAMPLES);
        CHECK(machine.audio.sample_pos == 0);
        CHECK(machine.cpu.im == 1);
        CHECK(machine.cpu.hlx_idx == 0);
        CHECK(machine.cpu.step <= 1674);
        CHECK(machine.plus3_fdc.transfer_pos <= machine.plus3_fdc.transfer_size);
        CHECK(machine.plus3_fdc.result_count <= 7);
        CHECK(machine.plus3_fdc.last_drive <= 3);
        CHECK(machine.ulaplus_line_event_count <= ZX_ULAPLUS_MAX_SCANLINE_EVENTS);
        CHECK(machine.scanline_counter >= 1 &&
              machine.scanline_counter <= machine.scanline_period);
        CHECK(machine.amx_event_count <= ZX_AMX_MOUSE_QUEUE_SIZE);
        zx_exec_ticks(&machine, 100000);
    }
    zx_discard(&machine);
}

int main(void)
{
    static const zx_type_t types[] = {
        ZX_TYPE_48K, ZX_TYPE_128, ZX_TYPE_PLUS2A, ZX_TYPE_PLUS3
    };
    static const uint64_t frequencies[] = {
        3500000u, 3546894u, 3546894u, 3546894u
    };
    static const int frame_lines[] = { 312, 311, 311, 311 };
    static const int line_periods[] = { 224, 228, 228, 228 };

    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        uint8_t rom[0x4000];
        zx_t machine;
        zx_desc_t desc;

        memset(rom, 0, sizeof(rom));
        memset(&desc, 0, sizeof(desc));
        desc.type = types[i];
        desc.roms.zx48k = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zx128_0 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zx128_1 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_0 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_1 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_2 = (chips_range_t){ rom, sizeof(rom) };
        desc.roms.zxplus3_3 = (chips_range_t){ rom, sizeof(rom) };
        zx_init(&machine, &desc);

        CHECK(machine.freq_hz == frequencies[i]);
        CHECK(machine.frame_scan_lines == frame_lines[i]);
        CHECK(machine.scanline_period == line_periods[i]);
        CHECK((uint32_t)machine.frame_scan_lines *
            (uint32_t)machine.scanline_period ==
            (types[i] == ZX_TYPE_48K ? 69888u : 70908u));
        CHECK(machine.frame_tstate == 0);
        CHECK(machine.scanline_y == 0);
        CHECK(machine.scanline_counter == line_periods[i]);
        CHECK(machine.beeper.period == (int)frequencies[i]);
        CHECK(machine.beeper.sample_step == 44100);

        zx_exec_ticks(&machine, 10);
        CHECK(machine.ay.tick ==
            (types[i] == ZX_TYPE_48K ? 0u : 5u));
        zx_reset(&machine);
        CHECK(machine.ay.tick == 0u);

        zx_exec_ticks(&machine, (uint32_t)frame_lines[i] *
            (uint32_t)line_periods[i]);
        CHECK(machine.frame_tstate == 0);
        CHECK(machine.scanline_y == 0);
        CHECK(machine.scanline_counter == line_periods[i]);
        CHECK((machine.pins & Z80_INT) != 0);
        zx_exec_ticks(&machine, types[i] == ZX_TYPE_128 ? 35 : 31);
        CHECK((machine.pins & Z80_INT) != 0);
        zx_exec_ticks(&machine, 1);
        CHECK((machine.pins & Z80_INT) == 0);

        zx_reset(&machine);
        CHECK(machine.frame_tstate == 0);
        CHECK(machine.scanline_y == 0);
        CHECK(machine.scanline_counter == line_periods[i]);
        zx_discard(&machine);
    }
    {
        zx_desc_t desc = {0};
        desc.type = ZX_TYPE_128;
        uint8_t rom[0x4000] = {0};
        static zx_t machine;
        desc.pentagon = true;
        desc.roms.zx128_0 = desc.roms.zx128_1 = (chips_range_t){ rom, sizeof(rom) };
        zx_init(&machine, &desc);
        CHECK(machine.freq_hz == 3500000 && machine.scanline_period == 224);
        CHECK(machine.frame_scan_lines == 320 && machine.top_border_scanlines == 80);
        CHECK(!_zx_is_contended_addr(&machine, 0x4000));
        CHECK(_zx_contention_delay_at(&machine, 14361) == 0);
        zx_exec_ticks(&machine, 17988);
        uint8_t data;
        CHECK(_zx_display_fetch(&machine, &data, NULL, NULL));
        CHECK(_zx_floating_bus_value(&machine) == 0xFF);
        zx_exec_ticks(&machine, 71680 - 17988);
        CHECK(machine.frame_tstate == 0 && (machine.pins & Z80_INT));
        zx_exec_ticks(&machine, 35);
        CHECK(machine.pins & Z80_INT);
        zx_exec_ticks(&machine, 1);
        CHECK(!(machine.pins & Z80_INT));
        zx_discard(&machine);
    }
    test_contention_timing();
    test_audio_waveforms();
    test_specdrum_dac();
    test_uspeech();
    test_sound_chips();
    test_classic_beeper_dc();
    test_fuller_ay();
    test_ay_bffd_read();
    test_classic_ay_port_a();
    test_uspeech_mirror();
    test_uspeech_unpage_overlays();
    test_disciple_paging();
    test_sp0256_tail_and_impulse();
    test_z80_quickload_hardening();

    if (failures != 0) {
        fprintf(stderr, "%d timing checks failed.\n", failures);
        return 1;
    }
    puts("All timing checks passed.");
    return 0;
}
