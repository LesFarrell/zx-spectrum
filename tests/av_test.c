#include <math.h>
#include <stdio.h>
#include <string.h>

#include "spectrum.h"
#include "next_machine.h"
#include "tape.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static bool flash_load(void *user_data, void *machine)
{
    return tape_try_fast_load(user_data, machine);
}

static uint8_t read_next_tape_byte(void *memory, uint16_t address)
{
    return next_machine_read_memory(memory, address);
}

static void write_next_tape_byte(void *memory, uint16_t address, uint8_t value)
{
    next_machine_write_memory(memory, address, value);
}

static bool flash_load_next(void *user_data, NextMachine *next)
{
    return tape_try_fast_load_cpu(user_data, &next->cpu, next->tape_ticks, next,
                                  read_next_tape_byte, write_next_tape_byte);
}

static void test_classic_flash_load(void)
{
    static zx_t zx;
    static uint8_t rom[0x4000];
    char error[128];
    FILE *file = fopen("src/roms/48.rom", "rb");
    if (file == NULL) {
        CHECK(false);
        return;
    }
    const size_t rom_size = fread(rom, 1, sizeof(rom), file);
    fclose(file);
    if (rom_size != sizeof(rom)) {
        CHECK(false);
        return;
    }

    TapePlayer tape;
    tape_init(&tape);
    const uint8_t tap[] = {4, 0, 0xFF, 0x42, 0x43, 0xFE};
    if (!tape_load_data_with_options(&tape, tap, sizeof(tap), "flash.tap",
                                    3500000, error, sizeof(error), NULL)) {
        CHECK(false);
        tape_discard(&tape);
        return;
    }
    zx_desc_t desc = {0};
    desc.type = ZX_TYPE_48K;
    desc.roms.zx48k = (chips_range_t){rom, sizeof(rom)};
    desc.tape.load_trap = flash_load;
    desc.tape.user_data = &tape;
    zx_init(&zx, &desc);
    zx.cpu.af2 = 0xFF00 | Z80_CF;
    zx.cpu.de = 2;
    zx.cpu.ix = 0x8000;
    zx.pins = z80_prefetch(&zx.cpu, 0x056B);
    zx_exec_ticks(&zx, 8);
    CHECK(mem_rd(&zx.mem, 0x8000) == 0x42);
    CHECK(mem_rd(&zx.mem, 0x8001) == 0x43);
    CHECK(zx.cpu.de == 0 && zx.cpu.ix == 0x8002);
    CHECK(tape.next_block_index == 1);
    static NextMachine next;
    if (next_machine_init(&next, error, sizeof(error))) {
        tape_rewind(&tape, 3500000);
        memcpy(next.rom, rom, sizeof(rom));
        next.tape_load_trap = flash_load_next;
        next.tape_user_data = &tape;
        next.cpu.af2 = 0xFF00 | Z80_CF;
        next.cpu.ix = 0x8000;
        next.cpu.de = 2;
        next.cpu.sp = 0x9000;
        next_machine_write_memory(&next, 0x9000, 0x02);
        next_machine_write_memory(&next, 0x9001, 0x90);
        next_machine_write_memory(&next, 0x9002, 0x76);
        next.cpu_pins = z80_prefetch(&next.cpu, 0x056B);
        next_machine_exec_frame(&next);
        CHECK(tape.next_block_index == 1);
        CHECK(next_machine_read_memory(&next, 0x8000) == 0x42);
        CHECK(next_machine_read_memory(&next, 0x8001) == 0x43);
        next_machine_discard(&next);
    } else {
        CHECK(false);
    }
    tape_discard(&tape);
}

static void test_snapshot_round_trips(void)
{
    static Spectrum source, restored;
    static uint8_t data[256 * 1024];
    static const struct {
        const char *path;
        bool (*save)(Spectrum *, const char *, char *, size_t);
        bool (*load)(Spectrum *, const uint8_t *, size_t, char *, size_t);
    } formats[] = {
        {"build/tests/roundtrip.sna", spectrum_save_snapshot_sna_file, spectrum_load_snapshot_sna_data},
        {"build/tests/roundtrip.z80", spectrum_save_snapshot_z80_file, spectrum_load_snapshot_z80_data},
        {"build/tests/roundtrip.szx", spectrum_save_snapshot_szx_file, spectrum_load_snapshot_szx_data}
    };
    for (unsigned model = 0; model < 2; ++model) {
        const SpectrumModel type = model == 0 ? SPECTRUM_MODEL_48K : SPECTRUM_MODEL_128K;
        const char *rom = model == 0 ? "src/roms/48.rom" : "src/roms/128.rom";
        char error[256];
        spectrum_init(&source, type);
        spectrum_init(&restored, type);
        if (!spectrum_load_roms(&source, rom, NULL, error, sizeof(error)) ||
            !spectrum_load_roms(&restored, rom, NULL, error, sizeof(error))) {
            fprintf(stderr, "%s\n", error);
            CHECK(false);
            return;
        }
        source.machine.cpu.sp = 0xB000;
        source.machine.cpu.bc = 0x1234;
        source.machine.border_color = 5;
        mem_wr(&source.machine.mem, 0x9000, 0x76);
        mem_wr(&source.machine.mem, 0xA000, 0xA5);
        source.machine.pins = z80_prefetch(&source.machine.cpu, 0x9000);
        for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
            if (!formats[i].save(&source, formats[i].path, error, sizeof(error))) {
                fprintf(stderr, "%s\n", error);
                CHECK(false);
                continue;
            }
            FILE *file = fopen(formats[i].path, "rb");
            CHECK(file != NULL);
            if (file != NULL) {
                const size_t size = fread(data, 1, sizeof(data), file);
                CHECK(size < sizeof(data) && feof(file));
                fclose(file);
                if (formats[i].load(&restored, data, size, error, sizeof(error))) {
                    CHECK(restored.machine.cpu.sp == 0xB000);
                    CHECK(restored.machine.cpu.bc == 0x1234);
                    CHECK(restored.machine.border_color == 5);
                    CHECK(mem_rd(&restored.machine.mem, 0xA000) == 0xA5);
                } else {
                    fprintf(stderr, "%s\n", error);
                    CHECK(false);
                }
            }
            CHECK(remove(formats[i].path) == 0);
        }
    }
}

