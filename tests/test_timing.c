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

    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        zx_t machine;
        memset(&machine, 0, sizeof(machine));
        machine.type = types[i];

        CHECK(_zx_contention_delay_at(&machine, starts[i] - 1u) == 0);
        for (unsigned phase = 0; phase < 8; ++phase)
            CHECK(_zx_contention_delay_at(&machine, starts[i] + phase) == patterns[i][phase]);
        CHECK(_zx_contention_delay_at(&machine, starts[i] + 128u) == 0);
        CHECK(_zx_contention_delay_at(&machine, starts[i] + 192u *
            (types[i] == ZX_TYPE_48K ? 224u : 228u)) == 0);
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
        for (unsigned step = 32; step < 40; ++step)
            CHECK(hold_zero[step] == 0);
    }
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

    if (failures != 0) {
        fprintf(stderr, "%d timing checks failed.\n", failures);
        return 1;
    }
    puts("All timing checks passed.");
    return 0;
}
