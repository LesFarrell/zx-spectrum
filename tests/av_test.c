#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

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

static bool read_rom(const char *path, uint8_t *data, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    const bool ok = fread(data, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    return ok;
}

static void test_machine_roms(void)
{
    static Spectrum spec;
    static NextMachine next;
    static const struct {
        SpectrumModel model;
        const char *first, *second;
        unsigned banks;
    } machines[] = {
        {SPECTRUM_MODEL_48K, "src/roms/48.rom", NULL, 1},
        {SPECTRUM_MODEL_128K, "src/roms/128.rom", NULL, 2},
        {SPECTRUM_MODEL_PLUS2, "src/roms/plus2.rom", NULL, 2},
        {SPECTRUM_MODEL_PLUS2A, "src/roms/plus2a.rom", NULL, 4},
        {SPECTRUM_MODEL_PLUS3, "src/roms/plus3.rom", NULL, 4},
        {SPECTRUM_MODEL_PENTAGON, "src/roms/128p-0.rom", "src/roms/128p-1.rom", 2}
    };
    char error[256];
    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); ++i) {
        spectrum_init(&spec, machines[i].model);
        if (!spectrum_load_roms(&spec, machines[i].first, machines[i].second, error, sizeof(error))) {
            fprintf(stderr, "%s\n", error);
            CHECK(false);
            continue;
        }
        for (unsigned bank = 0; bank < machines[i].banks; ++bank) {
            CHECK(spec.rom_loaded[bank]);
            CHECK(memcmp(spec.machine.rom[bank], spec.rom[bank], 0x4000) == 0);
        }
        spectrum_exec_ticks(&spec, 1024);
        CHECK(spec.machine.frame_tstate == 1024);
    }
    CHECK(spectrum_load_beta_rom(&spec, "src/roms/trdos.rom", error, sizeof(error)));
    CHECK(spec.beta_rom_loaded);
    CHECK(spectrum_load_disciple_rom(&spec, "src/roms/disciple.rom", error, sizeof(error)));
    CHECK(spec.disciple_rom_loaded);
    CHECK(spectrum_load_plusd_rom(&spec, "src/roms/plusd.rom", error, sizeof(error)));
    CHECK(spec.plusd_rom_loaded);
    /* Wrong-size images are rejected rather than truncated. */
    CHECK(!spectrum_load_disciple_rom(&spec, "src/roms/trdos.rom", error, sizeof(error)));
    CHECK(!spec.disciple_rom_loaded);
    CHECK(!spectrum_load_plusd_rom(&spec, "src/roms/48.rom", error, sizeof(error)));
    CHECK(!spec.plusd_rom_loaded);

    static uint8_t rom[NEXT_ROM_SIZE], divmmc[NEXT_BOOT_ROM_SIZE], loader[NEXT_BOOT_ROM_SIZE];
    CHECK(read_rom("src/roms/next/enNextZX.rom", rom, sizeof(rom)));
    CHECK(read_rom("src/roms/next/enNxtmmc.rom", divmmc, sizeof(divmmc)));
    CHECK(read_rom("src/roms/next/tbblue_loader.rom", loader, sizeof(loader)));
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    CHECK(!next_machine_load_rom_data(&next, rom, sizeof(rom) - 1, divmmc, sizeof(divmmc), error, sizeof(error)));
    CHECK(next_machine_load_rom_data(&next, rom, sizeof(rom), divmmc, sizeof(divmmc), error, sizeof(error)));
    CHECK(next_machine_load_loader_rom_data(&next, loader, sizeof(loader), error, sizeof(error)));
    CHECK(next.loader_active && next_machine_read_memory(&next, 0) == loader[0]);
    next_machine_exec_frame(&next);
    CHECK(next.frame_count == 1);
    next_machine_discard(&next);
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
    const SpectrumModel models[] = {SPECTRUM_MODEL_48K, SPECTRUM_MODEL_128K,
                                    SPECTRUM_MODEL_PENTAGON, SPECTRUM_MODEL_PLUS2A,
                                    SPECTRUM_MODEL_PLUS3};
    for (unsigned model = 0; model < sizeof(models) / sizeof(models[0]); ++model) {
        const SpectrumModel type = models[model];
        const char *rom = type == SPECTRUM_MODEL_PENTAGON ? "src/roms/128p-0.rom" :
            type == SPECTRUM_MODEL_PLUS2A ? "src/roms/plus2a.rom" :
            type == SPECTRUM_MODEL_PLUS3 ? "src/roms/plus3.rom" :
            model == 0 ? "src/roms/48.rom" : "src/roms/128.rom";
        const char *second = type == SPECTRUM_MODEL_PENTAGON ? "src/roms/128p-1.rom" : NULL;
        char error[256];
        spectrum_init(&source, type);
        spectrum_init(&restored, type);
        if (!spectrum_load_roms(&source, rom, second, error, sizeof(error)) ||
            !spectrum_load_roms(&restored, rom, second, error, sizeof(error))) {
            fprintf(stderr, "%s\n", error);
            CHECK(false);
            return;
        }
        if (type == SPECTRUM_MODEL_PENTAGON) {
            CHECK(source.machine.pentagon);
            zx_exec_ticks(&source.machine, 71500);
        }
        source.machine.cpu.sp = 0xB000;
        source.machine.cpu.bc = 0x1234;
        source.machine.border_color = 5;
        mem_wr(&source.machine.mem, 0x9000, 0x76);
        mem_wr(&source.machine.mem, 0xA000, 0xA5);
        source.machine.pins = z80_prefetch(&source.machine.cpu, 0x9000);
        for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
            if (i == 0 && (type == SPECTRUM_MODEL_PLUS2A || type == SPECTRUM_MODEL_PLUS3))
                continue; /* SNA cannot store +2A/+3 paging */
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
                    if (type == SPECTRUM_MODEL_PENTAGON) {
                        CHECK(restored.machine.pentagon);
                        if (i == 1) CHECK(data[34] == 9);
                        if (i == 2) {
                            /* SZX capture advances a copy to the next instruction boundary. */
                            const uint8_t *time = data + 8 + 8 + 29;
                            const uint32_t saved = time[0] | ((uint32_t)time[1] << 8) |
                                ((uint32_t)time[2] << 16) | ((uint32_t)time[3] << 24);
                            CHECK(data[6] == 7 && saved >= 71500 && saved < 71680);
                            CHECK(restored.machine.frame_tstate == saved);
                        }
                    }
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

typedef struct MonoCapture {
    unsigned samples;
} MonoCapture;

static void capture_mono(const float *samples, int num_samples, void *user_data)
{
    MonoCapture *capture = (MonoCapture *)user_data;
    for (int i = 0; i < num_samples; ++i)
        CHECK(isfinite(samples[i]) && fabsf(samples[i]) <= 1.0f);
    capture->samples += (unsigned)num_samples;
}

/* Live audio reconfigure: partial buffers are delivered (not dropped)
   and sample counters rescale with the new rate. */
static void test_classic_audio_reconfigure(void)
{
    static Spectrum spec;
    char error[256];
    MonoCapture capture = {0};
    spectrum_init(&spec, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&spec, "src/roms/48.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    spectrum_configure_audio(&spec,
        (chips_audio_callback_t){capture_mono, &capture}, 44100, 128, 0.35f, 0.20f);
    spectrum_exec_ticks(&spec, 10000);
    const unsigned delivered = capture.samples;
    const int beeper_counter = spec.machine.beeper.counter;
    const int pending = spec.machine.audio.sample_pos;
    CHECK(pending > 0 && pending < 128);
    spectrum_configure_audio(&spec,
        (chips_audio_callback_t){capture_mono, &capture}, 22050, 64, 0.35f, 0.20f);
    CHECK(capture.samples == delivered + (unsigned)pending);
    CHECK(spec.machine.audio.sample_pos == 0);
    CHECK(spec.machine.beeper.sample_step == 22050);
    CHECK(abs(spec.machine.beeper.counter - beeper_counter / 2) <= 1);
    CHECK(spec.machine.ay.sample_step == 22050);
}

/* ZXSTUSPEECH: presence enables µSpeech in SZX files, byte = paged-in. */
static void test_szx_uspeech_block(void)
{
    static Spectrum source, restored;
    static uint8_t data[256 * 1024];
    static uint8_t uspeech_rom[0x800];
    char error[256];
    FILE *file = fopen("build/tests/uspeech_test.rom", "wb");
    CHECK(file != NULL);
    if (file == NULL)
        return;
    for (size_t i = 0; i < sizeof(uspeech_rom); ++i)
        uspeech_rom[i] = (uint8_t)i;
    CHECK(fwrite(uspeech_rom, 1, sizeof(uspeech_rom), file) == sizeof(uspeech_rom));
    fclose(file);

    spectrum_init(&source, SPECTRUM_MODEL_48K);
    spectrum_init(&restored, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&source, "src/roms/48.rom", NULL, error, sizeof(error)) ||
        !spectrum_load_roms(&restored, "src/roms/48.rom", NULL, error, sizeof(error)) ||
        !spectrum_load_uspeech_rom(&source, "build/tests/uspeech_test.rom", error, sizeof(error)) ||
        !spectrum_load_uspeech_rom(&restored, "build/tests/uspeech_test.rom", error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    spectrum_set_uspeech_enabled(&source, true);
    source.machine.uspeech_paged = true;
    if (!spectrum_save_snapshot_szx_file(&source, "build/tests/uspe.szx", error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    file = fopen("build/tests/uspe.szx", "rb");
    CHECK(file != NULL);
    if (file == NULL)
        return;
    const size_t size = fread(data, 1, sizeof(data), file);
    fclose(file);
    bool found = false;
    for (size_t i = 0; i + 4 <= size; ++i)
    {
        if (memcmp(data + i, "USPE", 4) == 0)
        {
            found = true;
            break;
        }
    }
    CHECK(found);
    CHECK(!restored.machine.uspeech_enabled);
    if (!spectrum_load_snapshot_szx_data(&restored, data, size, error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    CHECK(restored.machine.uspeech_enabled);
    CHECK(restored.machine.uspeech_paged);
}

/* SZX alternate-timings flag: 1 means late timings on Ferranti
   machines; gate-array machines ignore it on save and load. */
static void test_szx_late_timing(void)
{
    static Spectrum source, restored;
    static uint8_t data[256 * 1024];
    char error[256];

    spectrum_init(&source, SPECTRUM_MODEL_128K);
    spectrum_init(&restored, SPECTRUM_MODEL_128K);
    if (!spectrum_load_roms(&source, "src/roms/128.rom", NULL, error, sizeof(error)) ||
        !spectrum_load_roms(&restored, "src/roms/128.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    source.machine.ula_timing = ZX_ULA_TIMING_LATE;
    CHECK(spectrum_save_snapshot_szx_file(&source, "build/tests/late.szx", error, sizeof(error)));
    {
        FILE *file = fopen("build/tests/late.szx", "rb");
        CHECK(file != NULL);
        if (file == NULL)
            return;
        const size_t size = fread(data, 1, sizeof(data), file);
        fclose(file);
        CHECK(size > 7 && data[7] == 1);
        CHECK(spectrum_load_snapshot_szx_data(&restored, data, size, error, sizeof(error)));
        CHECK(restored.machine.ula_timing == ZX_ULA_TIMING_LATE);
    }

    spectrum_init(&source, SPECTRUM_MODEL_PLUS3);
    spectrum_init(&restored, SPECTRUM_MODEL_PLUS3);
    if (!spectrum_load_roms(&source, "src/roms/plus3.rom", NULL, error, sizeof(error)) ||
        !spectrum_load_roms(&restored, "src/roms/plus3.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "%s\n", error);
        CHECK(false);
        return;
    }
    source.machine.ula_timing = ZX_ULA_TIMING_LATE;
    CHECK(spectrum_save_snapshot_szx_file(&source, "build/tests/late3.szx", error, sizeof(error)));
    {
        FILE *file = fopen("build/tests/late3.szx", "rb");
        CHECK(file != NULL);
        if (file == NULL)
            return;
        const size_t size = fread(data, 1, sizeof(data), file);
        fclose(file);
        CHECK(size > 7 && data[7] == 0);
        CHECK(spectrum_load_snapshot_szx_data(&restored, data, size, error, sizeof(error)));
        CHECK(restored.machine.ula_timing == ZX_ULA_TIMING_STANDARD);
    }
}

/* Uninitialised-wrapper guards: executing or loading snapshots before
   any ROM load must fail cleanly, never divide by zero or dereference
   a zeroed memory map. */
static void test_uninitialised_guards(void)
{
    static Spectrum spec;
    static uint8_t sna[27 + 49152];
    char error[256] = {0};

    spectrum_init(&spec, SPECTRUM_MODEL_48K);
    spectrum_exec_ticks(&spec, 100000);
    spectrum_exec_ticks(&spec, 0);
    CHECK(!spec.machine_ready);

    memset(sna, 0, sizeof(sna));
    sna[23] = 0x00;
    sna[24] = 0x80; /* SP = 8000h */
    sna[25] = 1;    /* IM 1 */
    CHECK(!spectrum_load_snapshot_sna_data(&spec, sna, sizeof(sna), error, sizeof(error)));
    CHECK(error[0] != '\0');

    /* Minimal v1 .z80 (IM1) against a never-initialised wrapper. */
    {
        static uint8_t z80[30 + 0xC000];
        memset(z80, 0, sizeof(z80));
        z80[7] = 0x40;  /* PC = 4000h */
        z80[29] = 0x01; /* IM1 */
        CHECK(!spectrum_load_snapshot_z80_data(&spec, z80, sizeof(z80), error, sizeof(error)));
    }
    CHECK(!spec.machine_ready);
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

static void drive_pi_frame(NextMachine *next, uint8_t data, bool parity)
{
    /* 8E1, GPIO14, divisor 240. Drive the pin for exactly 30 ticks per bit. */
    const unsigned frame = (data << 1) | ((unsigned)parity << 9) | (1u << 10);
    for (unsigned i = 0; i < 11; ++i) {
        next_machine_set_pi_inputs(next, 1u << 14, ((frame >> i) & 1) << 14);
        next->tape_ticks += 30;
    }
}

static uint8_t pi_spi_loopback(void *user_data, unsigned chip, uint8_t data)
{
    uint8_t *latch = user_data;
    const uint8_t previous = latch[chip];
    latch[chip] = data;
    return previous;
}

static void test_next_serial_hardware(void)
{
    static NextMachine next;
    char error[128];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_set_host_networking(&next, true);
    for (unsigned clock = 0; clock < 8; ++clock) {
        for (unsigned uart = 0; uart < 2; ++uart) {
            next_machine_reset(&next);
            next_machine_write_nextreg(&next, 0x11, (uint8_t)clock);
            next_machine_write_port(&next, 0x153B, (uint8_t)(uart << 6));
            next_machine_write_port(&next, 0x143B, 0x81);
            next_machine_write_port(&next, 0x143B, 112);
            next_machine_write_port(&next, 0x133B, 'A');
            next.tape_ticks += 299;
            CHECK(!(next_machine_read_port(&next, 0x133B) & 16));
            ++next.tape_ticks;
            CHECK(next_machine_read_port(&next, 0x133B) & 16);
            next_machine_write_port(&next, 0x163B, 0x98);
            next_machine_write_port(&next, 0x133B, 'X');
            CHECK(next_machine_read_port(&next, 0x163B) == 0x98);
            CHECK(next_machine_read_port(&next, 0x133B) == 16);
        }
    }

    next_machine_reset(&next);
    CHECK(next_machine_read_nextreg(&next, 0x98) == 255);
    next_machine_write_nextreg(&next, 0x98, 0);
    CHECK(next_machine_read_nextreg(&next, 0x98) == 255);
    next_machine_write_nextreg(&next, 0x90, 255);
    CHECK(next_machine_read_nextreg(&next, 0x90) == 252);
    CHECK(next_machine_read_nextreg(&next, 0x98) == 3);
    next_machine_write_nextreg(&next, 0x93, 255);
    CHECK(next_machine_read_nextreg(&next, 0x93) == 15);
    next_machine_write_nextreg(&next, 0xA0, 9);
    next_machine_write_port(&next, 0x103B, 0);
    CHECK(!(next_machine_read_nextreg(&next, 0x98) & 8));
    next_machine_write_port(&next, 0x103B, 1);
    next_machine_set_pi_inputs(&next, 4, 0);
    CHECK(!(next_machine_read_port(&next, 0x113B) & 1));
    next_machine_set_pi_inputs(&next, 4, 4);
    CHECK(next_machine_read_port(&next, 0x113B) & 1);
    uint8_t latch[2] = {0};
    next.pi_spi_exchange = pi_spi_loopback;
    next.pi_spi_user_data = latch;
    next_machine_write_port(&next, 0xE7, 0xFB);
    CHECK(!(next_machine_read_nextreg(&next, 0x99) & 1));
    next_machine_write_port(&next, 0xEB, 0xAA);
    next_machine_write_port(&next, 0xE7, 0xF7);
    CHECK(!(next_machine_read_nextreg(&next, 0x98) & 0x80));
    next_machine_write_port(&next, 0xEB, 0x55);
    CHECK(next_machine_read_port(&next, 0xEB) == 0x55);
    next_machine_write_port(&next, 0xE7, 0xFB);
    CHECK(next_machine_read_port(&next, 0xEB) == 0xAA);
    next_machine_write_port(&next, 0xE7, 0xFF);
    next_machine_write_nextreg(&next, 0xA0, 0x30);
    next_machine_write_port(&next, 0x153B, 0x40);
    next_machine_write_port(&next, 0x143B, 0x81);
    next_machine_write_port(&next, 0x143B, 112);
    next_machine_write_port(&next, 0x163B, 0x1C);
    drive_pi_frame(&next, 0xA5, true);
    CHECK(next_machine_read_port(&next, 0x133B) == 0x50);
    CHECK(next_machine_read_port(&next, 0x133B) == 0x10);
    drive_pi_frame(&next, 0xA5, false);
    CHECK(next_machine_read_port(&next, 0x133B) == 0x31);
    CHECK(next_machine_read_port(&next, 0x143B) == 0xA5);
    next_machine_set_pi_inputs(&next, 1u << 14, 0);
    next.tape_ticks += 599;
    CHECK(!(next_machine_read_port(&next, 0x133B) & 128));
    ++next.tape_ticks;
    CHECK(next_machine_read_port(&next, 0x133B) & 128);
    next_machine_set_pi_inputs(&next, 1u << 14, 1u << 14);
    CHECK(!(next_machine_read_port(&next, 0x133B) & 128));
    next_machine_write_port(&next, 0x163B, 0x58);
    CHECK((next_machine_read_nextreg(&next, 0x99) & 0xC0) == 0x40);
    next_machine_write_nextreg(&next, 0xA0, 0x20);
    CHECK((next_machine_read_nextreg(&next, 0x99) & 0xC0) == 0x80);
    next_machine_write_port(&next, 0x163B, 0x38);
    next_machine_set_pi_inputs(&next, 1u << 17, 1u << 17);
    next_machine_write_port(&next, 0x133B, 0x55);
    next.tape_ticks += 500;
    CHECK(!(next_machine_read_port(&next, 0x133B) & 16));
    next_machine_set_pi_inputs(&next, 1u << 17, 0);
    next.tape_ticks += 300;
    CHECK(next_machine_read_port(&next, 0x133B) & 16);

    next_machine_write_nextreg(&next, 0xA8, 0xFF);
    next_machine_write_nextreg(&next, 0xA9, 0);
    CHECK(next_machine_read_nextreg(&next, 0xA8) == 1);
    CHECK(next_machine_read_nextreg(&next, 0xA9) == 4);
    /* Release ESP reset with GPIO0 low. Check ROM auto-baud sync and ID. */
    next_machine_write_nextreg(&next, 2, 0x80);
    next_machine_write_nextreg(&next, 2, 0);
    next_machine_write_port(&next, 0x153B, 0);
    next_machine_write_port(&next, 0x143B, 0x81);
    next_machine_write_port(&next, 0x143B, 112);
    uint8_t sync[46] = {0xC0, 0, 8, 36, 0, 0, 0, 0, 0, 7, 7, 0x12, 0x20};
    memset(sync + 13, 0x55, 32);
    sync[45] = 0xC0;
    for (size_t i = 0; i < sizeof(sync); ++i) next_machine_write_port(&next, 0x133B, sync[i]);
    next.tape_ticks += 300 * sizeof(sync);
    CHECK(next_machine_read_port(&next, 0x133B) == 16);
    next.tape_ticks += 300 * 96;
    const uint8_t reply[] = {0xC0, 1, 8, 2, 0, 7, 7, 0x12, 0x20, 0, 0, 0xC0};
    for (unsigned i = 0; i < 96; ++i)
        CHECK(next_machine_read_port(&next, 0x143B) == reply[i % sizeof(reply)]);
    const uint8_t id[] = {0xC0, 0, 10, 4, 0, 0, 0, 0, 0, 0, 0x10, 0, 0x40, 0xC0};
    for (size_t i = 0; i < sizeof(id); ++i) next_machine_write_port(&next, 0x133B, id[i]);
    next.tape_ticks += 300 * sizeof(id);
    CHECK(next_machine_read_port(&next, 0x133B) == 16);
    next.tape_ticks += 300 * 13;
    const uint8_t id_reply[] = {0xC0, 1, 10, 2, 0, 1, 0xC1, 0xF0, 0xFF, 0, 0, 0xC0};
    for (size_t i = 0; i < sizeof(id_reply); ++i)
        CHECK(next_machine_read_port(&next, 0x143B) == id_reply[i]);
    next_machine_write_nextreg(&next, 2, 1);
    CHECK(next_machine_read_nextreg(&next, 0xA0) == 0);
    CHECK(next_machine_read_nextreg(&next, 0xA9) == 5);
    next_machine_write_nextreg(&next, 2, 0x80);
    next_machine_write_port(&next, 0x153B, 0);
    next_machine_write_port(&next, 0x133B, 'A');
    CHECK(next_machine_read_port(&next, 0x133B) == 16);
    next_machine_write_nextreg(&next, 2, 0);
    next_machine_write_port(&next, 0x133B, 'A');
    CHECK(!(next_machine_read_port(&next, 0x133B) & 16));
    next_machine_discard(&next);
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

    next_machine_write_nextreg(&next, 3, 0x92);
    next_machine_write_nextreg(&next, 3, 0xC3);
    CHECK(!next.config_mode && next_machine_read_nextreg(&next, 3) == 0x42);
    next_machine_write_nextreg(&next, 3, 7);
    CHECK(!next.config_mode && next_machine_read_nextreg(&next, 3) == 0x42);
    next_machine_write_nextreg(&next, 3, 8);
    next_machine_write_nextreg(&next, 3, 0xA0);
    CHECK(next_machine_read_nextreg(&next, 3) == 0x4A);
    next_machine_write_nextreg(&next, 3, 8);
    next_machine_write_nextreg(&next, 3, 0xA0);
    next_machine_write_port(&next, 0x3FFD, 3);
    CHECK(next.port_7ffd == 3);
    next_machine_write_port(&next, 0x1FFD, 4);
    CHECK(next.port_1ffd == 4 && next.port_7ffd == 3);
    next_machine_write_nextreg(&next, 3, 0xB0);
    next_machine_write_port(&next, 0x3FFD, 6);
    CHECK(next.port_7ffd == 3);
    next_machine_write_port(&next, 0x7FFD, 5);
    CHECK(next.port_7ffd == 5);
    next_machine_write_nextreg(&next, 0x82, 0);
    next_machine_write_port(&next, 0x7FFD, 0x26);
    next_machine_write_port(&next, 0x1FFD, 1);
    next_machine_write_port(&next, 0xDFFD, 1);
    CHECK(next.port_7ffd == 5 && next.port_1ffd == 4 && !next.port_dffd && !next.paging_locked);
    for (unsigned mode = 1; mode <= 4; ++mode) {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 3, (uint8_t)(0x82 | (mode << 4)));
        next_machine_write_nextreg(&next, 0x82, 0xFD);
        next_machine_write_port(&next, 0x7FFD, 0x27);
        CHECK(!next.port_7ffd && !next.paging_locked);
        next_machine_write_nextreg(&next, 0x82, 0xFF);
        next_machine_write_port(&next, 0x7FFD, 0x27);
        CHECK(next.port_7ffd == 0x27 && next.paging_locked);
        next_machine_write_port(&next, 0x7FFD, 0);
        CHECK(next.port_7ffd == 0x27);
    }
    next_machine_reset(&next);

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

    /* Centre channel sums full into both sides (turbosound.vhd):
       channel B alone reaches full level on both sides in ABC mode. */
    {
        AudioCapture capture = {0};
        next_machine_reset(&next);
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next_machine_write_nextreg(&next, 0x08, 0x10); /* speaker on, ABC, no DAC */
        next_machine_write_port(&next, 0xFFFD, 7);
        next_machine_write_port(&next, 0xBFFD, 0x3F);
        next_machine_write_port(&next, 0xFFFD, 9);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_exec_frame(&next);
        CHECK(capture.peak[0] > 0.17f && capture.peak[1] > 0.17f);
    }
    /* Mono mode is the full three-channel sum on both sides. */
    {
        AudioCapture capture = {0};
        next_machine_reset(&next);
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next_machine_write_nextreg(&next, 0x08, 0x10);
        next_machine_write_nextreg(&next, 0x09, 0x20); /* PSG0 mono */
        next_machine_write_port(&next, 0xFFFD, 7);
        next_machine_write_port(&next, 0xBFFD, 0x3F);
        next_machine_write_port(&next, 0xFFFD, 8);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_write_port(&next, 0xFFFD, 9);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_write_port(&next, 0xFFFD, 10);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_exec_frame(&next);
        CHECK(capture.peak[0] > 0.5f && capture.peak[1] > 0.5f);
    }
    /* Beeper diversion: excluded from the main mix only when $06.6 and
       $08.4 are both set (beep_spkr_excl in zxnext.vhd). */
    for (unsigned divert = 0; divert < 2; ++divert)
    {
        for (unsigned speaker = 0; speaker < 2; ++speaker)
        {
            AudioCapture capture = {0};
            next_machine_reset(&next);
            next_machine_configure_audio(&next,
                (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
            next_machine_write_nextreg(&next, 0x06, (uint8_t)(0xA0 | (divert ? 0x40 : 0)));
            next_machine_write_nextreg(&next, 0x08, speaker ? 0x10 : 0x00);
            next_machine_write_port(&next, 0xFE, 0x10); /* beeper on */
            next_machine_exec_frame(&next);
            if (divert && speaker)
            {
                CHECK(capture.peak[0] == 0.0f && capture.peak[1] == 0.0f);
            }
            else
            {
                CHECK(capture.peak[0] > 0.05f || capture.peak[1] > 0.05f);
            }
        }
    }
    /* Writing $06 without changing the PSG flavour bit must not
       retrigger running envelopes (FPGA muxes tables combinationally). */
    {
        AudioCapture capture = {0};
        next_machine_reset(&next);
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next_machine_write_port(&next, 0xFFFD, 7);
        next_machine_write_port(&next, 0xBFFD, 0x3F);
        next_machine_write_port(&next, 0xFFFD, 8);
        next_machine_write_port(&next, 0xBFFD, 0x10);
        next_machine_write_port(&next, 0xFFFD, 11);
        next_machine_write_port(&next, 0xBFFD, 0xFF);
        next_machine_write_port(&next, 0xFFFD, 12);
        next_machine_write_port(&next, 0xBFFD, 0xFF);
        next_machine_write_port(&next, 0xFFFD, 13);
        next_machine_write_port(&next, 0xBFFD, 0x08);
        next_machine_exec_frame(&next);
        const uint32_t env_counter = next.ay[0].env.counter;
        const uint8_t env_state = next.ay[0].env.shape_state;
        const uint8_t env_step = next.ay[0].env.shape_counter;
        CHECK(env_counter > 1000);
        next_machine_write_nextreg(&next, 0x06, 0xE0); /* toggle bit 6 only */
        CHECK(next.ay[0].env.counter == env_counter);
        CHECK(next.ay[0].env.shape_state == env_state);
        CHECK(next.ay[0].env.shape_counter == env_step);
    }
    /* Soft reset clears AY registers/select/pan and the beeper latch. */
    {
        AudioCapture capture = {0};
        next_machine_reset(&next);
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next_machine_write_nextreg(&next, 0x08, 0x12); /* TurboSound */
        next_machine_write_port(&next, 0xFFFD, 0xDE); /* select AY1, pan = 2 */
        next_machine_write_port(&next, 0xFFFD, 8);
        next_machine_write_port(&next, 0xBFFD, 15);
        next_machine_write_port(&next, 0xFE, 0x18); /* MIC + beeper on */
        CHECK(next.selected_ay == 1 && next.ay[1].reg[8] == 15);
        CHECK(next.beeper.state == 1 && next.mic_level);
        next_machine_write_nextreg(&next, 0x02, 0x01); /* soft reset */
        CHECK(next.selected_ay == 0);
        CHECK(next.ay[1].reg[8] == 0 && next.ay[1].reg[7] == 0xFF);
        CHECK(next.ay_pan[1] == 3);
        CHECK(next.beeper.state == 0 && !next.mic_level);
    }
    /* Guest hard reset preserves the audio bits of $06/$08/$09 and $11
       (only hotkey bits 7/5, $08 bit 6 and $09 sprite-tie are forced). */
    {
        next_machine_reset(&next);
        next_machine_write_nextreg(&next, 0x06, 0x61); /* divert + AY flavour */
        next_machine_write_nextreg(&next, 0x08, 0x38); /* stereo/speaker/DAC */
        next_machine_write_nextreg(&next, 0x09, 0x20); /* mono PSG0 */
        next_machine_write_nextreg(&next, 0x11, 3);
        next_machine_write_nextreg(&next, 0x02, 0x02); /* hard reset */
        CHECK(next_machine_read_nextreg(&next, 0x06) == 0xE1);
        CHECK((next_machine_read_nextreg(&next, 0x08) & 0x38) == 0x38);
        CHECK((next_machine_read_nextreg(&next, 0x09) & 0x20) == 0x20);
        CHECK(next_machine_read_nextreg(&next, 0x11) == 3);
        CHECK(next.ay[0].type == AY38910_TYPE_8912);
    }
    next_machine_discard(&next);
}

static void next_sd_command(NextMachine *next, uint8_t command);

static void pi_i2s_send_bit(NextMachine *next, bool bck, bool ws, bool sd)
{
    const uint32_t levels = (bck ? (1u << 18) : 0) | (ws ? (1u << 19) : 0) |
                            (sd ? (1u << 21) : 0);
    next_machine_set_pi_inputs(next, (1u << 18) | (1u << 19) | (1u << 21), levels);
}

static void pi_i2s_send_frame(NextMachine *next, int value, bool ws)
{
    const uint16_t bits = (uint16_t)(value & 0x1FFF);
    for (int bit = 12; bit >= 0; --bit)
    {
        const bool sd = (bits >> bit) & 1;
        pi_i2s_send_bit(next, false, ws, sd);
        pi_i2s_send_bit(next, true, ws, sd);
        pi_i2s_send_bit(next, false, ws, sd);
    }
}

static void test_next_pi_i2s(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error)))
    {
        CHECK(false);
        return;
    }

    /* Reset readbacks: $A2 reads 0x02, Pi levels centre, $2D reads 0. */
    next_machine_reset(&next);
    CHECK(next_machine_read_nextreg(&next, 0xA2) == 0x02);
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 0x80);
    CHECK(next_machine_read_nextreg(&next, 0x2E) == 0x80);
    CHECK(next_machine_read_nextreg(&next, 0x2D) == 0x00);
    next_machine_write_nextreg(&next, 0xA2, 0xFF);
    CHECK(next_machine_read_nextreg(&next, 0xA2) == 0xDF);

    /* DAC writes are independent of the Pi level readbacks. */
    next_machine_write_nextreg(&next, 0xA2, 0x00);
    next_machine_write_nextreg(&next, 0x08, 0x18); /* DACs on */
    next_machine_write_nextreg(&next, 0x2C, 0x40);
    CHECK(next.dac[1] == 0x40);
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 0x80);

    /* RX decode: L=-4096 -> 0, R=+4095 -> 1023, packed readback. */
    next_machine_write_nextreg(&next, 0xA2, 0xD0); /* enL+enR+inout (SD=GPIO21) */
    /* The FPGA commits the finished frame into the channel named by
       the new WS level (i2s_receive LR load), so the WS=1 frame lands
       in R and the WS=0 frame in L. */
    pi_i2s_send_frame(&next, -4096, true);
    pi_i2s_send_frame(&next, 4095, false);
    pi_i2s_send_frame(&next, 0, true); /* commits the 4095 frame into L */
    CHECK(next.pi_i2s_raw_l == 1023);
    CHECK(next.pi_i2s_raw_r == 0);
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 0xFF);
    CHECK(next_machine_read_nextreg(&next, 0x2E) == 0x00);
    CHECK(next_machine_read_nextreg(&next, 0x2D) == 0x00);

    /* Shared low-bits latch ordering: $2E overwrites $2C's latch. */
    pi_i2s_send_frame(&next, 683, false); /* commits 0 frame into R */
    pi_i2s_send_frame(&next, -4096, true); /* commits 683 frame into L -> 597 */
    CHECK(next.pi_i2s_raw_l == 597);
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 149);
    CHECK(next_machine_read_nextreg(&next, 0x2E) == 0x80); /* R=512 */
    CHECK(next_machine_read_nextreg(&next, 0x2D) == 0x00);

    /* Mute and single-side substitution. */
    next_machine_write_nextreg(&next, 0xA2, 0xD8); /* + muteL */
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 0x80);
    next_machine_write_nextreg(&next, 0xA2, 0x90); /* enL only (+inout) */
    CHECK(next_machine_read_nextreg(&next, 0x2C) ==
          next_machine_read_nextreg(&next, 0x2E));
    next_machine_write_nextreg(&next, 0xA2, 0xD0);

    /* EAR mode: mixer/readback centre, hysteresis follows raw tops. */
    next_machine_write_nextreg(&next, 0xA2, 0xD1); /* + EAR bit */
    CHECK(next_machine_read_nextreg(&next, 0x2C) == 0x80);
    pi_i2s_send_frame(&next, 4095, true);
    pi_i2s_send_frame(&next, 4095, false);
    pi_i2s_send_frame(&next, -4096, true); /* commits L=+4095 */
    CHECK(next.pi_fe_ear);
    pi_i2s_send_frame(&next, -4096, false); /* commits R=+4095 */
    pi_i2s_send_frame(&next, -4096, true); /* commits L=-4096 */
    pi_i2s_send_frame(&next, 0, false); /* commits R=-4096 */
    CHECK(!next.pi_fe_ear);
    next_machine_write_nextreg(&next, 0xA2, 0xD0);

    /* GPIO18-21 override while enabled (bank 2 = $9A). */
    next_machine_write_nextreg(&next, 0x92, 0x3C);
    next_machine_write_nextreg(&next, 0x9A, 0x3C);
    next_machine_set_pi_inputs(&next, (1u << 18) | (1u << 20) | (1u << 21),
                               (1u << 18) | (1u << 21));
    /* TX shift register has shifted to zero: BCK=1 in, WS=0 in,
       GPIO20=TX(0), GPIO21=input(1) with inout=1. */
    CHECK((next_machine_read_nextreg(&next, 0x9A) & 0x3C) == 0x24);
    next_machine_write_nextreg(&next, 0xA2, 0xC0); /* inout=0: TX on GPIO21 */
    CHECK((next_machine_read_nextreg(&next, 0x9A) & 0x3C) == 0x04);

    /* TX: at the falling edge after a WS boundary the R channel loads
       (WS=1); with tx_r=0 the TX data bit on GPIO21 must fall to 0. */
    next_machine_write_nextreg(&next, 0xA2, 0xC0);
    pi_i2s_send_frame(&next, 0, false); /* prime ws_d=0, end BCK low */
    next.pi_i2s_tx_l = 4095;
    next.pi_i2s_tx_r = 0;
    pi_i2s_send_bit(&next, false, true, false);
    pi_i2s_send_bit(&next, true, true, false);
    pi_i2s_send_bit(&next, false, true, false);
    CHECK((next_machine_read_nextreg(&next, 0x9A) & 0x20) == 0);

    /* Mixer contribution: raw L=1023 adds (1023-512)/2048 to the left. */
    {
        AudioCapture capture = {0};
        next_machine_configure_audio(&next,
            (chips_audio_callback_t){capture_stereo, &capture}, 44100, 16, 0.35f, 0.20f);
        next.pi_i2s_raw_l = 1023;
        next.pi_i2s_raw_r = 512;
        next_machine_write_nextreg(&next, 0x08, 0x10); /* DACs off: Pi is ungated */
        next_machine_write_nextreg(&next, 0xA2, 0xD0);
        next_machine_exec_frame(&next);
        CHECK(capture.peak[0] > 0.2f);
        CHECK(capture.peak[1] < 0.01f);
    }

    /* Soft reset clears $A2 and the decoder. */
    next_machine_write_nextreg(&next, 0x02, 0x01);
    CHECK(next_machine_read_nextreg(&next, 0xA2) == 0x02);
    CHECK(next.pi_i2s_raw_l == 512 && next.pi_i2s_raw_r == 512);
    CHECK(!next.pi_fe_ear);
    next_machine_discard(&next);
}

/* Hard-reset latch clearing, SD deselect behaviour, and crafted-state
   rejection in next_state_restore. */
static void test_next_reset_and_restore_guards(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error)))
    {
        CHECK(false);
        return;
    }

    /* F1: frame-int disable and MIC latch do not survive hard reset. */
    next_machine_write_nextreg(&next, 0x22, 0x04);
    CHECK(next.frame_int_disabled);
    next_machine_write_port(&next, 0xFE, 0x08); /* MIC on */
    CHECK(next.mic_level);
    next_machine_write_nextreg(&next, 0x02, 0x02); /* hard reset */
    CHECK(!next.frame_int_disabled);
    CHECK(!next.mic_level);

    /* F2: a multi-block read does not survive deselect. */
    {
        static const char *path = "build/tests/next-sd-multi.img";
        uint8_t sector[512];
        FILE *image = fopen(path, "wb");
        CHECK(image != NULL);
        if (image != NULL)
        {
            memset(sector, 0xA5, sizeof(sector));
            CHECK(fwrite(sector, 1, sizeof(sector), image) == sizeof(sector));
            CHECK(fwrite(sector, 1, sizeof(sector), image) == sizeof(sector));
            CHECK(fwrite(sector, 1, sizeof(sector), image) == sizeof(sector));
            CHECK(fclose(image) == 0);
            CHECK(next_sd_open_image(&next.sd_card, path, false, error, sizeof(error)));
            next_machine_write_port(&next, 0xE7, 0xFE);
            next_sd_command(&next, 18);
            for (unsigned i = 0; i < 4; ++i)
                (void)next_machine_read_port(&next, 0xEB);
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
            CHECK(next.sd_card.multi_read);
            next_machine_write_port(&next, 0xE7, 0xFF); /* deselect */
            next_machine_write_port(&next, 0xE7, 0xFE); /* reselect */
            CHECK(!next.sd_card.multi_read);
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
            next_sd_close(&next.sd_card);
        }
    }

    /* F3-F9: crafted checkpoint fields are rejected; a clean capture
       still restores. */
    {
        NextState *state = (NextState *)malloc(next_state_size());
        CHECK(state != NULL);
        if (state != NULL)
        {
            next_machine_reset(&next);
            CHECK(next_state_capture(&next, state));
            CHECK(next_state_restore(&next, state));

            next_state_test_set_field(state, NEXT_STATE_TEST_RASTER_DOTS, 0x80000000u);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            next_state_test_set_field(state, NEXT_STATE_TEST_ROM_BANK, 255);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            next_state_test_set_field(state, NEXT_STATE_TEST_DMA_PENDING_COUNT, 1000);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            next_state_test_set_field(state, NEXT_STATE_TEST_SD_COMMAND_LENGTH, 6);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            next_state_test_set_field(state, NEXT_STATE_TEST_COPPER_PC, 5000);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            next_state_test_set_field(state, NEXT_STATE_TEST_PI_I2S_COUNT, 200);
            CHECK(!next_state_restore(&next, state));
            CHECK(next_state_capture(&next, state));
            CHECK(next_state_restore(&next, state));
            free(state);
        }
    }
    CHECK(!next_state_has_sd(NULL));
    next_machine_set_joystick_mask(&next, 7, 0xFFFF); /* ignored, no crash */
    next_machine_move_mouse(&next, INT_MAX, INT_MIN);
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

static void next_sd_command_arg32(NextMachine *next, uint8_t command, uint32_t argument)
{
    const uint8_t frame[] = {
        (uint8_t)(0x40 | command),
        (uint8_t)(argument >> 24), (uint8_t)(argument >> 16),
        (uint8_t)(argument >> 8), (uint8_t)argument
    };
    uint8_t crc = 0;
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        next_machine_write_port(next, 0xEB, frame[i]);
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80) ? 0x12 : 0));
    }
    next_machine_write_port(next, 0xEB, crc | 1);
}