static void test_classic_video(void)
{
    static Spectrum spec;
    static uint8_t rom[0x4000];
    static uint8_t image[12289];
    char error[128];
    zx_desc_t desc = {0};
    desc.type = ZX_TYPE_48K;
    desc.roms.zx48k = (chips_range_t){rom, sizeof(rom)};
    zx_init(&spec.machine, &desc);
    spec.display = zx_display_info(&spec.machine);
    spec.machine_ready = true;
    spec.machine.border_color = 1;

    image[0] = 0x80;
    image[6144] = 0xD1; /* Flash, bright, red paper and blue ink. */
    CHECK(spectrum_load_screen_scr_data(&spec, image, 6912, error, sizeof(error)));
    CHECK(spectrum_framebuffer_width(&spec) == 320);
    CHECK(spec.framebuffer[0] == 0x0000D7);
    CHECK(spec.framebuffer[32 * 320 + 32] == 0x0000FF);
    CHECK(spec.framebuffer[32 * 320 + 33] == 0xFF0000);
    CHECK(spec.machine.frame_tstate == 0 && spec.machine.scanline_y == 0);
    zx_exec_ticks(&spec.machine, 16 * 69888);
    zx_exec_ticks(&spec.machine, 65 * 224);
    spectrum_render_frame(&spec);
    CHECK(spec.framebuffer[32 * 320 + 32] == 0xFF0000);

    memset(image, 0, sizeof(image));
    image[0] = 0x80;
    image[6144] = 0x01;
    image[6912 + 1] = 0xE0; /* ULAplus green for ink index 1. */
    CHECK(spectrum_load_screen_scr_data(&spec, image, 6976, error, sizeof(error)));
    CHECK(spec.framebuffer[32 * 320 + 32] == 0x00FF00);

    memset(image, 0, sizeof(image));
    image[0] = 0x80;
    image[6144] = 0x40;
    image[12288] = 0x3E;
    const uint32_t phase = spec.machine.frame_tstate;
    CHECK(spectrum_load_screen_scr_data(&spec, image, sizeof(image), error, sizeof(error)));
    CHECK(spec.machine.frame_tstate == phase);
    CHECK(spectrum_framebuffer_width(&spec) == 640);
    const uint32_t *line = spec.framebuffer + 32 * 640;
    CHECK(line[64] == 0xFFFFFF && line[65] == 0);
    CHECK(line[72] == 0 && line[73] == 0xFFFFFF);

    const char *path = "build/tests/hires-roundtrip.scr";
    if (spectrum_save_screen_scr_file(&spec, path, error, sizeof(error))) {
        uint8_t restored[sizeof(image)];
        FILE *file = fopen(path, "rb");
        CHECK(file != NULL);
        if (file != NULL) {
            CHECK(fread(restored, 1, sizeof(restored), file) == sizeof(restored));
            CHECK(fgetc(file) == EOF && memcmp(restored, image, sizeof(image)) == 0);
            fclose(file);
        }
        CHECK(remove(path) == 0);
    } else {
        fprintf(stderr, "SCR save failed: %s\n", error);
        ++failures;
    }
    CHECK(!spectrum_load_screen_scr_data(&spec, image, 10, error, sizeof(error)));
    CHECK(spec.machine.timex_video_mode == 0x3E);

    /* A normal-width row rendered after the mode change is expanded while
       the earlier hi-res rows are still on screen. */
    spec.machine.timex_video_mode = 0;
    spec.machine.ram[0][0x100] = 0x80;
    spec.machine.ram[0][0x1800] = 0x02;
    zx_exec_ticks(&spec.machine, 224);
    spectrum_render_frame(&spec);
    line = spec.framebuffer + 33 * 640;
    CHECK(spectrum_framebuffer_width(&spec) == 640);
    CHECK(line[64] == 0xD70000 && line[65] == 0xD70000 && line[66] == 0);
    zx_discard(&spec.machine);
}

static void test_classic_live_fetch(void)
{
    static zx_t zx;
    static uint8_t rom[0x4000];
    zx_desc_t desc = {0};
    desc.type = ZX_TYPE_48K;
    desc.roms.zx48k = (chips_range_t){rom, sizeof(rom)};
    zx_init(&zx, &desc);
    zx.ram[zx.display_ram_bank][0] = 0x80;
    zx.ram[zx.display_ram_bank][0x1800] = 2;
    zx_exec_ticks(&zx, 14342);
    zx.ram[zx.display_ram_bank][0] = 0;
    zx.ram[zx.display_ram_bank][0x1800] = 3;
    zx.ram[zx.display_ram_bank][2] = 0x80;
    zx.ram[zx.display_ram_bank][0x1802] = 4;
    zx_exec_ticks(&zx, 65 * 224 - 14342);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 32] == 2);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 48] == 4);

    zx_exec_ticks(&zx, 130);
    mem_wr(&zx.mem, 0x8000, 0xD3); /* OUT ($FE),A during the right border. */
    mem_wr(&zx.mem, 0x8001, 0xFE);
    mem_wr(&zx.mem, 0x8002, 0x76);
    zx.cpu.a = 2;
    zx.pins = z80_prefetch(&zx.cpu, 0x8000);
    zx_exec_ticks(&zx, 224 - 130);
    CHECK(zx.fb[33 * ZX_FRAMEBUFFER_WIDTH + 292] == 0);
    CHECK(zx.fb[33 * ZX_FRAMEBUFFER_WIDTH + 318] == 2);

    zx_reset(&zx);
    zx.border_color = 0;
    zx.ulaplus_enabled = true;
    zx.ulaplus_register = 8;
    const uint8_t old_color = zx.ulaplus_palette[8];
    zx_exec_ticks(&zx, 65 * 224 + 129);
    mem_wr(&zx.mem, 0x8000, 0xED);
    mem_wr(&zx.mem, 0x8001, 0x79); /* OUT (C),A */
    mem_wr(&zx.mem, 0x8002, 0x76);
    zx.cpu.bc = 0xFF3B;
    zx.cpu.a = 0xE3;
    zx.pins = z80_prefetch(&zx.cpu, 0x8000);
    zx_exec_ticks(&zx, 224 - 129);
    CHECK(zx.ulaplus_scanline_enabled[33]);
    CHECK(zx.fb[33 * ZX_FRAMEBUFFER_WIDTH + 292] == old_color);
    CHECK(zx.fb[33 * ZX_FRAMEBUFFER_WIDTH + 318] == 0xE3);

    zx_reset(&zx);
    zx.ram[zx.display_ram_bank][0] = 0x80;
    zx.ram[zx.display_ram_bank][0x1800] = 2;
    zx.ram[zx.display_ram_bank][2] = 0x80;
    zx.ram[zx.display_ram_bank][0x2002] = 0;
    zx_exec_ticks(&zx, 14342);
    zx.timex_video_mode = 0x3E;
    zx_exec_ticks(&zx, 65 * 224 - 14342);
    CHECK(zx.hires_scanline[32]);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 64] == 2);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 65] == 2);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 96] == 15);
    CHECK(zx.fb[32 * ZX_FRAMEBUFFER_WIDTH + 97] == 8);
}

typedef struct AudioCapture {
    unsigned frames;
    float peak[2];
} AudioCapture;

static void capture_stereo(const float *samples, int frames, void *user_data)
{
    AudioCapture *capture = user_data;
    capture->frames += (unsigned)frames;
    for (int i = 0; i < frames; ++i) {
        for (int side = 0; side < 2; ++side) {
            const float sample = samples[2 * i + side];
            CHECK(isfinite(sample) && fabsf(sample) <= 1.0f);
            capture->peak[side] = fmaxf(capture->peak[side], fabsf(sample));
        }
    }
}

typedef struct NextTiming {
    unsigned irq_ticks;
    unsigned ticks;
    bool stopped;
} NextTiming;

