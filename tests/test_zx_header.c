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

static bool plus3_drive_ready(void *user_data, uint8_t drive)
{
    (void)user_data;
    return drive == 0;
}

static bool plus3_read_test_sector(
    void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t r, uint8_t n,
    uint8_t *buffer, uint32_t capacity, uint32_t *size, uint8_t *st1, uint8_t *st2)
{
    if (drive || c || h || r != 1 || n || capacity < 128) return false;
    memcpy(buffer, user_data, 128);
    *size = 128;
    *st1 = *st2 = 0;
    return true;
}

static bool plus3_write_test_sector(
    void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t r, uint8_t n,
    const uint8_t *buffer, uint32_t size)
{
    if (drive) return false;
    if (buffer == NULL) return size == 0;
    if (c || h || r != 1 || n || size != 128) return false;
    memcpy(user_data, buffer, size);
    return true;
}

static bool plus3_test_id(
    void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t index,
    uint8_t *id_c, uint8_t *id_h, uint8_t *id_r, uint8_t *id_n,
    uint8_t *st1, uint8_t *st2)
{
    (void)user_data;
    if (drive || c || h || index) return false;
    if (id_c) *id_c = 0;
    if (id_h) *id_h = 0;
    if (id_r) *id_r = 1;
    if (id_n) *id_n = 0;
    if (st1) *st1 = 0;
    if (st2) *st2 = 0;
    return true;
}

static bool test_plus3_sector_transfer(void)
{
    static zx_t sys;
    uint8_t sector[128] = {0};
    const uint8_t params[] = {0, 0, 0, 1, 0, 1, 0x2A, 0x80};
    sys.type = ZX_TYPE_PLUS3;
    sys.freq_hz = 3546894;
    sys.disk_user_data = sector;
    sys.disk_ready = plus3_drive_ready;
    sys.disk_read_sector = plus3_read_test_sector;
    sys.disk_write_sector = plus3_write_test_sector;
    sys.disk_sector_id = plus3_test_id;
    for (unsigned pass = 0; pass < 2; ++pass) {
        const bool writing = pass == 0;
        _zx_plus3_fdc_write(&sys, writing ? 0x45 : 0x46);
        for (unsigned i = 0; i < sizeof(params); ++i)
            _zx_plus3_fdc_write(&sys, params[i]);
        for (unsigned i = 0; i < sizeof(sector); ++i) {
            if ((_zx_plus3_fdc_status(&sys) & 0x80) != 0) return false;
            sys.tick_count += _zx_plus3_fdc_byte_ticks(&sys);
            if (_zx_plus3_fdc_status(&sys) != (writing ? 0xB0 : 0xF0)) return false;
            if (writing)
                _zx_plus3_fdc_write(&sys, (uint8_t)(i ^ 0xA5));
            else if (_zx_plus3_fdc_read(&sys) != (uint8_t)(i ^ 0xA5))
                return false;
        }
        if (_zx_plus3_fdc_status(&sys) != 0xD0) return false;
        for (unsigned i = 0; i < 7; ++i) (void)_zx_plus3_fdc_read(&sys);
        if (_zx_plus3_fdc_status(&sys) != 0x80) return false;
    }
    return true;
}

static bool plus3_wp_write_test_sector(
    void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t r, uint8_t n,
    const uint8_t *buffer, uint32_t size)
{
    (void)user_data; (void)drive; (void)c; (void)h; (void)r; (void)n;
    (void)buffer; (void)size;
    return false; /* every write (including the WP probe) fails */
}

static bool plus3_scan_test_id(
    void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t index,
    uint8_t *id_c, uint8_t *id_h, uint8_t *id_r, uint8_t *id_n,
    uint8_t *st1, uint8_t *st2)
{
    (void)user_data;
    if (drive || c || h || index >= 3) return false;
    if (id_c) *id_c = 0;
    if (id_h) *id_h = 0;
    if (id_r) *id_r = (uint8_t)(index + 1);
    if (id_n) *id_n = 0;
    if (st1) *st1 = 0;
    if (st2) *st2 = 0;
    return true;
}

/* Write-protect probe failures report ST1 bit 3 (0x08), and the Scan
   commands compare ID R bytes (equal / low-or-equal / high-or-equal). */