static void next_sd_command_arg(NextMachine *next, uint8_t command, uint8_t argument)
{
    next_sd_command_arg32(next, command, argument);
}

static void next_sd_command_bad_crc(NextMachine *next, uint8_t command, uint8_t argument)
{
    const uint8_t frame[] = {(uint8_t)(0x40 | command), 0, 0, 0, argument};
    uint8_t crc = 0;
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        next_machine_write_port(next, 0xEB, frame[i]);
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80) ? 0x12 : 0));
    }
    next_machine_write_port(next, 0xEB, (uint8_t)((crc | 1) ^ 0x02));
}

static void next_sd_command(NextMachine *next, uint8_t command)
{
    next_sd_command_arg(next, command, 0);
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

static void test_next_divmmc_automap_ram(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        next_machine_reset(&next);
        next.config_mode = false;
        next.rom_loaded = true;
        next.rom_bank = 3;
        next_machine_write_nextreg(&next, 0x50, mode == 1 ? 0xFF : 2);
        next_machine_write_nextreg(&next, 0x0A, 0x10);
        next_machine_write_nextreg(&next, 0xB8, 2);
        next_machine_write_nextreg(&next, 0xB9, mode == 2 ? 2 : 0);
        next_machine_write_nextreg(&next, 0xBA, 0);
        /* Delayed entry at $0008. HALT on either side of the mapping. */
        next.ram[2 * NEXT_MMU_SLOT_SIZE + 8] = 0;
        next.ram[2 * NEXT_MMU_SLOT_SIZE + 9] = 0x76;
        next.rom[3 * NEXT_NEX_BANK_SIZE + 8] = 0;
        next.rom[3 * NEXT_NEX_BANK_SIZE + 9] = 0x76;
        next.divmmc_rom[9] = 0x76;
        next.cpu_pins = z80_prefetch(&next.cpu, 8);
        next_machine_exec_frame(&next);
        CHECK(next.divmmc_automap == (mode != 0));
    }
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
    CHECK(next_machine_read_port(&next, 0xFADF) == 0xFD); /* wheel is cumulative */
    next_machine_write_nextreg(&next, 0x0A, 0x19);
    CHECK(next_machine_read_port(&next, 0xFADF) == 0xFE);

    next_machine_set_joystick_mask(&next, 0, 0x81);
    next_machine_set_joystick_mask(&next, 1, 0x64);
    next_machine_write_nextreg(&next, 0x05, 0x43);
    CHECK(next_machine_read_port(&next, 0x001F) == 1); /* Next Kempston ports read active-high. */
    CHECK(next_machine_read_port(&next, 0x0037) == 0x24);
    next_machine_write_nextreg(&next, 0x05, 0x6B);
    CHECK(next_machine_read_port(&next, 0x001F) == 0x81);
    CHECK(next_machine_read_port(&next, 0x0037) == 0x64);
    /* $0B I/O mode exposes raw pins only: MD A/START bits read clear. */
    next_machine_write_nextreg(&next, 0x0B, 0xFF);
    CHECK(next_machine_read_nextreg(&next, 0x0B) == 0xB1);
    CHECK(next_machine_read_port(&next, 0x001F) == 0x01);
    CHECK(next_machine_read_port(&next, 0x0037) == 0x24);
    next_machine_write_nextreg(&next, 0x0B, 0x01);
    CHECK(next_machine_read_port(&next, 0x001F) == 0x81);
    /* $DF aliases joystick 1 only with the mouse disabled (bit 13 clear)
       and the $DF DAC/alias enable (bit 23) set. */
    CHECK(next_machine_read_port(&next, 0x00DF) == 0xFF);
    next_machine_write_nextreg(&next, 0x83, 0xDF);
    CHECK(next_machine_read_port(&next, 0x00DF) == 0x81);
    next_machine_write_nextreg(&next, 0x84, 0x7F);
    CHECK(next_machine_read_port(&next, 0x00DF) == 0xFF);
    next_machine_write_nextreg(&next, 0x84, 0xFF);
    next_machine_write_nextreg(&next, 0x83, 0xFF);
    /* Mode 111 is per-stick user-defined keys, stored and read back
       verbatim (pin I/O mode is $0B). Here joy1=111 UDK, joy2=010
       Cursor, so neither joystick port is decoded and both read 0xFF,
       while the Cursor stick still generates its keys (down = '6'). */
    next_machine_write_nextreg(&next, 0x05, 0xED);
    CHECK(next_machine_read_nextreg(&next, 0x05) == 0xED);
    CHECK(next_machine_read_port(&next, 0x001F) == 0xFF);
    CHECK(next_machine_read_port(&next, 0x0037) == 0xFF);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 0x10) == 0);
    next_machine_write_nextreg(&next, 0x05, 0x63); /* joy1=Kempston1, joy2=MD2 */
    CHECK(next_machine_read_port(&next, 0x001F) == 1);
    next_machine_write_nextreg(&next, 0x05, 0x71);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 4) == 0); /* Sinclair 1 down is 8. */
    next_machine_write_nextreg(&next, 0x05, 0xF9);
    next_machine_write_nextreg(&next, 0x28, 0x80);
    next_machine_write_nextreg(&next, 0x29, 0);
    next_machine_write_nextreg(&next, 0x2B, 0x08); /* Right presses A. */
    CHECK((next_machine_read_port(&next, 0xFDFE) & 1) == 0);
    /* $0B I/O mode also suppresses keyboard-type joystick readings. */
    next_machine_write_nextreg(&next, 0x05, 0x71);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 4) == 0);
    next_machine_write_nextreg(&next, 0x0B, 0x81);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 4) != 0);
    next_machine_write_nextreg(&next, 0x0B, 0x01);
    CHECK((next_machine_read_port(&next, 0xEFFE) & 4) == 0);
    /* $B2 order is X,Z,Y,MODE per pad (FPGA JOY(10:8) & JOY(11)). */
    next_machine_set_joystick_mask(&next, 0, 1u << 10); /* left X */
    next_machine_set_joystick_mask(&next, 1, 1u << 11); /* right MODE */
    CHECK(next_machine_read_nextreg(&next, 0xB2) == 0x18);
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
    next_machine_write_memory(&next, 0x8001, 0x76); /* HALT */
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