static void write_screen_midline(void *user_data, uint64_t pins)
{
    NextMachine *next = user_data;
    (void)pins;
    if (next->frame_tstate == next->raster_paper_row * next->raster_dots / 4 + 64) {
        next_machine_write_memory(next, 0x4001, 0x80);
        next_machine_write_memory(next, 0x4014, 0x80);
    }
}

static void capture_ticks(void *user_data, uint64_t pins)
{
    NextTiming *timing = user_data;
    ++timing->ticks;
    if ((pins & Z80_INT) != 0)
        ++timing->irq_ticks;
}

static void test_next_av(void)
{
    static NextMachine next;
    char error[128];
    if (!next_machine_init(&next, error, sizeof(error))) {
        fprintf(stderr, "Next initialization failed: %s\n", error);
        ++failures;
        return;
    }

    uint8_t *screen = next.ram + 5 * NEXT_NEX_BANK_SIZE;
    screen[0] = 0x20;
    screen[0x2000] = 0x80;
    next_machine_write_port(&next, 0xFE, 1);
    next_machine_write_nextreg(&next, 0x69, 0x3E);
    next_machine_render_frame(&next);
    CHECK(next.framebuffer_width == 640);
    const uint32_t *line = next.framebuffer + 32 * 640;
    CHECK(line[0] == line[64]);
    CHECK(line[64] == line[65] && line[66] != line[65] && line[72] == line[66]);
    next_machine_write_nextreg(&next, 0x26, 1);
    next_machine_render_frame(&next);
    CHECK(line[64] != line[65] && line[70] == line[64]);
    next_machine_write_nextreg(&next, 0x68, 4);
    next_machine_render_frame(&next);
    CHECK(line[64] == line[65] && line[69] != line[64]);

    for (uint8_t speed = 0; speed < 4; ++speed) {
        AudioCapture capture = {0};
        NextTiming timing = {0};
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x03, 0x92); /* 48K raster. */
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next_machine_write_nextreg(&next, 0x07, speed);
        next_machine_write_nextreg(&next, 0x08, 0x18); /* Enable DACs. */
        next_machine_write_nextreg(&next, 0x2C, 0xFF); /* Left DAC B only. */
        next.debug.callback.func = capture_ticks;
        next.debug.callback.user_data = &timing;
        next.debug.stopped = &timing.stopped;
        const uint64_t tape_start = next.tape_ticks;
        next_machine_exec_frame(&next);
        CHECK(timing.ticks == (69888u << speed));
        CHECK(timing.irq_ticks == 32);
        CHECK(next.frame_count == 1 && next.frame_tstate == 0);
        CHECK(next.tape_ticks - tape_start == 69888);
        CHECK(capture.frames + (unsigned)next.audio_sample_pos == 880);
        CHECK(capture.peak[0] > 0.1f && capture.peak[1] == 0.0f);
        next_machine_reset(&next);
        capture = (AudioCapture){0};
        next_machine_exec_frame(&next);
        CHECK(capture.peak[0] == 0.0f && capture.peak[1] == 0.0f);
        next.debug = (chips_debug_t){0};
    }
    NextTiming timing = {0};
    next_machine_reset(&next);
    next_machine_write_nextreg(&next, 0x03, 0x92);
    next.audio_callback = (chips_audio_callback_t){0};
    next.debug.callback.func = capture_ticks;
    next.debug.callback.user_data = &timing;
    next.debug.stopped = &timing.stopped;
    next.frame_tstate = NEXT_FRAME_TSTATES - 1;
    next.dma.pending_charge = 10;
    next_machine_exec_frame(&next);
    CHECK(next.frame_tstate == 10);
    timing.irq_ticks = 0;
    next_machine_exec_frame(&next);
    CHECK(timing.irq_ticks == 22);
    next.debug = (chips_debug_t){0};
    static const struct {
        uint8_t mode;
        uint8_t refresh;
        uint8_t video;
        uint32_t frame_ticks;
        uint16_t line_at_interrupt;
    } timings[] = {
        {0xA2, 0, 0, 70908, 248},
        {0xB2, 4, 0, 60192, 224},
        {0xC2, 4, 0, 71680, 239},
        {0x92, 0, 7, 67392, 256},
        {0x92, 4, 7, 56199, 235}
    };
    for (size_t i = 0; i < sizeof(timings) / sizeof(timings[0]); ++i) {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x11, timings[i].video);
        next_machine_write_nextreg(&next, 0x03, timings[i].mode);
        next_machine_write_nextreg(&next, 0x05, timings[i].refresh);
        CHECK((next_machine_read_nextreg(&next, 0x1E) << 8 |
               next_machine_read_nextreg(&next, 0x1F)) == timings[i].line_at_interrupt);
        next_machine_exec_frame(&next);
        CHECK(next.ticks == timings[i].frame_ticks);
    }
    next_machine_reset(&next);
    next_machine_write_nextreg(&next, 0x68, 0x80);
    next_machine_write_nextreg(&next, 0x4A, 0);
    next_machine_write_nextreg(&next, 0x60, 0xA0); /* WAIT 16,0. */
    next_machine_write_nextreg(&next, 0x60, 0x00);
    next_machine_write_nextreg(&next, 0x60, 0x4A); /* MOVE fallback, red. */
    next_machine_write_nextreg(&next, 0x60, 0xE0);
    next_machine_write_nextreg(&next, 0x60, 0xFF);
    next_machine_write_nextreg(&next, 0x60, 0xFF);
    next_machine_write_nextreg(&next, 0x62, 0x40);
    next_machine_exec_frame(&next);
    CHECK(next.framebuffer[32 * 320 + 159] == 0xFF000000);
    CHECK(next.framebuffer[32 * 320 + 161] == 0xFFFF0000);
    CHECK(next_machine_read_nextreg(&next, 0x4A) == 0xE0);
    next_machine_reset(&next);
    next_machine_write_memory(&next, 0x4001, 0);
    next_machine_write_memory(&next, 0x4014, 0);
    next_machine_write_memory(&next, 0x5801, 0x47);
    next_machine_write_memory(&next, 0x5814, 0x47);
    bool stopped = false;
    next.debug.callback.func = write_screen_midline;
    next.debug.callback.user_data = &next;
    next.debug.stopped = &stopped;
    next_machine_exec_frame(&next);
    CHECK(next.framebuffer[32 * 320 + 40] == 0xFF000000);
    CHECK(next.framebuffer[32 * 320 + 192] == 0xFFFFFFFF);
    next.debug = (chips_debug_t){0};
    for (unsigned audible = 0; audible < 2; ++audible) {
        AudioCapture capture = {0};
        next_machine_reset(&next);
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f,
            audible ? 0.20f : 0.0f);
        next_machine_write_nextreg(&next, 0x08, 0x12); /* Enable TurboSound. */
        next_machine_write_port(&next, 0xFFFD, 0xDF); /* PSG 0, left only. */
        next_machine_write_port(&next, 0xFFFD, 7);
        next_machine_write_port(&next, 0xBFFD, 0x3F);
        next_machine_write_port(&next, 0xFFFD, 8);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_exec_frame(&next);
        CHECK(capture.peak[1] == 0.0f);
        CHECK(audible ? capture.peak[0] > 0.1f : capture.peak[0] == 0.0f);
    }
    next_machine_discard(&next);
}