static bool test_plus3_wp_and_scan(void)
{
    static zx_t sys;
    uint8_t sector[128] = {0};
    const uint8_t wparams[] = {0, 0, 0, 1, 0, 1, 0x2A, 0x80};
    memset(&sys, 0, sizeof(sys));
    sys.type = ZX_TYPE_PLUS3;
    sys.freq_hz = 3546894;
    sys.disk_user_data = sector;
    sys.disk_ready = plus3_drive_ready;
    sys.disk_read_sector = plus3_read_test_sector;
    sys.disk_write_sector = plus3_wp_write_test_sector;
    sys.disk_sector_id = plus3_scan_test_id;

    _zx_plus3_fdc_write(&sys, 0x45); /* Write Data */
    for (unsigned i = 0; i < sizeof(wparams); ++i)
        _zx_plus3_fdc_write(&sys, wparams[i]);
    if (_zx_plus3_fdc_read(&sys) != 0x40) return false; /* ST0 */
    if (_zx_plus3_fdc_read(&sys) != 0x08) return false; /* ST1 write-protect */
    if (_zx_plus3_fdc_read(&sys) != 0x00) return false; /* ST2 */
    for (unsigned i = 0; i < 4; ++i) (void)_zx_plus3_fdc_read(&sys);

    struct { uint8_t command, want_r, found_r, st0, st1; } scans[] = {
        {0x11, 2, 2, 0x00, 0x00}, /* Scan Equal */
        {0x11, 9, 9, 0x40, 0x04}, /* Scan Equal: not found */
        {0x19, 2, 1, 0x00, 0x00}, /* Scan Low Or Equal */
        {0x1D, 2, 2, 0x00, 0x00}, /* Scan High Or Equal */
    };
    for (unsigned s = 0; s < sizeof(scans) / sizeof(scans[0]); ++s) {
        const uint8_t params[] = {0, 0, 0, scans[s].want_r, 0, 3, 0x2A, 0x80};
        _zx_plus3_fdc_write(&sys, scans[s].command);
        for (unsigned i = 0; i < sizeof(params); ++i)
            _zx_plus3_fdc_write(&sys, params[i]);
        uint8_t results[7];
        for (unsigned i = 0; i < 7; ++i) results[i] = _zx_plus3_fdc_read(&sys);
        if (results[0] != scans[s].st0 || results[1] != scans[s].st1 ||
            results[2] != 0x00 || results[5] != scans[s].found_r)
            return false;
    }
    return true;
}

static int test_cpu_port_reads(void)
{
    static zx_t sys;
    static uint8_t rom[16384];
    zx_desc_t desc = {0};
    desc.roms.zx48k = (chips_range_t){rom, sizeof(rom)};
    rom[0] = 0xDB; /* IN A,(FF), followed by HALT */
    rom[2] = 0x76;
    for (unsigned phase = 0; phase < 64; ++phase) {
        rom[1] = phase < 16 ? 0xFF : phase < 32 ? 0x7F : 0x1F;
        desc.joystick_type = phase >= 48 ? ZX_JOYSTICKTYPE_KEMPSTON : ZX_JOYSTICKTYPE_NONE;
        uint8_t expected = 0;
        bool read_seen = false;
        zx_init(&sys, &desc);
        zx_joystick(&sys, ZX_JOYSTICK_RIGHT | ZX_JOYSTICK_BTN);
        sys.ram[0][0] = 0x12;
        sys.ram[0][1] = 0x34;
        sys.ram[0][2] = 0x56;
        sys.ram[0][0x1800] = 0x78;
        sys.ram[0][0x1801] = 0x9A;
        sys.ram[0][0x1802] = 0xBC;
        sys.cpu.a = 0;
        sys.frame_tstate = 14328 + phase % 16;
        for (unsigned tick = 0; tick < 20; ++tick) {
            uint8_t bus = _zx_floating_bus_value(&sys);
            sys.pins = _zx_tick(&sys, sys.pins);
            if ((sys.pins & (Z80_IORQ | Z80_RD | Z80_M1)) == (Z80_IORQ | Z80_RD)) {
                expected = phase >= 48 ? ZX_JOYSTICK_RIGHT | ZX_JOYSTICK_BTN : bus;
                read_seen = true;
            }
        }
        if (!read_seen || sys.cpu.a != expected) {
            fprintf(stderr, "CPU floating bus mismatch at phase %u: %02X != %02X\n",
                phase, sys.cpu.a, expected);
            return 11;
        }
        zx_discard(&sys);
    }
    return 0;
}

static int test_asic_port_reads(void)
{
    static zx_t sys;
    static uint8_t rom[16384];
    for (unsigned model = 0; model < 2; ++model) {
        for (unsigned scenario = 0; scenario < 4; ++scenario) {
            const uint8_t program[] = {
                0x3E, 0x0F, /* LD A,0Fh */
                0xDB, scenario == 0 ? 0xFF : 0xFD, /* IN A,(FFh or FDh) */
                0x76
            };
            memcpy(rom, program, sizeof(program));
            zx_desc_t desc = {0};
            desc.type = model == 0 ? ZX_TYPE_PLUS2A : ZX_TYPE_PLUS3;
            desc.roms.zxplus3_0 = desc.roms.zxplus3_1 =
                desc.roms.zxplus3_2 = desc.roms.zxplus3_3 = (chips_range_t){rom, sizeof(rom)};
            zx_init(&sys, &desc);
            sys.memory_paging_disabled = scenario == 2;
            sys.frame_tstate = 14367;
            memset(sys.ram[5], 0x42, sizeof(sys.ram[5]));
            if (scenario == 3) {
                /* A contended write in the border must replace the cached
                   display byte and force bit zero high on readback. */
                const uint8_t write_program[] = {0x3E, 0x68, 0x32, 0x00, 0x40};
                memcpy(sys.rom[0], write_program, sizeof(write_program));
                memcpy(sys.rom[0] + sizeof(write_program), program, sizeof(program));
                sys.frame_tstate += 128;
            }
            zx_exec_ticks(&sys, 42);
            const uint8_t expected = scenario == 1 ? 0x43 : scenario == 3 ? 0x69 : 0xFF;
            if (sys.cpu.a != expected) {
                fprintf(stderr, "ASIC bus model %u scenario %u: %02X != %02X\n",
                    model, scenario, sys.cpu.a, expected);
                return 12;
            }
            zx_discard(&sys);
        }
    }
    return 0;
}