/* Copper $63 16-bit writes: MSB first, committed atomically on the
   second write, pointer auto-incrementing per write. */
static void test_next_copper_data16(void)
{
    static NextMachine next;
    char error[256];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_write_nextreg(&next, 0x61, 0);
    next_machine_write_nextreg(&next, 0x62, 0);
    next_machine_write_nextreg(&next, 0x63, 0x14); /* MOVE $14 */
    next_machine_write_nextreg(&next, 0x63, 0x42); /* value 0x42 */
    next_machine_write_nextreg(&next, 0x63, 0x00); /* NOOP */
    next_machine_write_nextreg(&next, 0x63, 0x00);
    next_machine_write_nextreg(&next, 0x62, 0x40); /* start from zero */
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_nextreg(&next, 0x14) == 0x42);
    next_machine_discard(&next);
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

    /* Block length zero transfers exactly one byte (dma.vhd completes the
       first byte before comparing the counter against the length). */
    {
        static const uint8_t zero_length[] = {
            0xC3, 0x7D, 0x00, 0x90, 0, 0, 0x14, 0x10, 0xAD, 0x00, 0xA0, 0xCF, 0x87
        };
        next_machine_write_memory(&next, 0x9000, 0x71);
        next_machine_write_memory(&next, 0x9001, 0x93);
        next_machine_write_memory(&next, 0xA000, 0xEE);
        next_machine_write_memory(&next, 0xA001, 0xEE);
        next_dma_program(&next, 0x6B, zero_length, sizeof(zero_length));
        next_machine_exec_frame(&next);
        CHECK(next_machine_read_memory(&next, 0xA000) == 0x71);
        CHECK(next_machine_read_memory(&next, 0xA001) == 0xEE);
    }

    /* DDMA/base-DMA corner cases against dma.vhd. */
    {
        /* R5 auto-restart decodes only 10xx xx10 with bits 2:0 = 010:
           $E2 must not enable it, $A2 must. */
        static const uint8_t one_byte[] = {
            0xC3, 0x7D, 0x00, 0x90, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x00, 0xA0, 0xCF, 0x87
        };
        next_machine_reset(&next);
        next_machine_write_memory(&next, 0x9000, 0x71);
        next_machine_write_memory(&next, 0xA000, 0xEE);
        next_dma_program(&next, 0x6B, one_byte, sizeof(one_byte));
        next_machine_write_port(&next, 0x6B, 0xE2); /* not an R5 decode */
        next.ticks += 1000;
        next_dma_step(&next, next.ticks);
        CHECK(next.dma.counter == 1 && !next.dma.active_burst);
        CHECK(next_machine_read_memory(&next, 0xA000) == 0x71);
        /* Status T bit clears once the DMA is idle again. */
        next_machine_write_port(&next, 0x6B, 0xBF);
        CHECK((next_machine_read_port(&next, 0x6B) & 1) == 0);
        next_dma_program(&next, 0x6B, one_byte, sizeof(one_byte));
        next_machine_write_port(&next, 0x6B, 0xA2); /* genuine R5 enable */
        next.ticks += 1000;
        next_dma_step(&next, next.ticks);
        CHECK(next.dma.active_burst); /* auto-restarted */
        next_machine_write_port(&next, 0x6B, 0x83);

        /* Wedged by an R4 header with bit 4 and no following B bytes:
           $C3 does not recover it (only a machine reset does). */
        next_machine_reset(&next);
        next_machine_write_port(&next, 0x6B, 0x91);
        CHECK(next.dma.wedged);
        next_machine_write_port(&next, 0x6B, 0xC3);
        CHECK(next.dma.wedged);
        next_machine_reset(&next);
        CHECK(!next.dma.wedged);

        /* Live block-length shorten mid-burst and $CF reload. */
        static const uint8_t burst32[] = {
            0xC3, 0x7D, 0x00, 0x90, 0x20, 0x00, 0x14, 0x10, 0xCD, 0x00, 0xA0, 0xCF, 0x87
        };
        next_machine_reset(&next);
        for (unsigned i = 0; i < 6; ++i)
        {
            next_machine_write_memory(&next, (uint16_t)(0x9000 + i), (uint8_t)(0x10 + i));
            next_machine_write_memory(&next, (uint16_t)(0xA000 + i), 0xEE);
        }
        next_dma_program(&next, 0x6B, burst32, sizeof(burst32));
        next.ticks += 14; /* two 7-cycle bytes (A=4,B=3) */
        next_dma_step(&next, next.ticks);
        CHECK(next.dma.counter == 2);
        next_machine_write_port(&next, 0x6B, 0xBF);
        CHECK((next_machine_read_port(&next, 0x6B) & 1) == 1); /* T mid-block */
        next_machine_write_port(&next, 0x6B, 0x25); /* R0: len-low follows */
        next_machine_write_port(&next, 0x6B, 0x04); /* shorten to 4 */
        next.ticks += 1000;
        next_dma_step(&next, next.ticks);
        CHECK(next.dma.counter == 4);
        CHECK(next_machine_read_memory(&next, 0xA000) == 0x10);
        CHECK(next_machine_read_memory(&next, 0xA003) == 0x13);
        CHECK(next_machine_read_memory(&next, 0xA004) == 0xEE);

        /* Transfers to/from the DMA command port itself are suppressed
           while the DMA owns the bus. */
        static const uint8_t to_dma_port[] = {
            0xC3, 0x7D, 0x00, 0x90, 0x02, 0x00, 0x14, 0x10, 0x08, 0xCD, 0x6B, 0x00, 0xCF, 0x87
        };
        next_machine_reset(&next);
        next_machine_write_memory(&next, 0x9000, 0xC3);
        next_machine_write_memory(&next, 0x9001, 0x91);
        next_dma_program(&next, 0x6B, to_dma_port, sizeof(to_dma_port));
        next.ticks += 1000;
        next_dma_step(&next, next.ticks);
        CHECK(next.dma.counter == 2);
        CHECK(!next.dma.wedged);
        CHECK(next.dma.active_burst == false);
    }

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