static bool next_i2c_send(NextMachine *next, uint8_t value)
{
    for (unsigned bit = 0; bit < 8; ++bit) {
        next_machine_write_port(next, 0x103B, 0);
        next_machine_write_port(next, 0x113B, (value >> (7 - bit)) & 1);
        next_machine_write_port(next, 0x103B, 1);
    }
    next_machine_write_port(next, 0x103B, 0);
    next_machine_write_port(next, 0x113B, 1);
    next_machine_write_port(next, 0x103B, 1);
    const bool acknowledged = (next_machine_read_port(next, 0x113B) & 1) == 0;
    next_machine_write_port(next, 0x103B, 0);
    return acknowledged;
}

static void next_sd_command(NextMachine *next, uint8_t command)
{
    next_machine_write_port(next, 0xEB, 0x40 | command);
    for (unsigned i = 0; i < 4; ++i)
        next_machine_write_port(next, 0xEB, 0);
    next_machine_write_port(next, 0xEB, command == 0 ? 0x95 : 0xFF);
}

static void test_next_peripheral_ports(void)
{
    static NextMachine next;
    char error[128];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    CHECK(next_machine_read_nextreg(&next, 0x0F) == 1); /* Accepted by the 24.11 boot firmware. */
    CHECK((next_machine_read_port(&next, 0x113B) & 1) == 1);
    next_machine_write_port(&next, 0x113B, 0);
    CHECK(next_i2c_send(&next, 0xD0));
    CHECK(next_i2c_send(&next, 0x08));
    CHECK(next_i2c_send(&next, 0xA5));
    next_machine_write_port(&next, 0x113B, 1);
    next_machine_write_port(&next, 0x103B, 1);
    next_machine_write_port(&next, 0x113B, 0);
    CHECK(next_i2c_send(&next, 0xD0));
    CHECK(next_i2c_send(&next, 0x08));
    next_machine_write_port(&next, 0x113B, 1);
    next_machine_write_port(&next, 0x103B, 1);
    next_machine_write_port(&next, 0x113B, 0);
    CHECK(next_i2c_send(&next, 0xD1));
    uint8_t rtc_byte = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        next_machine_write_port(&next, 0x103B, 1);
        rtc_byte = (uint8_t)((rtc_byte << 1) | (next_machine_read_port(&next, 0x113B) & 1));
        next_machine_write_port(&next, 0x103B, 0);
    }
    CHECK(rtc_byte == 0xA5);

    const char *path = "build/tests/sd-port-test.img";
    FILE *file = fopen(path, "wb");
    const uint8_t block[512] = {0x42};
    CHECK(file != NULL);
    if (file != NULL) {
        CHECK(fwrite(block, 1, sizeof(block), file) == sizeof(block));
        CHECK(fclose(file) == 0);
        if (next_machine_open_sd_image(&next, path, false, error, sizeof(error))) {
            next_machine_write_port(&next, 0xE7, 0xFE);
            next_sd_command(&next, 0);
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
            CHECK(next_machine_read_port(&next, 0xEB) == 1);
            next_sd_command(&next, 1);
            for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
            for (unsigned command = 9; command <= 10; ++command) {
                next_sd_command(&next, (uint8_t)command);
                CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
                CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
                CHECK(next_machine_read_port(&next, 0xEB) == 0);
                CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
                CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
                unsigned crc = 0;
                for (unsigned i = 0; i < 16; ++i) {
                    const uint8_t byte = next_machine_read_port(&next, 0xEB);
                    for (unsigned bit = 0; bit < (i == 15 ? 7u : 8u); ++bit) {
                        const unsigned feedback = ((crc >> 6) ^ (byte >> (7 - bit))) & 1;
                        crc = ((crc << 1) & 0x7F) ^ (feedback ? 9 : 0);
                    }
                    if (i == 15) CHECK((byte & 1) == 1);
                }
                CHECK(crc == 0);
                for (unsigned i = 0; i < 2; ++i) (void)next_machine_read_port(&next, 0xEB);
            }
            next_sd_command(&next, 17);
            for (unsigned i = 0; i < 4; ++i) (void)next_machine_read_port(&next, 0xEB);
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
            CHECK(next_machine_read_port(&next, 0xEB) == 0x42);
            CHECK(next_sd_open_image(&next.sd_card_2, path, false, error, sizeof(error)));
            next_machine_write_port(&next, 0xE7, 0xFD);
            CHECK(!next.sd_card.selected && next.sd_card_2.selected);
            next_sd_command(&next, 0);
            for (unsigned i = 0; i < 2; ++i) (void)next_machine_read_port(&next, 0xEB);
            CHECK(next_machine_read_port(&next, 0xEB) == 1);
            next_machine_write_port(&next, 0xE7, 0xFC);
            CHECK(!next.sd_card.selected && !next.sd_card_2.selected);
            next_machine_write_nextreg(&next, 0x0A, 0x31);
            next_machine_write_port(&next, 0xE7, 0xFE);
            CHECK(!next.sd_card.selected && next.sd_card_2.selected);
            next_sd_close(&next.sd_card_2);
            next_sd_close(&next.sd_card);
        } else {
            fprintf(stderr, "%s\n", error);
            CHECK(false);
        }
        CHECK(remove(path) == 0);
    }
    next_machine_discard(&next);
}

static void test_next_nmi_button(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }

    next_machine_write_memory(&next, 0x8000, 0xC3); /* JP $8000 */
    next_machine_write_memory(&next, 0x8001, 0x00);
    next_machine_write_memory(&next, 0x8002, 0x80);
    next_machine_write_memory(&next, 0x9000, 0);
    next.multiface_mem[0x0066] = 0x34; /* INC (HL) */
    next.multiface_mem[0x0067] = 0xED; /* RETN */
    next.multiface_mem[0x0068] = 0x45;
    next.cpu.hl = 0x9000;
    next.cpu.sp = 0xA000;
    next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);

    next_machine_press_nmi(&next);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 0);

    next_machine_write_nextreg(&next, 0x06, 0xA8);
    next_machine_press_nmi(&next);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 1);
    CHECK((next_machine_read_nextreg(&next, 0x02) & 0x08) == 0);

    next_machine_press_nmi(&next);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 2);
    CHECK(next.cpu.sp == 0xA000);

    next.divmmc_rom[0x0066] = 0x34; /* INC (HL) */
    next.divmmc_rom[0x0067] = 0xED; /* RETN */
    next.divmmc_rom[0x0068] = 0x45;
    next_machine_write_nextreg(&next, 0xBB, 0x02); /* Instant mapping. */
    next_machine_press_drive(&next);
    CHECK((next_machine_read_nextreg(&next, 0x10) & 2) != 0);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 2);
    next_machine_write_nextreg(&next, 0x06, 0xB8);
    next_machine_press_drive(&next);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 3);
    CHECK(!next.multiface_paged);
    CHECK((next_machine_read_nextreg(&next, 0x02) & 4) == 0);

    next.divmmc_automap = false;
    next.rom[0x0066] = 0; /* The first fetch uses the system ROM. */
    next_machine_write_nextreg(&next, 0xBB, 0x01);
    next_machine_write_nextreg(&next, 0x02, 0x04);
    CHECK((next_machine_read_nextreg(&next, 0x02) & 4) != 0);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 3);
    CHECK(!next.divmmc_automap && next.cpu.sp == 0xA000);
    next_machine_discard(&next);
}