int main(void)
{
    zx_t machine = {0};

    machine.type = ZX_TYPE_48K;
    machine.display_ram_bank = 5;
    machine.ram[5][0x0000] = 0xA5;
    machine.ram[5][0x1800] = 0x5A;
    machine.frame_tstate = 14338;
    if (_zx_floating_bus_value(&machine) != 0xA5)
        return 1;
    machine.ula_timing = ZX_ULA_TIMING_EARLY;
    machine.frame_tstate = 14337;
    if (_zx_floating_bus_value(&machine) != 0xFF)
        return 5;
    machine.ula_timing = ZX_ULA_TIMING_LATE;
    machine.frame_tstate = 14338;
    if (_zx_floating_bus_value(&machine) != 0xFF)
        return 6;
    machine.frame_tstate = 14339;
    if (_zx_floating_bus_value(&machine) != 0xA5)
        return 14;
    machine.ula_timing = ZX_ULA_TIMING_STANDARD;
    machine.frame_tstate = 14338;
    machine.frame_tstate += 1;
    if (_zx_floating_bus_value(&machine) != 0x5A)
        return 2;
    machine.frame_tstate = 14335;
    if (_zx_contention_delay_at(&machine, 14335) != 6)
        return 7;
    machine.ula_timing = ZX_ULA_TIMING_EARLY;
    if (_zx_contention_delay_at(&machine, 14334) != 0 ||
        _zx_contention_delay_at(&machine, 14335) != 6)
        return 8;
    machine.ula_timing = ZX_ULA_TIMING_LATE;
    if (_zx_contention_delay_at(&machine, 14336) != 6)
        return 9;
    machine.ula_timing = ZX_ULA_TIMING_STANDARD;
    machine.frame_tstate = 14338 + 224 * 192;
    if (_zx_floating_bus_value(&machine) != 0xFF)
        return 3;
    machine.timex_video_mode = 1;
    machine.frame_tstate = 14338;
    if (_zx_floating_bus_value(&machine) != 0xFF)
        return 4;
    machine.timex_video_mode = 0;
    machine.ula_timing = ZX_ULA_TIMING_STANDARD;
    for (unsigned model = 0; model < 2; ++model) {
        unsigned start = model ? 14364 : 14338;
        unsigned period = model ? 228 : 224;
        machine.type = model ? ZX_TYPE_128 : ZX_TYPE_48K;
        for (unsigned y = 0; y < 192; ++y) {
            unsigned bitmap = (y / 64) * 2048 + (y % 8) * 256 + ((y / 8) % 8) * 32;
            for (unsigned x = 0; x < 32; ++x) {
                machine.ram[5][bitmap + x] = (uint8_t)(x + 1);
                machine.ram[5][6144 + (y / 8) * 32 + x] = (uint8_t)(x + 65);
            }
            for (unsigned t = 0; t < period; ++t) {
                unsigned col = (t / 8) * 2;
                uint8_t sequence[8] = { (uint8_t)(col + 1), (uint8_t)(col + 65),
                    (uint8_t)(col + 2), (uint8_t)(col + 66), 255, 255, 255, 255 };
                uint8_t expected = t < 128 ? sequence[t % 8] : 255;
                machine.frame_tstate = start + y * period + t;
                if (_zx_floating_bus_value(&machine) != expected) return 10;
            }
        }
    }
    const int ula_result = test_cpu_port_reads();
    if (ula_result != 0)
        return ula_result;
    const int asic_result = test_asic_port_reads();
    if (asic_result != 0)
        return asic_result;
    if (!test_plus3_sector_transfer()) {
        fputs("FAIL: +3 floppy controller sector transfer\n", stderr);
        return 1;
    }
    if (!test_plus3_wp_and_scan()) {
        fputs("FAIL: +3 floppy write-protect status / scan commands\n", stderr);
        return 15;
    }
    puts("ZX ULA, gate-array floating-bus, and +3 floppy checks passed.");
    return 0;
}