/* Regression checks for the 2026 audit fixes: Multiface OUT page-out,
   divMMC mapram writes, screen BRAM shadows, hard-reset AY flavour
   and AY I/O-port readback pin semantics. */
static void test_next_audit_regressions(void)
{
    static NextMachine next;
    char error[128];
    if (!next_machine_init(&next, error, sizeof(error)))
    {
        CHECK(false);
        return;
    }

    /* Multiface: NMI pages it in; an OUT to the disable port (0xBF for
       the default +3 model in $0A) hides it (software cannot page it
       back in) but the unmap completes at the handler RETN, because MF
       code fetches RETN from MF ROM after the OUT. */
    next_machine_write_nextreg(&next, 0x06,
                               (uint8_t)(next.nextregs[0x06] | 0x08));
    next_machine_press_nmi(&next);
    for (unsigned frame = 0; frame < 3 && !next.multiface_paged; ++frame)
        next_machine_exec_frame(&next);
    CHECK(next.multiface_paged);
    next_machine_write_port(&next, 0x00BF, 0);
    CHECK(next.multiface_invisible);
    CHECK(next.multiface_paged); /* unmaps at RETN, not on OUT */
    (void)next_machine_read_port(&next, 0x003F);
    CHECK(next.multiface_invisible);

    /* Leave the Multiface overlay before exercising divMMC. */
    next_machine_reset(&next);
    next.loader_active = false;
    next.divmmc_rom[0x1234] = 0x33;
    next_machine_write_port(&next, 0xE3, 0xC3);
    next_machine_write_memory(&next, 0x3234, 0x5A);
    CHECK(next_machine_read_memory(&next, 0x1234) == 0x33);
    next_machine_write_port(&next, 0xE3, 0x03);
    CHECK(next_machine_read_port(&next, 0xE3) == 0x43);
    next.divmmc_automap = true;
    next_machine_write_memory(&next, 0x1234, 0x11);
    next_machine_write_memory(&next, 0x3234, 0x22);
    CHECK(next_machine_read_memory(&next, 0x1234) == 0x5A);
    CHECK(next_machine_read_memory(&next, 0x3234) == 0x5A);
    next_machine_write_port(&next, 0xE3, 0x02);
    next_machine_write_memory(&next, 0x3234, 0x44);
    CHECK(next_machine_read_memory(&next, 0x3234) == 0x44);
    CHECK(next_machine_read_memory(&next, 0x1234) == 0x5A);
    next_machine_write_nextreg(&next, 0x09, 0x08);
    CHECK(next_machine_read_port(&next, 0xE3) == 0x02);
    CHECK(next_machine_read_memory(&next, 0x1234) == 0x33);

    /* Config and Layer 2 bypass the bank 5 and half-bank 7 BRAM shadows. */
    next_machine_reset(&next);
    for (unsigned page = 10; page <= 15; ++page)
    {
        const uint16_t address = (uint16_t)(0x100 + (page & 1) * 0x2000);
        const bool shadow = page == 10 || page == 11 || page == 14;
        next_machine_write_nextreg(&next, 0x52, (uint8_t)page);
        next_machine_write_memory(&next, 0x4100, 0x5A);
        next_machine_write_nextreg(&next, 4, (uint8_t)(0x10 + page / 2));
        next_machine_write_memory(&next, address, 0xA6);
        CHECK(next_machine_read_memory(&next, 0x4100) == (shadow ? 0x5A : 0xA6));
        CHECK(next_machine_read_sram(&next, 0x40000u + page * 0x2000u + 0x100u) == 0xA6);
    }
    next_machine_write_nextreg(&next, 3, 0x92);
    next_machine_write_nextreg(&next, 0x12, 5);
    next_machine_write_port(&next, 0x123B, 5);
    CHECK(next_machine_read_memory(&next, 0x0100) == 0xA6);
    next_machine_write_memory(&next, 0x0100, 0x39);
    next_machine_write_nextreg(&next, 0x52, 10);
    CHECK(next_machine_read_memory(&next, 0x4100) == 0x5A);
    CHECK(next_machine_read_memory(&next, 0x0100) == 0x39);

    /* Hard reset reloads $06=0xA0 (YM flavour) even if software had
       selected the 8912 flavour before the reset. */
    next_machine_write_nextreg(&next, 0x06, 0xA1);
    next_machine_reset(&next);
    CHECK(next.nextregs[0x06] == 0xA0);
    CHECK(next.ay[0].type == AY38910_TYPE_YM2149);

    /* AY I/O port readback follows pin semantics: input mode returns
       the (tied-high) pins, output mode returns latch AND pins. */
    ay38910_set_addr_latch(&next.ay[0], AY38910_REG_IO_PORT_A);
    ay38910_set_register(&next.ay[0], AY38910_REG_IO_PORT_A, 0x55);
    ay38910_set_register(&next.ay[0], AY38910_REG_ENABLE, 0x00);
    CHECK(next_machine_read_port(&next, 0xBFFD) == 0xFF);
    ay38910_set_register(&next.ay[0], AY38910_REG_ENABLE, 0x40);
    CHECK(next_machine_read_port(&next, 0xBFFD) == 0x55);

    next_machine_discard(&next);
}