static void test_next_divmmc_automap_exit(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }

    next.rom[0x0050] = 0x3E; /* LD A, 0x11 in the system ROM. */
    next.rom[0x0051] = 0x11;
    next.rom[0x0052] = 0x76;
    next.divmmc_rom[0x0050] = 0x3E; /* LD A, 0x22 in the divMMC ROM. */
    next.divmmc_rom[0x0051] = 0x22;
    next.divmmc_rom[0x0052] = 0x76;
    next.divmmc_rom[0x1FF9] = 0xC9; /* RET from the divMMC exit window. */
    for (unsigned exit_enabled = 0; exit_enabled <= 1; ++exit_enabled) {
        next.divmmc_automap = true;
        next_machine_write_nextreg(&next, 0xBB, exit_enabled ? 0x40 : 0);
        next_machine_write_memory(&next, 0xA000, 0x50);
        next_machine_write_memory(&next, 0xA001, 0);
        next.cpu.sp = 0xA000;
        next.cpu_pins = z80_prefetch(&next.cpu, 0x1FF9);
        next_machine_exec_frame(&next);
        CHECK(next.divmmc_automap == !exit_enabled);
        CHECK(next.cpu.sp == 0xA002);
        CHECK(next.cpu.a == (exit_enabled ? 0x11 : 0x22));
    }
    next_machine_discard(&next);
}

static void test_next_input_ports(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_move_mouse(&next, -3, 5);
    next_machine_set_mouse_buttons(&next, 2);
    next_machine_scroll_mouse(&next, -1);
    CHECK(next_machine_read_port(&next, 0xFBDF) == 253);
    CHECK(next_machine_read_port(&next, 0xFFDF) == 5);
    CHECK(next_machine_read_port(&next, 0xFADF) == 0xFD);
    CHECK(next_machine_read_port(&next, 0xFADF) == 0x0D);
    next_machine_write_nextreg(&next, 0x0A, 0x19);
    CHECK(next_machine_read_port(&next, 0xFADF) == 0x0E);

    next_machine_set_joystick_mask(&next, 0, 0x81);
    next_machine_set_joystick_mask(&next, 1, 0x64);
    next_machine_write_nextreg(&next, 0x05, 0x43);
    CHECK(next_machine_read_port(&next, 0x001F) == 1);
    CHECK(next_machine_read_port(&next, 0x0037) == 0x24);
    next_machine_write_nextreg(&next, 0x05, 0x6B);
    CHECK(next_machine_read_port(&next, 0x001F) == 0x81);
    CHECK(next_machine_read_port(&next, 0x0037) == 0x64);
    next_machine_write_nextreg(&next, 0x05, 0x71);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 4) == 0); /* Sinclair 1 down is 8. */
    next_machine_write_nextreg(&next, 0x05, 0xF9);
    next_machine_write_nextreg(&next, 0x28, 0x80);
    next_machine_write_nextreg(&next, 0x29, 0);
    next_machine_write_nextreg(&next, 0x2B, 0x08); /* Right presses A. */
    CHECK((next_machine_read_port(&next, 0xFDFE) & 1) == 0);
    next_machine_discard(&next);
}

static void test_next_ctc(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_write_memory(&next, 0x8000, 0x76); /* HALT */
    next_machine_write_memory(&next, 0x8001, 0x76);
    next_machine_write_memory(&next, 0x8100, 0x34); /* INC (HL) */
    next_machine_write_memory(&next, 0x8101, 0xED); /* RETI */
    next_machine_write_memory(&next, 0x8102, 0x4D);
    next_machine_write_memory(&next, 0x8208, 0x00); /* IM2 channel 1 vector. */
    next_machine_write_memory(&next, 0x8209, 0x81);
    next_machine_write_memory(&next, 0x9000, 0);
    next.cpu.hl = 0x9000;
    next.cpu.sp = 0xA000;
    next.cpu.i = 0x82;
    next.cpu.im = 2;
    next.cpu.iff1 = next.cpu.iff2 = true;
    next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
    next_machine_write_nextreg(&next, 0x22, 4); /* Disable ULA interrupts. */
    next_machine_write_nextreg(&next, 0xC0, 1);
    next_machine_write_port(&next, 0x183B, 0x25); /* Timer, divide by 256. */
    next_machine_write_port(&next, 0x183B, 10);
    next_machine_write_port(&next, 0x193B, 0xD5); /* Count rising edges, IRQ. */
    next_machine_write_port(&next, 0x193B, 2);
    CHECK(next_machine_read_port(&next, 0x183B) == 10);
    CHECK(next_machine_read_port(&next, 0x193B) == 2);
    CHECK(next_machine_read_port(&next, 0x1C3B) == 0);
    CHECK(next_machine_read_nextreg(&next, 0xC5) == 2);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 1);
    CHECK((next_machine_read_nextreg(&next, 0xC9) & 3) == 3);
    next_machine_write_nextreg(&next, 0x02, 1);
    CHECK(next_machine_read_port(&next, 0x183B) == 0);
    CHECK(next_machine_read_nextreg(&next, 0xC5) == 0);
    CHECK(next_machine_read_nextreg(&next, 0xC9) == 0);
    next_machine_discard(&next);
}

static void next_dma_program(NextMachine *next, uint16_t port,
                             const uint8_t *commands, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        next_machine_write_port(next, port, commands[i]);
}