static void set_next_sd_crc(NextMachine *next, bool enabled)
{
    next_sd_command_arg(next, 59, enabled ? 1 : 0);
    CHECK(next_machine_read_port(next, 0xEB) == 0xFF);
    CHECK(next_machine_read_port(next, 0xEB) == 0xFF);
    CHECK(next_machine_read_port(next, 0xEB) == 0);
}

static void write_next_sd_zero_block(NextMachine *next, uint8_t token,
                                     uint8_t crc_low, uint8_t expected)
{
    next_machine_write_port(next, 0xEB, token);
    /* An all-zero sector has CRC-16 zero. */
    for (unsigned i = 0; i < 512; ++i) next_machine_write_port(next, 0xEB, 0);
    next_machine_write_port(next, 0xEB, 0);
    next_machine_write_port(next, 0xEB, crc_low);
    CHECK(next_machine_read_port(next, 0xEB) == expected);
    CHECK(next_machine_read_port(next, 0xEB) == 0);
    CHECK(next_machine_read_port(next, 0xEB) == 0xFF);
}

static void check_next_sd_zero_write(NextMachine *next, uint8_t crc_low, uint8_t expected)
{
    next_sd_command(next, 24);
    for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(next, 0xEB);
    write_next_sd_zero_block(next, 0xFE, crc_low, expected);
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
        for (unsigned block = 0; block < 4; ++block) {
            memset(sector, block == 0 ? 0 : 0xFF, sizeof(sector));
            CHECK(fwrite(sector, 1, sizeof(sector), image) == sizeof(sector));
        }
        CHECK(fclose(image) == 0);
        CHECK(next_sd_open_image(cards[slot], paths[slot], true, error, sizeof(error)));
    }
    for (unsigned slot = 0; slot < 2; ++slot) {
        next_machine_write_port(&next, 0xE7, slot == 0 ? 0xFE : 0xFD);
        next_sd_command(&next, 1);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        check_next_sd_zero_write(&next, 1, 0x05);
        set_next_sd_crc(&next, true);
        /* Bad CRC-7 command frames are ignored while checking is enabled. */
        next_sd_command_bad_crc(&next, 1, 0);
        for (unsigned i = 0; i < 3; ++i)
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        /* CMD0 clears CRC checking, so the next bad-CRC frame is accepted. */
        next_sd_command(&next, 0);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x01);
        next_sd_command_bad_crc(&next, 1, 0);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x00);
        set_next_sd_crc(&next, true);
        check_next_sd_zero_write(&next, 1, 0x0B);
        set_next_sd_crc(&next, false);
        check_next_sd_zero_write(&next, 1, 0x05);
        set_next_sd_crc(&next, true);
        next_sd_command(&next, 24);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        next_machine_write_port(&next, 0xEB, 0xFE);
        unsigned packet_crc = 0;
        for (unsigned i = 0; i < sizeof(sector); ++i)
        {
            const uint8_t byte = (uint8_t)(i ^ (slot != 0 ? 0xA5 : 0x5A));
            next_machine_write_port(&next, 0xEB, byte);
            packet_crc ^= (unsigned)byte << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                packet_crc = (packet_crc & 0x8000u) != 0
                    ? ((packet_crc << 1) ^ 0x1021u) : (packet_crc << 1);
            packet_crc &= 0xFFFFu;
        }
        next_machine_write_port(&next, 0xEB, (uint8_t)(packet_crc >> 8));
        next_machine_write_port(&next, 0xEB, (uint8_t)packet_crc);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x05);
        (void)next_machine_read_port(&next, 0xEB);
        (void)next_machine_read_port(&next, 0xEB);
        check_next_sd_zero_write(&next, 1, 0x0B);
        /* CMD25 multi-block writes use one data response per packet. */
        next_sd_command_arg32(&next, 25, 512);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x00);
        write_next_sd_zero_block(&next, 0xFC, 0, 0x05);
        write_next_sd_zero_block(&next, 0xFC, 1, 0x0B);
        next_machine_write_port(&next, 0xEB, 0xFD);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x00);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
    }
    for (unsigned slot = 0; slot < 2; ++slot) {
        next_sd_close(cards[slot]);
        CHECK(next_sd_open_image(cards[slot], paths[slot], false, error, sizeof(error)));
        next_machine_write_port(&next, 0xE7, slot == 0 ? 0xFE : 0xFD);
        next_sd_command(&next, 1);
        for (unsigned i = 0; i < 3; ++i) (void)next_machine_read_port(&next, 0xEB);
        check_next_sd_zero_write(&next, 0, 0x0D);
        next_sd_command_arg32(&next, 25, 512);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x00);
        write_next_sd_zero_block(&next, 0xFC, 0, 0x0D);
        next_machine_write_port(&next, 0xEB, 0xFD);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        CHECK(next_machine_read_port(&next, 0xEB) == 0x00);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
        next_sd_command(&next, 17);
        for (unsigned i = 0; i < 4; ++i) (void)next_machine_read_port(&next, 0xEB);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
        for (unsigned i = 0; i < sizeof(sector); ++i)
            CHECK(next_machine_read_port(&next, 0xEB) == (uint8_t)(i ^ (slot != 0 ? 0xA5 : 0x5A)));
        (void)next_machine_read_port(&next, 0xEB);
        (void)next_machine_read_port(&next, 0xEB);
        next_sd_command_arg32(&next, 17, 512);
        for (unsigned i = 0; i < 4; ++i) (void)next_machine_read_port(&next, 0xEB);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
        for (unsigned i = 0; i < sizeof(sector); ++i)
            CHECK(next_machine_read_port(&next, 0xEB) == 0);
        (void)next_machine_read_port(&next, 0xEB);
        (void)next_machine_read_port(&next, 0xEB);
        next_sd_command_arg32(&next, 17, 1024);
        for (unsigned i = 0; i < 4; ++i) (void)next_machine_read_port(&next, 0xEB);
        CHECK(next_machine_read_port(&next, 0xEB) == 0xFE);
        for (unsigned i = 0; i < sizeof(sector); ++i)
            CHECK(next_machine_read_port(&next, 0xEB) == 0xFF);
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