static void test_next_blitter(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }

    /* A transparent 2x2 rectangle, crossing 64K at both physical endpoints. */
    static const uint8_t rectangle[] = {
        0xC3, 0xD7, 0x04, 0xDB, 0x20, 0xDF, 0x07,
        0xE3, 2, 0, 0xE7, 2, 0, 0xEB, 4, 0, 0xEF, 5, 0, 0xF3, 0xE3,
        0x7D, 0xFF, 0xFF, 1, 0, 0x14, 0x10, 0xAD, 0xFF, 0xFF, 0xCF, 0x87
    };
    next_machine_write_sram(&next, 0x04FFFF, 0x12);
    next_machine_write_sram(&next, 0x050000, 0xE3);
    next_machine_write_sram(&next, 0x050003, 0x34);
    next_machine_write_sram(&next, 0x050004, 0x56);
    next_machine_write_sram(&next, 0x210000, 0xAA);
    next_dma_program(&next, 0x6B, rectangle, sizeof(rectangle));
    CHECK(next_machine_read_sram(&next, 0x20FFFF) == 0);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_sram(&next, 0x20FFFF) == 0x12);
    CHECK(next_machine_read_sram(&next, 0x210000) == 0xAA);
    CHECK(next_machine_read_sram(&next, 0x210004) == 0x34);
    CHECK(next_machine_read_sram(&next, 0x210005) == 0x56);

    static const uint8_t fill[] = {
        0xC3, 0x7D, 0, 0, 1, 0, 0x14, 0x10, 0xA1,
        0xE3, 3, 0, 0xE7, 2, 0, 0xF7, 0x99, 0xDF, 0x3B, 0x03, 0x01, 7,
        0xCF, 0x87
    };
    next_machine_write_nextreg(&next, 0x70, 0x10);
    next_machine_write_nextreg(&next, 0x13, 9);
    next_dma_program(&next, 0x6B, fill, sizeof(fill));
    next_machine_exec_frame(&next);
    const uint32_t xy = 0x40000 + 9 * 0x4000 + 259 * 256 + 7;
    CHECK(next_machine_read_sram(&next, xy) == 0x99);
    CHECK(next_machine_read_sram(&next, xy + 2) == 0x99);
    CHECK(next_machine_read_sram(&next, xy + 3) == 0);
    CHECK(next_machine_read_sram(&next, xy + 256) == 0x99);
    CHECK(next_machine_read_sram(&next, 0x40000 + 9 * 0x4000 + 7 * 256 + 3) == 0);

    static const uint8_t compatible[] = {
        0xC3, 0xDF, 0x7D, 0, 0x90, 1, 0, 0x14, 0x10, 0xAD, 0, 0xA0, 0xCF, 0x87
    };
    next_machine_write_memory(&next, 0x9000, 0x71);
    next_machine_write_memory(&next, 0x9001, 0x93);
    next_dma_program(&next, 0x0B, compatible, sizeof(compatible));
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0xA000) == 0x71);
    CHECK(next_machine_read_memory(&next, 0xA001) == 0x93);
    next_machine_discard(&next);
}

typedef struct NextDmaProbe {
    NextMachine *machine;
    uint64_t start, first, last, resumed;
    unsigned count, cpu_step;
    bool requested, saw_handler, crossed_line, copper_during_dma;
} NextDmaProbe;

static void capture_next_dma(void *user_data, uint64_t pins)
{
    NextDmaProbe *probe = user_data;
    NextMachine *next = probe->machine;
    const uint64_t now = next->ticks - 1;
    if (next->dma.counter == 32 && probe->resumed == 0 && next->cpu.step != probe->cpu_step)
        probe->resumed = now;
    probe->cpu_step = next->cpu.step;
    if (next->dma.counter != probe->count) {
        CHECK(next->dma.counter == probe->count + 1);
        probe->count = next->dma.counter;
        if (probe->count == 1)
            probe->first = now;
        probe->last = now;
    }
    if (!probe->requested && probe->count == 2) {
        next_machine_write_nextreg(next, 0x20, 1); /* Request a CTC 0 interrupt. */
        probe->requested = true;
    }
    if (next->dma.active_burst && probe->count != 0 &&
        next->frame_tstate / (next->raster_dots / 4) > next->raster_paper_row)
        probe->crossed_line = true;
    if (next->dma.active_burst && next_machine_read_nextreg(next, 0x4A) == 0xA5)
        probe->copper_during_dma = true;
    if ((pins & (Z80_M1 | Z80_MREQ | Z80_RD)) != (Z80_M1 | Z80_MREQ | Z80_RD))
        return;
    const uint16_t address = Z80_GET_ADDR(pins);
    if (address == 0x8100) {
        CHECK(next->dma.active_burst && probe->count == 2);
        probe->saw_handler = true;
    }
}

static void test_next_blitter_bus_handoff(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_write_nextreg(&next, 0x03, 0x92);
    next_machine_write_nextreg(&next, 0x22, 4);
    next_machine_write_nextreg(&next, 0xC0, 1);
    next_machine_write_nextreg(&next, 0xCD, 1);
    next_machine_write_memory(&next, 0x8000, 0x76); /* HALT after DMA. */
    next_machine_write_memory(&next, 0x8001, 0xC3); /* JP $8001 after the IRQ. */
    next_machine_write_memory(&next, 0x8002, 1);
    next_machine_write_memory(&next, 0x8003, 0x80);
    next_machine_write_memory(&next, 0x8100, 0x34); /* INC (HL) */
    next_machine_write_memory(&next, 0x8101, 0xED); /* RETI */
    next_machine_write_memory(&next, 0x8102, 0x4D);
    next_machine_write_memory(&next, 0x8206, 0x00); /* CTC 0 vector. */
    next_machine_write_memory(&next, 0x8207, 0x81);
    next.cpu.hl = 0x9000;
    next.cpu.sp = 0xA000;
    next.cpu.i = 0x82;
    next.cpu.im = 2;
    next.cpu.iff1 = next.cpu.iff2 = true;
    next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
    next.frame_tstate = (next.raster_paper_row + 1) * (next.raster_dots / 4) - 12;

    /* Copper writes on the next line while the DMA still owns the bus. */
    static const uint8_t copper[] = {0x80, 1, 0x4A, 0xA5, 0xFF, 0xFF};
    for (unsigned i = 0; i < sizeof(copper); ++i)
        next_machine_write_nextreg(&next, 0x60, copper[i]);
    next_machine_write_nextreg(&next, 0x61, 0);
    next_machine_write_nextreg(&next, 0x62, 0x40);
    for (unsigned column = 0; column < 32; ++column)
        next_machine_write_memory(&next, (uint16_t)(0x5800 + column), 0x47);
    static const uint8_t fill[] = {
        0xC3, 0x7D, 0, 0, 32, 0, 0x14, 0x10, 0xAD, 0x00, 0x41,
        0xDF, 8, 0xF7, 0x7F, 0xCF, 0x87
    };
    NextDmaProbe probe = {.machine = &next, .start = next.ticks};
    next.debug.callback.func = capture_next_dma;
    next.debug.callback.user_data = &probe;
    next_dma_program(&next, 0x6B, fill, sizeof(fill));
    next_machine_exec_frame(&next);
    CHECK(probe.first == probe.start + 3);
    CHECK(probe.saw_handler && probe.crossed_line && probe.copper_during_dma);
    CHECK(probe.last > probe.start + 32 * 3);
    CHECK(probe.resumed == probe.last);
    CHECK(next_machine_read_nextreg(&next, 0x4A) == 0xA5);
    CHECK(next_machine_read_memory(&next, 0x9000) == 1);
    CHECK(next_machine_read_memory(&next, 0x411F) == 0x7F);
    CHECK(next_machine_read_memory(&next, 0x4120) == 0);
    CHECK(next.framebuffer[33 * 320 + 33] == 0xFFFFFFFF);
    CHECK(next.framebuffer[33 * 320 + 57] == 0xFF000000);
    next_machine_discard(&next);
}