static void test_next_display_and_irq_registers(void)
{
    static NextMachine next;
    char error[128];
    if (!next_machine_init(&next, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    next_machine_write_nextreg(&next, 3, 0x92);
    next_machine_write_nextreg(&next, 0x68, 0x80);
    next_machine_write_nextreg(&next, 0x70, 0x20);
    next_machine_write_port(&next, 0x123B, 3);
    next_machine_write_memory(&next, 0, 0x12);
    next_machine_write_memory(&next, 256, 0x34);
    next_machine_render_frame(&next);
    CHECK(next.framebuffer_width == 640);
    const uint32_t left = next.framebuffer[2], right = next.framebuffer[3];
    CHECK(left != right && left != next.framebuffer[1]);
    next_machine_write_nextreg(&next, 0x16, 1);
    next_machine_render_frame(&next);
    CHECK(next.framebuffer[0] == left && next.framebuffer[1] == right);
    next_machine_write_nextreg(&next, 0x71, 1);
    next_machine_write_nextreg(&next, 0x16, 63);
    next_machine_render_frame(&next);
    CHECK(next.framebuffer[4] == left && next.framebuffer[5] == right);
    next_machine_write_port(&next, 0x123B, 0x17);
    next_machine_write_nextreg(&next, 0x17, 7);
    next_machine_write_nextreg(&next, 0x22, 7);
    CHECK(next_machine_read_nextreg(&next, 0xC4) == 0x82);
    next_machine_write_nextreg(&next, 0xC4, 1);
    CHECK(next_machine_read_nextreg(&next, 0x22) == 1);
    next_machine_write_nextreg(&next, 0x23, 5);
    next_machine_write_nextreg(&next, 0xC0, 9);
    next_machine_write_nextreg(&next, 2, 1);
    CHECK(next_machine_read_nextreg(&next, 0xC4) == 0x81);
    CHECK(next_machine_read_nextreg(&next, 0xC0) == 0);
    CHECK(next_machine_read_nextreg(&next, 0x22) == 0);
    CHECK(next_machine_read_nextreg(&next, 0x23) == 0);
    CHECK(next_machine_read_port(&next, 0x123B) == 0 && next.layer2_map_offset == 0);
    CHECK(next_machine_read_nextreg(&next, 0x16) == 0 && next_machine_read_nextreg(&next, 0x17) == 0);
    CHECK(next_machine_read_nextreg(&next, 0x70) == 0 && next_machine_read_nextreg(&next, 0x71) == 0);
    CHECK(next_machine_read_nextreg(&next, 0x68) == 0);

    /* Disabled sources remain pollable. Status writes clear only set bits. */
    next_machine_write_nextreg(&next, 0xC4, 0);
    next_machine_write_memory(&next, 0x8000, 0x76);
    next.cpu_pins = z80_prefetch(&next.cpu, 0x8000);
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_nextreg(&next, 0xC8) == 3);
    next_machine_write_nextreg(&next, 0xC8, 2);
    CHECK(next_machine_read_nextreg(&next, 0x20) == 0x40);
    next_machine_write_nextreg(&next, 0xC8, 1);
    CHECK(next_machine_read_nextreg(&next, 0xC8) == 0);
    next.cpu.im = 2;
    next_machine_write_nextreg(&next, 0xC0, 1);
    next_machine_write_nextreg(&next, 0x20, 0x80);
    CHECK(next.raster_pending == 0);
    next_machine_write_nextreg(&next, 0xC4, 2);
    next_machine_write_nextreg(&next, 0x20, 0x80);
    /* Mask further line interrupts while the queued request awaits ACK. */
    next_machine_write_nextreg(&next, 0xC4, 0);
    next_machine_write_nextreg(&next, 0xC8, 2);
    next_machine_exec_frame(&next);
    CHECK(next.raster_pending == 2);
    CHECK(next_machine_read_nextreg(&next, 0x22) == 0x84);
    /* Acknowledge the queued line request through vector $8200. */
    next.cpu.i = 0x82;
    next.cpu.sp = 0xA000;
    next.cpu.hl = 0x9000;
    next_machine_write_memory(&next, 0x8200, 0);
    next_machine_write_memory(&next, 0x8201, 0x81);
    next_machine_write_memory(&next, 0x8100, 0x34); /* INC (HL) */
    next_machine_write_memory(&next, 0x8101, 0xED);
    next_machine_write_memory(&next, 0x8102, 0x4D); /* RETI */
    next_machine_write_memory(&next, 0x8001, 0x76);
    next_machine_write_memory(&next, 0x9000, 0);
    next.cpu.iff1 = next.cpu.iff2 = true;
    next_machine_exec_frame(&next);
    CHECK(next_machine_read_memory(&next, 0x9000) == 1);
    CHECK(next.raster_pending == 0 && next.im2_in_service == 0);
    CHECK(next_machine_read_nextreg(&next, 0x22) == 4);
    next_machine_discard(&next);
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

static void test_next_state(void)
{
    static NextMachine a, b;
    char error[256];
    NextState *state = malloc(next_state_size());
    CHECK(state && next_machine_init(&a, error, sizeof(error)) &&
          next_machine_init(&b, error, sizeof(error)));
    if (state && a.initialized && b.initialized)
    {
        next_machine_exec_frame(&a);
        a.ram[NEXT_RAM_SIZE - 1] = 83;
        next_machine_key_down(&a, 'a');
        a.sprites.pattern[1234] = 91;
        a.copper_state.program[71] = 0x8123;
        a.sd_card.command_length = 2;
        a.dma.cur_a = 1234;
        next_machine_write_nextreg(&a, 0x55, 17);
        CHECK(next_state_capture(&a, state));
        uint32_t preview[50 * 40];
        CHECK(next_state_thumbnail(state, preview));
        CHECK(preview[0] == (a.framebuffer[3 * a.framebuffer_width + a.framebuffer_width / 100] | 0xff000000u));
        b.sd_card.image_size++;
        CHECK(!next_state_restore(&b, state));
        b.sd_card.image_size--;
        ((unsigned char *)state)[0] ^= 1;
        CHECK(!next_state_thumbnail(state, preview));
        CHECK(!next_state_restore(&b, state));
        CHECK(next_state_capture(&a, state));
        CHECK(next_state_restore(&b, state));
        CHECK(kbd_test_lines(&b.keyboard, 0xff) == 0);
        next_machine_key_up(&a, 'a');
        CHECK(b.ram != a.ram && b.ram[NEXT_RAM_SIZE - 1] == 83);
        CHECK(b.cpu.z80n_user_data == &b && b.cpu.pc == a.cpu.pc);
        CHECK(b.sprites.pattern[1234] == 91 && b.copper_state.program[71] == 0x8123);
        CHECK(b.sd_card.command_length == 2 && b.dma.cur_a == 1234 && b.mmu[5] == 17);
        next_machine_exec_frame(&a);
        next_machine_exec_frame(&b);
        CHECK(a.ticks == b.ticks && a.cpu.pc == b.cpu.pc);
        CHECK(!memcmp(a.framebuffer, b.framebuffer, a.framebuffer_width * 256 * sizeof(uint32_t)));
        CHECK(!memcmp(a.ram, b.ram, NEXT_RAM_SIZE));
    }
    if (a.initialized) next_machine_discard(&a);
    if (b.initialized) next_machine_discard(&b);
    free(state);
}

int main(void)
{
    test_next_state();
    test_classic_flash_load();
    test_machine_roms();
    test_snapshot_round_trips();
    test_classic_audio_reconfigure();
    test_szx_uspeech_block();
    test_szx_late_timing();
    test_uninitialised_guards();
    test_classic_video();
    test_classic_live_fetch();
    test_next_serial_hardware();
    test_next_av();
    test_next_pi_i2s();
    test_next_reset_and_restore_guards();
    test_next_peripheral_ports();
    test_next_nmi_button();
    test_next_divmmc_automap_ram();
    test_next_divmmc_automap_exit();
    test_next_input_ports();
    test_next_ctc();
    test_next_copper_data16();
    test_next_blitter();
    test_next_blitter_bus_handoff();
    test_next_sd_slot_persistence();
    test_next_audit_regressions();
    test_next_display_and_irq_registers();
    test_next_turbo_raster();
    test_next_ula_bus();
    test_next_contention();
    test_next_bus_io();
    if (failures == 0)
        puts("Classic and Next video, audio and raster checks passed.");
    return failures != 0;
}