static void test_next_sd_slot_persistence(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    static const char *const paths[] = {
        "build/tests/next-sd0-write.img", "build/tests/next-sd1-write.img"
    };
    NextSdCard *const cards[] = {&next.sd_card, &next.sd_card_2};
    uint8_t sector[512] = {0};
    for (unsigned slot = 0; slot < 2; ++slot) {
        FILE *image = fopen(paths[slot], "wb");
        CHECK(image != NULL);
        if (image == NULL)
            break;
        CHECK(fwrite(sector, 1, sizeof(sector), image) == sizeof(sector));
        CHECK(fclose(image) == 0);
        CHECK(next_sd_open_image(cards[slot], paths[slot], true, error, sizeof(error)));
    }
    for (unsigned slot = 0; slot < 2; ++slot) {
        next_machine_write_port(&next, 0xE7, slot == 0 ? 0xFE : 0xFD);
        next_sd_command(&next, 1);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        next_sd_command(&next, 24);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        next_machine_write_port(&next, 0xEB, 0xFE);
        for (unsigned i = 0; i < sizeof(sector); ++i)
            next_machine_write_port(&next, 0xEB, (uint8_t)(i ^ (slot != 0 ? 0xA5 : 0x5A)));
        next_machine_write_port(&next, 0xEB, 0);
        next_machine_write_port(&next, 0xEB, 0);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x05);
    }
    for (unsigned slot = 0; slot < 2; ++slot) {
        next_sd_close(cards[slot]);
        CHECK(next_sd_open_image(cards[slot], paths[slot], false, error, sizeof(error)));
        next_machine_write_port(&next, 0xE7, slot == 0 ? 0xFE : 0xFD);
        next_sd_command(&next, 1);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        next_sd_command(&next, 17);
        for (unsigned i = 0; i < 4; ++i) (void)next_machine_read_port(&next, 0xEB);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
        for (unsigned i = 0; i < sizeof(sector); ++i)
            CHECK(next_machine_read_port(&next, 0xEB) == (uint8_t)(i ^ (slot != 0 ? 0xA5 : 0x5A)));
    }
    next_machine_discard(&next);
    for (unsigned slot = 0; slot < 2; ++slot)
        CHECK(remove(paths[slot]) == 0);
}

typedef struct NextRasterProbe {
    NextMachine *machine;
    uint32_t first_irq_clock;
    uint32_t turbo_clock;
    unsigned irq_ticks;
} NextRasterProbe;

static void capture_turbo_raster(void *user_data, uint64_t pins)
{
    NextRasterProbe *probe = user_data;
    NextMachine *next = probe->machine;
    const unsigned clocks_per_tick = 8 / next->cpu_speed_multiplier;
    const uint32_t beam = next->frame_tstate * clocks_per_tick + next->raster_subcycle;
    if ((pins & Z80_INT) != 0) {
        if (probe->irq_ticks++ == 0)
            probe->first_irq_clock = beam - clocks_per_tick;
    }
    if (probe->turbo_clock != 0 && beam == probe->turbo_clock)
        next_machine_write_nextreg(next, 0x07, 3);
}

static void test_next_turbo_raster(void)
{
    static NextMachine next;
    static uint32_t baseline[320 * NEXT_DISPLAY_HEIGHT];
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    uint32_t irq_clock = 0;
    for (unsigned mode = 0; mode < 3; ++mode) {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x03, 0x92);
        next_machine_write_nextreg(&next, 0x07, mode == 1 ? 3 : 0);
        next_machine_write_nextreg(&next, 0x22, 6); /* Line IRQ only. */
        next_machine_write_nextreg(&next, 0x23, 1);
        next_machine_write_nextreg(&next, 0x68, 0x80);
        next_machine_write_nextreg(&next, 0x60, 0xA0); /* WAIT 16,0. */
        next_machine_write_nextreg(&next, 0x60, 0);
        next_machine_write_nextreg(&next, 0x60, 0x4A);
        next_machine_write_nextreg(&next, 0x60, 0xE0);
        next_machine_write_nextreg(&next, 0x60, 0xFF);
        next_machine_write_nextreg(&next, 0x60, 0xFF);
        next_machine_write_nextreg(&next, 0x62, 0x40);
        next_machine_write_memory(&next, 0x8000, 0x76);
        next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
        NextRasterProbe probe = {.machine = &next};
        if (mode == 2)
            probe.turbo_clock = next.raster_paper_row * next.raster_dots * 2 + 128;
        next.debug.callback.func = capture_turbo_raster;
        next.debug.callback.user_data = &probe;
        next_machine_exec_frame(&next);
        CHECK(probe.irq_ticks == 32);
        if (mode == 0) {
            irq_clock = probe.first_irq_clock;
            memcpy(baseline, next.framebuffer, sizeof(baseline));
        }
        else {
            const int delta = (int)probe.first_irq_clock - (int)irq_clock;
            CHECK(delta > -8 && delta < 8);
            CHECK(memcmp(baseline, next.framebuffer, sizeof(baseline)) == 0);
        }
        CHECK(next.cpu_speed_multiplier == (mode == 0 ? 1 : 8));
        next.debug = (chips_debug_t){0};
    }
    next_machine_discard(&next);
}

static void test_next_ula_bus(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_write_nextreg(&next, 0x03, 0x92);
    next_machine_write_memory(&next, 0x4000, 0x32);
    next_machine_write_memory(&next, 0x5800, 0x45);
    next_machine_write_memory(&next, 0x4001, 0x67);
    const uint32_t paper = next.raster_paper_row * next.raster_dots / 4;
    next.frame_tstate = paper - 1;
    CHECK(next_machine_read_port(&next, 0x00FF) == 0x32);
    ++next.frame_tstate;
    CHECK(next_machine_read_port(&next, 0x00FF) == 0x45);
    next_machine_write_nextreg(&next, 0x26, 8);
    --next.frame_tstate;
    CHECK(next_machine_read_port(&next, 0x00FF) == 0x67);
    next.frame_tstate += 5;
    CHECK(next_machine_read_port(&next, 0x00FF) == 0xFF);

    next.frame_tstate = 0;
    next_machine_write_nextreg(&next, 0x03, 0xB2);
    next.frame_tstate = next.raster_paper_row * next.raster_dots / 4 - 1;
    CHECK(next_machine_read_port(&next, 0x00FF) == 0xFF);
    CHECK(next_machine_read_port(&next, 0x0FFD) == 0x67);
    next.paging_locked = true;
    CHECK(next_machine_read_port(&next, 0x0FFD) == 0xFF);
    next_machine_discard(&next);
}

typedef struct NextFetchProbe {
    unsigned elapsed;
    bool stopped;
} NextFetchProbe;

static void stop_at_next_fetch(void *user_data, uint64_t pins)
{
    NextFetchProbe *probe = user_data;
    ++probe->elapsed;
    if ((pins & (Z80_M1 | Z80_MREQ | Z80_RD)) == (Z80_M1 | Z80_MREQ | Z80_RD))
        probe->stopped = true;
}

static void test_next_contention(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    const struct {
        uint8_t timing, speed, page;
        int offset;
        unsigned wait;
    } cases[] = {
        {0x92, 0, 10, -4, 6}, /* 48K screen bank. */
        {0x92, 0,  4, -4, 0},
        {0x92, 1, 10, -4, 0}, /* Contention is bypassed above 3.5 MHz. */
        {0xA2, 0,  2, -4, 6}, /* 128K odd bank. */
        {0xA2, 0,  8, -4, 0},
        {0xB2, 0,  8, -6, 1}, /* +3 waits at the first counter position. */
        {0xB2, 0,  8, -4, 7},
        {0xB2, 0,  8, 121, 1}, /* HC=254, then the gate closes at HC=256. */
        {0xB2, 0,  8, 122, 0},
        {0xC2, 0, 10, -4, 0}, /* Pentagon. */
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x03, cases[i].timing);
        next_machine_write_nextreg(&next, 0x07, cases[i].speed);
        next_machine_write_nextreg(&next, 0x52, cases[i].page);
        next_machine_write_memory(&next, 0x4000, 0);
        next.frame_tstate = (uint32_t)((int)(next.raster_paper_row * next.raster_dots / 4) +
                                      cases[i].offset) << cases[i].speed;
        next.cpu_pins = z80_prefetch(&next.cpu, 0x4000);
        NextFetchProbe probe = {0};
        next.debug.callback.func = stop_at_next_fetch;
        next.debug.callback.user_data = &probe;
        next.debug.stopped = &probe.stopped;
        next_machine_exec_frame(&next);
        CHECK(probe.stopped && probe.elapsed == cases[i].wait + 1);
        next.debug = (chips_debug_t){0};
    }
    next_machine_discard(&next);
}

typedef struct NextIoProbe {
    NextMachine *machine;
    uint32_t issued;
    uint32_t sampled;
    uint32_t paper;
    uint8_t value;
    bool changed_after_fetch;
    bool stopped;
} NextIoProbe;

static void capture_next_io_read(void *user_data, uint64_t pins)
{
    NextIoProbe *probe = user_data;
    const unsigned read_io = Z80_IORQ | Z80_RD;
    const uint32_t tick = probe->machine->frame_tstate - 1;
    if ((pins & (read_io | Z80_M1)) == read_io) {
        probe->sampled = tick;
        probe->value = Z80_GET_DATA(pins);
        probe->stopped = true;
    }
    else if (probe->issued == 0 && (probe->machine->cpu_pins & (read_io | Z80_M1)) == read_io) {
        probe->issued = tick;
        if (tick + 2 == probe->paper) {
            next_machine_write_memory(probe->machine, 0x4000, 0xFE);
            probe->changed_after_fetch = true;
        }
    }
}

static void test_next_bus_io(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    static const uint8_t expected[] = {0x32, 0x45, 0x67, 0x89,
                                      0xFF, 0xFF, 0xFF, 0xFF};
    unsigned observed = 0;
    unsigned issue_offset = 0;
    for (unsigned i = 0; i < 16; ++i) {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x03, 0x92);
        next_machine_write_memory(&next, 0x4000, expected[0]);
        next_machine_write_memory(&next, 0x5800, expected[1]);
        next_machine_write_memory(&next, 0x4001, expected[2]);
        next_machine_write_memory(&next, 0x5801, expected[3]);
        next_machine_write_memory(&next, 0x8000, 0xED); /* IN A,(C) */
        next_machine_write_memory(&next, 0x8001, 0x78);
        next.cpu.bc = 0x00FF;
        next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
        const uint32_t paper = next.raster_paper_row * next.raster_dots / 4;
        next.frame_tstate = paper - 15 + i;
        NextIoProbe probe = {.machine = &next, .paper = paper};
        next.debug.callback.func = capture_next_io_read;
        next.debug.callback.user_data = &probe;
        next.debug.stopped = &probe.stopped;
        next_machine_exec_frame(&next);
        CHECK(probe.stopped && probe.sampled == probe.issued + 1);
        issue_offset = probe.issued - (paper - 15 + i);
        CHECK(next.cpu.dlatch == probe.value);
        const uint32_t phase = probe.sampled - (paper - 1);
        if (phase < 8) {
            CHECK(probe.value == expected[phase]);
            if (phase == 0)
                CHECK(probe.changed_after_fetch);
            observed |= 1u << phase;
        }
        next.debug = (chips_debug_t){0};
    }
    CHECK(observed == 0xFF);

    static const struct {
        uint8_t timing;
        uint16_t port;
        bool ulaplus_enabled, contends;
    } ports[] = {
        {0x92, 0x00FE, true, true},
        {0x92, 0x7FFD, true, false},
        {0xA2, 0x7FFD, true, true},
        {0xA2, 0x1FFD, true, false},
        {0x92, 0xBF3B, true, true},
        {0x92, 0xBF3B, false, false},
        {0xB2, 0x00FE, true, false},
        {0xC2, 0x00FE, true, false},
    };
    static const unsigned delay[] = {6, 5, 4, 3, 2, 1, 0, 0};
    for (unsigned port = 0; port < sizeof(ports) / sizeof(ports[0]); ++port) {
        for (unsigned offset = 0; offset < 8; ++offset) {
            next_machine_reset(&next);
            next_machine_write_nextreg(&next, 0x03, ports[port].timing);
            if (!ports[port].ulaplus_enabled)
                next_machine_write_nextreg(&next, 0x85, 0xFE);
            next_machine_write_memory(&next, 0x8000, 0xED);
            next_machine_write_memory(&next, 0x8001, 0x78);
            next.cpu.bc = ports[port].port;
            next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
            const uint32_t paper = next.raster_paper_row * next.raster_dots / 4;
            next.frame_tstate = paper - 4 - issue_offset + offset;
            NextIoProbe probe = {.machine = &next};
            next.debug.callback.func = capture_next_io_read;
            next.debug.callback.user_data = &probe;
            next.debug.stopped = &probe.stopped;
            next_machine_exec_frame(&next);
            const unsigned phase = probe.issued - (paper - 4);
            CHECK(probe.stopped && phase < 8);
            const unsigned wait = ports[port].contends ? delay[phase & 7] : 0;
            CHECK(probe.sampled == probe.issued + wait + 1);
            next.debug = (chips_debug_t){0};
        }
    }
    next_machine_discard(&next);
}

int main(void)
{
    test_classic_flash_load();
    test_snapshot_round_trips();
    test_classic_video();
    test_classic_live_fetch();
    test_next_av();
    test_next_peripheral_ports();
    test_next_nmi_button();
    test_next_divmmc_automap_exit();
    test_next_input_ports();
    test_next_ctc();
    test_next_blitter();
    test_next_blitter_bus_handoff();
    test_next_sd_slot_persistence();
    test_next_turbo_raster();
    test_next_ula_bus();
    test_next_contention();
    test_next_bus_io();
    if (failures == 0)
        puts("Classic and Next video, audio and raster checks passed.");
    return failures != 0;
}
