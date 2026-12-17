#define CHIPS_IMPL
#include "chips/chips_common.h"
#include "chips/z80.h"
#include "chips/beeper.h"
#include "chips/ay38910.h"
#include "chips/mem.h"
#include "chips/kbd.h"
#include "chips/clk.h"
#include "systems/zx.h"

#include "spectrum.h"
#include "file_util.h"
#include "szx_inflate.h"
#include "tape.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <malloc.h>

enum
{
    ZX_HOST_KEY_CAPS_SHIFT = 1,
    ZX_HOST_KEY_SYMBOL_SHIFT = 2,
    SNA_HEADER_SIZE = 27,
    SNA_RAM_BANK_SIZE = 0x4000,
    SNA_48K_SIZE = SNA_HEADER_SIZE + (3 * SNA_RAM_BANK_SIZE),
    SNA_128K_BASE_SIZE = SNA_48K_SIZE + 4,
    SNA_128K_SIZE = SNA_128K_BASE_SIZE + (5 * SNA_RAM_BANK_SIZE),
    SNA_128K_DUPLICATE_BANK_SIZE = SNA_128K_BASE_SIZE + (6 * SNA_RAM_BANK_SIZE),
    Z80_V3_HEADER_SIZE = 87,
    Z80_PAGE_HEADER_SIZE = 3,
    SCR_BITMAP_SIZE = 6144,
    SCR_SCREEN_SIZE = 6912,
    SCR_ULAPLUS_SIZE = SCR_SCREEN_SIZE + ZX_ULAPLUS_PALETTE_SIZE,
    SCR_TIMEX_SIZE = SCR_BITMAP_SIZE * 2,
    SCR_TIMEX_ULAPLUS_SIZE = SCR_TIMEX_SIZE + ZX_ULAPLUS_PALETTE_SIZE,
    SCR_HIRES_SIZE = SCR_TIMEX_SIZE + 1,
    SCR_HIRES_ULAPLUS_SIZE = SCR_HIRES_SIZE + ZX_ULAPLUS_PALETTE_SIZE
};

static uint16_t spectrum_read_u16(const uint8_t *data)
{
    return (uint16_t)(data[0] | (data[1] << 8));
}

static void spectrum_write_u16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

static uint32_t spectrum_read_u32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static bool spectrum_disk_read_id(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t index, uint8_t id[4], bool *deleted)
{
    Spectrum *spec = (Spectrum *)user_data;
    uint8_t status = 0;
    const bool found = spec->disk_sector_id != NULL &&
        spec->disk_sector_id(spec->disk_user_data, drive, track, side, index,
                             id, id + 1, id + 2, id + 3, NULL, &status);
    if (deleted != NULL) *deleted = (status & 0x40) != 0;
    return found;
}

static bool spectrum_disk_write_track(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    const Wd1772TrackSector *sectors, unsigned count)
{
    Spectrum *spec = user_data;
    return spec->disk_write_track != NULL &&
           spec->disk_write_track(spec->disk_user_data, drive, track, side, sectors, count);
}

static bool spectrum_disk_sector_position(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, unsigned *index, unsigned *count)
{
    Spectrum *spec = (Spectrum *)user_data;
    if (spec->disk_sector_id == NULL)
        return false;
    *count = 0;
    bool found = false;
    for (unsigned i = 0; i < 256; ++i)
    {
        uint8_t id_track, id_side, id_sector;
        if (!spec->disk_sector_id(spec->disk_user_data, drive, track, side,
                                  (uint8_t)i, &id_track, &id_side, &id_sector,
                                  NULL, NULL, NULL))
            break;
        ++*count;
        if (!found && id_track == track && id_side == side && id_sector == sector)
        {
            *index = i;
            found = true;
        }
    }
    return found;
}

/* Shared WD1772 read shim: surfaces the image sector's deleted-mark
   (ST2 bit 6) and CRC-error (ST1 bit 5) flags to the FDC core. */
static bool spectrum_disk_read_sector_status(
    Spectrum *spec, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, uint8_t *buffer, uint32_t buffer_size, uint32_t *data_size,
    uint8_t *sector_status)
{
    uint8_t st1 = 0;
    uint8_t st2 = 0;
    const bool ok = spec->disk_read_sector != NULL && spec->disk_read_sector(
        spec->disk_user_data, drive, track, side, sector, 0xFF,
        buffer, buffer_size, data_size, &st1, &st2);
    if (sector_status != NULL)
    {
        *sector_status = (uint8_t)(
            ((st2 & 0x40) != 0 ? WD1772_SECTOR_DELETED : 0) |
            ((st1 & 0x20) != 0 ? WD1772_SECTOR_CRC_ERROR : 0));
    }
    return ok;
}

static bool spectrum_plusd_read_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, uint8_t *buffer, uint32_t buffer_size, uint32_t *data_size,
    uint8_t *sector_status)
{
    return spectrum_disk_read_sector_status(
        (Spectrum *)user_data, drive, track, side, sector,
        buffer, buffer_size, data_size, sector_status);
}

static bool spectrum_plusd_write_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, const uint8_t *buffer, uint32_t data_size)
{
    Spectrum *spec = (Spectrum *)user_data;
    return spec->disk_write_sector != NULL && spec->disk_write_sector(
        spec->disk_user_data, drive, track, side, sector, 0xFF,
        buffer, data_size);
}

static uint8_t spectrum_plusd_port_in(void *user_data, uint16_t port)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->plusd_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    /* +D decodes ignore A0 and the high address byte (masked 0x7E). */
    switch ((uint8_t)port & 0x7E) {
        case 0x62: return wd1772_read_register(&spec->plusd_fdc, 0);
        case 0x6A: return wd1772_read_register(&spec->plusd_fdc, 1);
        case 0x72: return wd1772_read_register(&spec->plusd_fdc, 2);
        case 0x7A: return wd1772_read_register(&spec->plusd_fdc, 3);
        case 0x66: return 0;    /* patch port: paging handled by the core */
        case 0x76: return 0x7F; /* printer never busy */
        default: return 0xFF;
    }
}

static void spectrum_plusd_port_out(void *user_data, uint16_t port, uint8_t value)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->plusd_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port & 0x7E) {
        case 0x62: wd1772_write_register(&spec->plusd_fdc, 0, value); break;
        case 0x6A: wd1772_write_register(&spec->plusd_fdc, 1, value); break;
        case 0x72: wd1772_write_register(&spec->plusd_fdc, 2, value); break;
        case 0x7A: wd1772_write_register(&spec->plusd_fdc, 3, value); break;
        case 0x6E:
            /* Bit 0 selects drive 0, bit 1 selects drive 1, bit 7 side. */
            wd1772_set_drive(&spec->plusd_fdc,
                             (value & 0x03) == 0x02 ? 1 : 0,
                             (value >> 7) & 1);
            break;
        default: break;
    }
}

static void spectrum_printer_write(void *user_data, uint8_t value)
{
    Spectrum *spec = (Spectrum *)user_data;
    spec->printer_last_byte = value;
    ++spec->printer_byte_count;
}

static bool spectrum_disciple_read_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, uint8_t *buffer, uint32_t buffer_size, uint32_t *data_size,
    uint8_t *sector_status)
{
    return spectrum_disk_read_sector_status(
        (Spectrum *)user_data, drive, track, side, sector,
        buffer, buffer_size, data_size, sector_status);
}

static bool spectrum_disciple_write_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, const uint8_t *buffer, uint32_t data_size)
{
    Spectrum *spec = (Spectrum *)user_data;
    return spec->disk_write_sector != NULL && spec->disk_write_sector(
        spec->disk_user_data, drive, track, side, sector, 0xFF,
        buffer, data_size);
}

static uint8_t spectrum_disciple_port_in(void *user_data, uint16_t port)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->disciple_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x1B: return wd1772_read_register(&spec->disciple_fdc, 0);
        case 0x5B: return wd1772_read_register(&spec->disciple_fdc, 1);
        case 0x9B: return wd1772_read_register(&spec->disciple_fdc, 2);
        case 0xDB: return wd1772_read_register(&spec->disciple_fdc, 3);
        case 0x1F:
            /* Joystick 1 in Kempston format; bit 6 = printer not busy. */
            return (uint8_t)(0xE0 |
                ((spec->machine.kbd_joymask | spec->machine.joy_joymask) & 0x1F));
        case 0xBB: return 0; /* patch port: paging handled by the core */
        case 0x7B: return 0; /* boot flip-flop read: state handled by the core */
        default: return 0xFF;
    }
}

static void spectrum_disciple_port_out(void *user_data, uint16_t port, uint8_t value)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->disciple_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x1B: wd1772_write_register(&spec->disciple_fdc, 0, value); break;
        case 0x5B: wd1772_write_register(&spec->disciple_fdc, 1, value); break;
        case 0x9B: wd1772_write_register(&spec->disciple_fdc, 2, value); break;
        case 0xDB: wd1772_write_register(&spec->disciple_fdc, 3, value); break;
        /* Bit 0 selects the drive (0 = drive 0), bit 1 the side. The
           density bit is ignored, as in Fuse: MGT images are read by
           sector geometry either way. */
        case 0x1F: wd1772_set_drive(&spec->disciple_fdc,
                                    (value & 1) ? 0 : 1,
                                    (value >> 1) & 1); break;
        default: break;
    }
}

static bool spectrum_beta_read_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, uint8_t *buffer, uint32_t buffer_size, uint32_t *data_size,
    uint8_t *sector_status)
{
    return spectrum_disk_read_sector_status(
        (Spectrum *)user_data, drive, track, side, sector,
        buffer, buffer_size, data_size, sector_status);
}

static bool spectrum_beta_write_sector(
    void *user_data, uint8_t drive, uint8_t track, uint8_t side,
    uint8_t sector, const uint8_t *buffer, uint32_t data_size)
{
    Spectrum *spec = (Spectrum *)user_data;
    return spec->disk_write_sector != NULL && spec->disk_write_sector(
        spec->disk_user_data, drive, track, side, sector, 0xFF,
        buffer, data_size);
}

static uint8_t spectrum_beta_port_in(void *user_data, uint16_t port)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->beta_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x1F: return wd1772_read_register(&spec->beta_fdc, 0);
        case 0x3F: return wd1772_read_register(&spec->beta_fdc, 1);
        case 0x5F: return wd1772_read_register(&spec->beta_fdc, 2);
        case 0x7F: return wd1772_read_register(&spec->beta_fdc, 3);
        case 0xFF: return (uint8_t)(0x3F | wd1772_request_lines(&spec->beta_fdc));
        default: return 0xFF;
    }
}

static void spectrum_beta_port_out(void *user_data, uint16_t port, uint8_t value)
{
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->beta_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x1F: wd1772_write_register(&spec->beta_fdc, 0, value); break;
        case 0x3F: wd1772_write_register(&spec->beta_fdc, 1, value); break;
        case 0x5F: wd1772_write_register(&spec->beta_fdc, 2, value); break;
        case 0x7F: wd1772_write_register(&spec->beta_fdc, 3, value); break;
        case 0xFF:
            if ((value & 4) == 0) wd1772_reset(&spec->beta_fdc);
            spec->beta_fdc.single_density = (value & 0x20) != 0;
            wd1772_set_drive(&spec->beta_fdc, value & 1, (value >> 4) & 1);
            break;
        default: break;
    }
}

static bool spectrum_didaktik_read_sector(void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t r, uint8_t *buffer, uint32_t size, uint32_t *actual, uint8_t *sector_status) {
    return spectrum_disk_read_sector_status(
        (Spectrum *)user_data, drive, c, h, r, buffer, size, actual, sector_status);
}
static bool spectrum_didaktik_write_sector(void *user_data, uint8_t drive, uint8_t c, uint8_t h, uint8_t r, const uint8_t *buffer, uint32_t size) {
    Spectrum *spec = (Spectrum *)user_data;
    return spec->disk_write_sector != NULL && spec->disk_write_sector(
        spec->disk_user_data, drive, c, h, r, 0xFF, buffer, size);
}
static uint8_t spectrum_didaktik_port_in(void *user_data, uint16_t port) {
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->didaktik_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x81: return wd1772_read_register(&spec->didaktik_fdc, 0);
        case 0x83: return wd1772_read_register(&spec->didaktik_fdc, 1);
        case 0x85: return wd1772_read_register(&spec->didaktik_fdc, 2);
        case 0x87: return wd1772_read_register(&spec->didaktik_fdc, 3);
        default: return 0xFF;
    }
}
static void spectrum_didaktik_port_out(void *user_data, uint16_t port, uint8_t value) {
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->didaktik_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    switch ((uint8_t)port) {
        case 0x81: wd1772_write_register(&spec->didaktik_fdc, 0, value); break;
        case 0x83: wd1772_write_register(&spec->didaktik_fdc, 1, value); break;
        case 0x85: wd1772_write_register(&spec->didaktik_fdc, 2, value); break;
        case 0x87: wd1772_write_register(&spec->didaktik_fdc, 3, value); break;
        case 0x89: wd1772_set_drive(&spec->didaktik_fdc, value & 1, (value >> 1) & 1); break;
        default: break;
    }
}

static bool spectrum_opus_read_sector(void *user_data, uint8_t drive, uint8_t track, uint8_t side, uint8_t sector, uint8_t *buffer, uint32_t buffer_size, uint32_t *data_size, uint8_t *sector_status) {
    return spectrum_disk_read_sector_status(
        (Spectrum *)user_data, drive, track, side, sector, buffer, buffer_size, data_size, sector_status);
}
static bool spectrum_opus_write_sector(void *user_data, uint8_t drive, uint8_t track, uint8_t side, uint8_t sector, const uint8_t *buffer, uint32_t data_size) {
    Spectrum *spec = (Spectrum *)user_data;
    return spec->disk_write_sector != NULL && spec->disk_write_sector(spec->disk_user_data, drive, track, side, sector, 0xFF, buffer, data_size);
}
static uint8_t spectrum_opus_memory_read(void *user_data, uint16_t address, bool *handled) {
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->opus_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    *handled = true;
    if (address >= 0x2800 && address < 0x3000) return wd1772_read_register(&spec->opus_fdc, address & 3);
    if (address >= 0x3000 && address < 0x3800) return spec->opus_pia[address & 3];
    *handled = false;
    return 0xFF;
}
static void spectrum_opus_memory_write(void *user_data, uint16_t address, uint8_t value, bool *handled) {
    Spectrum *spec = (Spectrum *)user_data;
    wd1772_sync(&spec->opus_fdc, spec->machine.tick_count,
                (uint32_t)spec->machine.freq_hz);
    *handled = true;
    if (address >= 0x2800 && address < 0x3000) wd1772_write_register(&spec->opus_fdc, address & 3, value);
    else if (address >= 0x3000 && address < 0x3800) {
        spec->opus_pia[address & 3] = value;
        if ((address & 3) == 0 && (spec->opus_pia[2] & 4))
            wd1772_set_drive(&spec->opus_fdc, (value >> 1) & 1, (value >> 4) & 1);
        if ((address & 3) == 2 && (spec->opus_pia[3] & 4))
            spectrum_printer_write(spec, value);
    } else *handled = false;
}

static bool spectrum_snapshot_model_compatible(
    SpectrumModel snapshot_model,
    SpectrumModel current_model)
{
    return snapshot_model == current_model ||
           (snapshot_model == SPECTRUM_MODEL_128K &&
            (current_model == SPECTRUM_MODEL_PLUS2 || current_model == SPECTRUM_MODEL_PENTAGON));
}

/* Reads a ROM file into the provided buffer, rejects files larger than the
   expected maximum size, and pads short reads with 0xFF bytes. */
static bool spectrum_load_file_exact(const char *path, uint8_t *buffer, size_t max_size, size_t *actual_size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
    {
        return false;
    }

    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        return false;
    }
    long size = ftell(file);
    if (size < 0)
    {
        fclose(file);
        return false;
    }
    rewind(file);

    if ((size_t)size > max_size)
    {
        fclose(file);
        return false;
    }
    if (fread(buffer, 1, (size_t)size, file) != (size_t)size)
    {
        fclose(file);
        return false;
    }
    fclose(file);

    if ((size_t)size < max_size)
    {
        memset(buffer + size, 0xFF, max_size - (size_t)size);
    }
    if (actual_size != NULL)
    {
        *actual_size = (size_t)size;
    }
    return true;
}

/* Extracts the target machine model from a `.z80` snapshot header so the
   wrapper can rebuild the emulator for any supported model before loading. */
bool spectrum_detect_snapshot_model_data(
    const uint8_t *data,
    size_t size,
    SpectrumModel *model)
{
    uint16_t additional_length;
    uint8_t hardware_mode;
    uint8_t flags;

    if (data == NULL || model == NULL || size < 30)
    {
        return false;
    }

    uint16_t pc = (uint16_t)(data[6] | (data[7] << 8));
    if (pc != 0)
    {
        *model = SPECTRUM_MODEL_48K;
        return true;
    }

    if (size < 32)
    {
        return false;
    }
    additional_length = spectrum_read_u16(&data[30]);
    if (additional_length < 23 || additional_length > size - 32)
    {
        return false;
    }
    hardware_mode = data[34];
    flags = data[37];

    if (hardware_mode == 7 || hardware_mode == 8)
        *model = SPECTRUM_MODEL_PLUS3;
    else if (hardware_mode == 9 && additional_length >= 54)
        *model = SPECTRUM_MODEL_PENTAGON;
    else if (hardware_mode == 12)
        *model = SPECTRUM_MODEL_PLUS2;
    else if (hardware_mode == 13)
        *model = SPECTRUM_MODEL_PLUS2A;
    else if (additional_length == 23)
    {
        if (hardware_mode <= 1)
            *model = SPECTRUM_MODEL_48K;
        else if (hardware_mode == 3 || hardware_mode == 4)
            *model = SPECTRUM_MODEL_128K;
        else
            return false;
    }
    else if (additional_length >= 54)
    {
        if (hardware_mode == 0 || hardware_mode == 1 || hardware_mode == 3)
            *model = SPECTRUM_MODEL_48K;
        else if (hardware_mode >= 4 && hardware_mode <= 6)
            *model = SPECTRUM_MODEL_128K;
        else
            return false;
    }
    else
        return false;

    if (flags & 0x80)
    {
        if (*model == SPECTRUM_MODEL_128K)
            *model = SPECTRUM_MODEL_PLUS2;
        else if (*model == SPECTRUM_MODEL_PLUS3)
            *model = SPECTRUM_MODEL_PLUS2A;
    }
    return true;
}

bool spectrum_detect_snapshot_sna_model_data(
    const uint8_t *data,
    size_t size,
    SpectrumModel *model)
{
    if (data == NULL || model == NULL)
    {
        return false;
    }
    if (size == SNA_48K_SIZE)
    {
        *model = SPECTRUM_MODEL_48K;
        return true;
    }
    if (size == SNA_128K_SIZE || size == SNA_128K_DUPLICATE_BANK_SIZE)
    {
        *model = SPECTRUM_MODEL_128K;
        return true;
    }
    return false;
}

/* Builds the chips ZX Spectrum machine from the already loaded ROM buffers and
   records the display descriptor used later for framebuffer conversion. */
static void spectrum_init_machine(Spectrum *spec)
{
    zx_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    if (spec->model == SPECTRUM_MODEL_PLUS3)
    {
        desc.type = ZX_TYPE_PLUS3;
    }
    else if (spec->model == SPECTRUM_MODEL_PLUS2A)
    {
        desc.type = ZX_TYPE_PLUS2A;
    }
    else if (spec->model == SPECTRUM_MODEL_128K ||
             spec->model == SPECTRUM_MODEL_PENTAGON ||
             spec->model == SPECTRUM_MODEL_PLUS2)
    {
        desc.type = ZX_TYPE_128;
        desc.pentagon = spec->model == SPECTRUM_MODEL_PENTAGON;
    }
    else
    {
        desc.type = ZX_TYPE_48K;
    }
    desc.joystick_type = spec->joystick_type;
    desc.audio.callback = spec->audio_callback;
    desc.audio.num_samples = spec->audio_num_samples;
    desc.audio.sample_rate = spec->audio_sample_rate;
    desc.audio.beeper_volume = spec->beeper_volume;
    desc.audio.ay_volume = spec->ay_volume;
    desc.tape.callback = spec->tape_callback;
    desc.tape.load_trap = spec->tape_load_trap;
    desc.tape.user_data = spec->tape_user_data;
    desc.disk.ready = spec->disk_ready;
    desc.disk.read_sector = spec->disk_read_sector;
    desc.disk.write_sector = spec->disk_write_sector;
    desc.disk.sector_id = spec->disk_sector_id;
    desc.disk.user_data = spec->disk_user_data;
    desc.interface1.enabled =
        spec->interface1_rom_loaded &&
        spec->model != SPECTRUM_MODEL_PLUS2A &&
        spec->model != SPECTRUM_MODEL_PLUS3;
    desc.interface1.rom.ptr = spec->interface1_rom;
    desc.interface1.rom.size = sizeof(spec->interface1_rom);
    desc.interface1.ready = spec->microdrive_ready;
    desc.interface1.write_protected = spec->microdrive_write_protected;
    desc.interface1.length = spec->microdrive_length;
    desc.interface1.read = spec->microdrive_read;
    desc.interface1.write = spec->microdrive_write;
    desc.interface1.user_data = spec->microdrive_user_data;
    desc.expansion.fuller_audio = spec->fuller_audio_enabled;
    desc.expansion.specdrum = spec->specdrum_enabled;
    desc.expansion.covox = spec->covox_enabled;
    /* Make the ROM available to the core even when the attachment is
       currently disabled, so an SZX MFCE block can enable it on restore. */
    desc.expansion.multiface_enabled = spec->multiface_rom_loaded;
    desc.expansion.multiface_rom.ptr = spec->multiface_rom;
    desc.expansion.multiface_rom.size = spec->multiface_rom_loaded
                                            ? sizeof(spec->multiface_rom)
                                            : 0;
    desc.expansion.plusd_enabled = spec->plusd_rom_loaded;
    desc.expansion.plusd_rom.ptr = spec->plusd_rom;
    desc.expansion.plusd_rom.size = spec->plusd_rom_loaded ? sizeof(spec->plusd_rom) : 0;
    desc.expansion.plusd_ram.ptr = spec->plusd_ram;
    desc.expansion.plusd_ram.size = spec->plusd_rom_loaded ? sizeof(spec->plusd_ram) : 0;
    desc.expansion.plusd_port_in = spectrum_plusd_port_in;
    desc.expansion.plusd_port_out = spectrum_plusd_port_out;
    desc.expansion.plusd_user_data = spec;
    desc.expansion.plusd_printer_write = spectrum_printer_write;
    desc.expansion.disciple_enabled = spec->disciple_rom_loaded;
    desc.expansion.disciple_rom.ptr = spec->disciple_rom;
    desc.expansion.disciple_rom.size = spec->disciple_rom_loaded ? sizeof(spec->disciple_rom) : 0;
    desc.expansion.disciple_ram.ptr = spec->disciple_ram;
    desc.expansion.disciple_ram.size = spec->disciple_rom_loaded ? sizeof(spec->disciple_ram) : 0;
    desc.expansion.disciple_port_in = spectrum_disciple_port_in;
    desc.expansion.disciple_port_out = spectrum_disciple_port_out;
    desc.expansion.disciple_user_data = spec;
    desc.expansion.beta_enabled = spec->beta_rom_loaded;
    desc.expansion.beta_rom.ptr = spec->beta_rom;
    desc.expansion.beta_rom.size = spec->beta_rom_loaded ? sizeof(spec->beta_rom) : 0;
    desc.expansion.beta_port_in = spectrum_beta_port_in;
    desc.expansion.beta_port_out = spectrum_beta_port_out;
    desc.expansion.beta_user_data = spec;
    desc.expansion.didaktik_enabled = spec->didaktik_rom_loaded;
    desc.expansion.didaktik_rom.ptr = spec->didaktik_rom;
    desc.expansion.didaktik_rom.size = spec->didaktik_rom_loaded ? sizeof(spec->didaktik_rom) : 0;
    desc.expansion.didaktik_ram.ptr = spec->didaktik_ram;
    desc.expansion.didaktik_ram.size = spec->didaktik_rom_loaded ? sizeof(spec->didaktik_ram) : 0;
    desc.expansion.didaktik_port_in = spectrum_didaktik_port_in;
    desc.expansion.didaktik_port_out = spectrum_didaktik_port_out;
    desc.expansion.didaktik_user_data = spec;
    desc.expansion.opus_enabled = spec->opus_rom_loaded;
    desc.expansion.opus_rom.ptr = spec->opus_rom;
    desc.expansion.opus_rom.size = spec->opus_rom_loaded ? sizeof(spec->opus_rom) : 0;
    desc.expansion.opus_ram.ptr = spec->opus_ram;
    desc.expansion.opus_ram.size = spec->opus_rom_loaded ? sizeof(spec->opus_ram) : 0;
    desc.expansion.opus_memory_read = spectrum_opus_memory_read;
    desc.expansion.opus_memory_write = spectrum_opus_memory_write;
    desc.expansion.opus_user_data = spec;
    desc.expansion.disciple_printer_write = spectrum_printer_write;
    desc.expansion.printer_write = spectrum_printer_write;
    desc.expansion.printer_user_data = spec;
    desc.expansion.uspeech_enabled = spec->uspeech_enabled;
    desc.expansion.uspeech_rom.ptr = spec->uspeech_rom;
    desc.expansion.uspeech_rom.size = spec->uspeech_rom_loaded ? sizeof(spec->uspeech_rom) : 0;
    if (spec->model == SPECTRUM_MODEL_PLUS2A ||
        spec->model == SPECTRUM_MODEL_PLUS3)
    {
        desc.roms.zxplus3_0.ptr = spec->rom[0];
        desc.roms.zxplus3_0.size = sizeof(spec->rom[0]);
        desc.roms.zxplus3_1.ptr = spec->rom[1];
        desc.roms.zxplus3_1.size = sizeof(spec->rom[1]);
        desc.roms.zxplus3_2.ptr = spec->rom[2];
        desc.roms.zxplus3_2.size = sizeof(spec->rom[2]);
        desc.roms.zxplus3_3.ptr = spec->rom[3];
        desc.roms.zxplus3_3.size = sizeof(spec->rom[3]);
    }
    else if (spec->model == SPECTRUM_MODEL_128K ||
             spec->model == SPECTRUM_MODEL_PENTAGON ||
             spec->model == SPECTRUM_MODEL_PLUS2)
    {
        desc.roms.zx128_0.ptr = spec->rom[0];
        desc.roms.zx128_0.size = sizeof(spec->rom[0]);
        desc.roms.zx128_1.ptr = spec->rom[1];
        desc.roms.zx128_1.size = sizeof(spec->rom[0]);
    }
    else
    {
        desc.roms.zx48k.ptr = spec->rom[spec->rom48_index];
        desc.roms.zx48k.size = sizeof(spec->rom[spec->rom48_index]);
    }
    zx_init(&spec->machine, &desc);
    /* zx_init treats a zero volume as "use default"; an explicit
       wrapper configuration of zero (mute) must survive a rebuild. */
    spec->machine.beeper.base_volume = spec->beeper_volume;
    spec->machine.ay.mag = spec->ay_volume;
    wd1772_init(&spec->plusd_fdc, spectrum_plusd_read_sector,
                spectrum_plusd_write_sector, spec);
    wd1772_init(&spec->disciple_fdc, spectrum_disciple_read_sector,
                spectrum_disciple_write_sector, spec);
    wd1772_init(&spec->beta_fdc, spectrum_beta_read_sector,
                spectrum_beta_write_sector, spec);
    wd1772_init(&spec->didaktik_fdc, spectrum_didaktik_read_sector,
                spectrum_didaktik_write_sector, spec);
    wd1772_init(&spec->opus_fdc, spectrum_opus_read_sector,
                spectrum_opus_write_sector, spec);
    spec->plusd_fdc.sector_position = spectrum_disk_sector_position;
    spec->disciple_fdc.sector_position = spectrum_disk_sector_position;
    spec->beta_fdc.sector_position = spectrum_disk_sector_position;
    spec->didaktik_fdc.sector_position = spectrum_disk_sector_position;
    spec->opus_fdc.sector_position = spectrum_disk_sector_position;
    spec->plusd_fdc.read_id = spectrum_disk_read_id;
    spec->disciple_fdc.read_id = spectrum_disk_read_id;
    spec->beta_fdc.read_id = spectrum_disk_read_id;
    spec->didaktik_fdc.read_id = spectrum_disk_read_id;
    spec->opus_fdc.read_id = spectrum_disk_read_id;
    spec->plusd_fdc.write_track = spectrum_disk_write_track;
    spec->disciple_fdc.write_track = spectrum_disk_write_track;
    spec->beta_fdc.write_track = spectrum_disk_write_track;
    spec->didaktik_fdc.write_track = spectrum_disk_write_track;
    spec->opus_fdc.write_track = spectrum_disk_write_track;
    zx_set_multiface_enabled(
        &spec->machine,
        spec->multiface_enabled && spec->multiface_rom_loaded);
    zx_set_kempston_mouse_enabled(&spec->machine, spec->kempston_mouse_enabled);
    zx_set_amx_mouse_enabled(&spec->machine, spec->amx_mouse_enabled);
    zx_mouse(&spec->machine, spec->mouse_x, spec->mouse_y, spec->mouse_buttons);
    spec->display = zx_display_info(&spec->machine);

    /* Add direct bindings for the two Spectrum modifier keys so the frontend
       can expose them as discrete keys in addition to the auto-shift layers. */
    kbd_register_key(&spec->machine.kbd, ZX_HOST_KEY_CAPS_SHIFT, 0, 0, 0);
    kbd_register_key(&spec->machine.kbd, ZX_HOST_KEY_SYMBOL_SHIFT, 7, 1, 0);

    spec->machine_ready = true;
}

/* Recreates the wrapped machine using the already loaded ROM buffers after the
   requested model changes, for example when loading a snapshot from another
   Spectrum variant. */
static bool spectrum_rebuild_for_model(
    Spectrum *spec,
    SpectrumModel model,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (!spec->rom_loaded[0])
    {
        snprintf(error_buffer, error_buffer_size, "No base ROM is loaded.");
        return false;
    }
    if ((model == SPECTRUM_MODEL_128K || model == SPECTRUM_MODEL_PENTAGON || model == SPECTRUM_MODEL_PLUS2) &&
        !spec->rom_loaded[1])
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "This machine needs 128K ROMs, but only a 48K ROM is available.");
        return false;
    }
    if ((model == SPECTRUM_MODEL_PLUS2A || model == SPECTRUM_MODEL_PLUS3) &&
        (!spec->rom_loaded[1] || !spec->rom_loaded[2] || !spec->rom_loaded[3]))
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "This machine needs four +2A/+3 ROM banks, but they are not all available.");
        return false;
    }

    spec->model = model;
    spec->machine_ready = false;
    spectrum_init_machine(spec);
    return true;
}

/* Resets the wrapper to a known empty state and records which machine type the
   caller wants to create once ROM data becomes available. */
void spectrum_init(Spectrum *spec, SpectrumModel model)
{
    memset(spec, 0, sizeof(*spec));
    spec->model = model;
    spec->audio_sample_rate = 44100;
    spec->beeper_volume = 0.35f;
    spec->ay_volume = 0.20f;
    spec->joystick_type = ZX_JOYSTICKTYPE_KEMPSTON;
    spec->mouse_x = 128;
    spec->mouse_y = 96;
    spec->rom48_index = 0;
}

/* Records the audio callback configuration used whenever the wrapped machine
   is created or rebuilt, allowing the frontend to own the actual device I/O. */
void spectrum_configure_audio(
    Spectrum *spec,
    chips_audio_callback_t callback,
    int sample_rate,
    int num_samples,
    float beeper_volume,
    float ay_volume)
{
    if (sample_rate <= 0)
    {
        sample_rate = 44100;
    }
    if (sample_rate > 192000)
    {
        sample_rate = 192000;
    }
    if (num_samples < 1 || num_samples > ZX_MAX_AUDIO_SAMPLES)
    {
        num_samples = ZX_DEFAULT_AUDIO_SAMPLES;
    }
    spec->audio_callback = callback;
    spec->audio_sample_rate = sample_rate;
    spec->audio_num_samples = num_samples;
    spec->beeper_volume = beeper_volume;
    spec->ay_volume = ay_volume;
    /* Apply to a live machine instead of waiting for the next rebuild:
       the mix parameters all live in the chips state. */
    if (spec->machine_ready)
    {
        /* Deliver (do not discard) any partial buffer built under the
           previous configuration, then rescale the sample counters so
           the time to the next sample is preserved across rate changes. */
        if (spec->machine.audio.sample_pos > 0 &&
            spec->machine.audio.callback.func != NULL)
        {
            spec->machine.audio.callback.func(
                spec->machine.audio.sample_buffer,
                spec->machine.audio.sample_pos,
                spec->machine.audio.callback.user_data);
        }
        spec->machine.audio.sample_pos = 0;
        spec->machine.audio.callback = callback;
        spec->machine.audio.num_samples = num_samples;
        if (spec->machine.beeper.sample_step > 0)
        {
            spec->machine.beeper.counter = (int)((int64_t)spec->machine.beeper.counter *
                                                 sample_rate /
                                                 spec->machine.beeper.sample_step);
        }
        if (spec->machine.ay.sample_step > 0)
        {
            spec->machine.ay.sample_counter = (int)((int64_t)spec->machine.ay.sample_counter *
                                                    sample_rate /
                                                    spec->machine.ay.sample_step);
        }
        spec->machine.beeper.base_volume = beeper_volume;
        spec->machine.beeper.sample_step = sample_rate;
        spec->machine.ay.mag = ay_volume;
        spec->machine.ay.sample_step = sample_rate;
    }
}

/* Records the tape input source so machine rebuilds preserve the callback. */
void spectrum_configure_tape_input(
    Spectrum *spec,
    zx_tape_input_callback_t callback,
    void *user_data)
{
    spec->tape_callback = callback;
    spec->tape_user_data = user_data;
    if (spec->machine_ready)
    {
        zx_set_tape_input(&spec->machine, callback, user_data);
    }
}

/* Records the fast-load trap source so rebuilds preserve ROM loader traps. */
void spectrum_configure_tape_load_trap(
    Spectrum *spec,
    zx_tape_load_trap_callback_t callback,
    void *user_data)
{
    spec->tape_load_trap = callback;
    spec->tape_user_data = user_data;
    if (spec->machine_ready)
    {
        zx_set_tape_load_trap(&spec->machine, callback, user_data);
    }
}

void spectrum_configure_disk(
    Spectrum *spec,
    zx_disk_ready_callback_t ready,
    zx_disk_read_sector_callback_t read_sector,
    zx_disk_write_sector_callback_t write_sector,
    zx_disk_sector_id_callback_t sector_id,
    Wd1772WriteTrack write_track,
    void *user_data)
{
    spec->disk_ready = ready;
    spec->disk_read_sector = read_sector;
    spec->disk_write_sector = write_sector;
    spec->disk_sector_id = sector_id;
    spec->disk_write_track = write_track;
    spec->disk_user_data = user_data;
    if (spec->machine_ready)
    {
        zx_set_disk_callbacks(
            &spec->machine,
            ready,
            read_sector,
            write_sector,
            sector_id,
            user_data);
    }
}

void spectrum_configure_interface1(
    Spectrum *spec,
    zx_microdrive_ready_callback_t ready,
    zx_microdrive_write_protected_callback_t write_protected,
    zx_microdrive_length_callback_t length,
    zx_microdrive_read_callback_t read,
    zx_microdrive_write_callback_t write,
    void *user_data)
{
    spec->microdrive_ready = ready;
    spec->microdrive_write_protected = write_protected;
    spec->microdrive_length = length;
    spec->microdrive_read = read;
    spec->microdrive_write = write;
    spec->microdrive_user_data = user_data;
}

static void spectrum_cancel_wd_transfers(Spectrum *spec)
{
    wd1772_write_register(&spec->plusd_fdc, 0, 0xD0);
    wd1772_write_register(&spec->disciple_fdc, 0, 0xD0);
    wd1772_write_register(&spec->beta_fdc, 0, 0xD0);
    wd1772_write_register(&spec->didaktik_fdc, 0, 0xD0);
    wd1772_write_register(&spec->opus_fdc, 0, 0xD0);
}

void spectrum_notify_disk_changed(Spectrum *spec)
{
    spectrum_cancel_wd_transfers(spec);
    if (spec->machine_ready)
    {
        zx_notify_disk_changed(&spec->machine);
    }
}

void spectrum_exec_ticks(Spectrum *spec, uint32_t ticks)
{
    if (spec == NULL || !spec->machine_ready)
    {
        return;
    }
    zx_exec_ticks(&spec->machine, ticks);
    const uint32_t now = spec->machine.tick_count;
    const uint32_t clock_hz = (uint32_t)spec->machine.freq_hz;
    if (spec->machine.plusd_enabled) wd1772_sync(&spec->plusd_fdc, now, clock_hz);
    if (spec->machine.disciple_enabled) wd1772_sync(&spec->disciple_fdc, now, clock_hz);
    if (spec->machine.beta_enabled) wd1772_sync(&spec->beta_fdc, now, clock_hz);
    if (spec->machine.didaktik_enabled) wd1772_sync(&spec->didaktik_fdc, now, clock_hz);
    if (spec->machine.opus_enabled) wd1772_sync(&spec->opus_fdc, now, clock_hz);
}

bool spectrum_load_interface1_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;

    spec->interface1_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0')
    {
        return true;
    }
    if (!spectrum_load_file_exact(
            rom_path,
            spec->interface1_rom,
            sizeof(spec->interface1_rom),
            &file_size))
    {
        snprintf(error_buffer, error_buffer_size, "Could not load Interface 1 ROM: %s", rom_path);
        return false;
    }
    if (file_size != sizeof(spec->interface1_rom))
    {
        snprintf(error_buffer, error_buffer_size, "Interface 1 ROM must be exactly 8 KB: %s", rom_path);
        return false;
    }
    spec->interface1_rom_loaded = true;
    return true;
}

bool spectrum_load_multiface_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;

    spec->multiface_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0')
    {
        return true;
    }
    if (!spectrum_load_file_exact(
            rom_path,
            spec->multiface_rom,
            sizeof(spec->multiface_rom),
            &file_size))
    {
        snprintf(error_buffer, error_buffer_size, "Could not load Multiface ROM: %s", rom_path);
        return false;
    }
    if (file_size != sizeof(spec->multiface_rom))
    {
        snprintf(error_buffer, error_buffer_size, "Multiface ROM must be exactly 8 KB: %s", rom_path);
        return false;
    }
    spec->multiface_rom_loaded = true;
    return true;
}

bool spectrum_load_uspeech_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    spec->uspeech_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0')
    {
        return true;
    }
    FILE *file = fopen(rom_path, "rb");
    if (file == NULL ||
        fread(spec->uspeech_rom, 1, sizeof(spec->uspeech_rom), file) != sizeof(spec->uspeech_rom))
    {
        if (file != NULL)
        {
            fclose(file);
        }
        snprintf(error_buffer, error_buffer_size,
                 "Currah uSpeech ROM must be at least 2 KB: %s", rom_path);
        return false;
    }
    fclose(file);
    spec->uspeech_rom_loaded = true;
    return true;
}

bool spectrum_load_plusd_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;
    spec->plusd_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0') return true;
    if (!spectrum_load_file_exact(rom_path, spec->plusd_rom,
                                  sizeof(spec->plusd_rom), &file_size) ||
        file_size != sizeof(spec->plusd_rom)) {
        snprintf(error_buffer, error_buffer_size,
                 "+D ROM must be exactly 8 KB: %s", rom_path);
        return false;
    }
    spec->plusd_rom_loaded = true;
    return true;
}

bool spectrum_load_disciple_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;
    spec->disciple_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0') return true;
    if (!spectrum_load_file_exact(rom_path, spec->disciple_rom,
                                  sizeof(spec->disciple_rom), &file_size) ||
        file_size != sizeof(spec->disciple_rom)) {
        snprintf(error_buffer, error_buffer_size,
                 "DISCiPLE ROM must be exactly 8 KB: %s", rom_path);
        return false;
    }
    spec->disciple_rom_loaded = true;
    return true;
}

bool spectrum_load_beta_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;
    spec->beta_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0') return true;
    if (!spectrum_load_file_exact(rom_path, spec->beta_rom,
                                  sizeof(spec->beta_rom), &file_size) ||
        file_size != sizeof(spec->beta_rom)) {
        snprintf(error_buffer, error_buffer_size,
                 "TR-DOS ROM must be exactly 16 KB: %s", rom_path);
        return false;
    }
    spec->beta_rom_loaded = true;
    return true;
}

bool spectrum_load_didaktik_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t image[0x4000];
    size_t file_size = 0;
    spec->didaktik_rom_loaded = false;
    memset(image, 0xFF, sizeof(image));
    if (rom_path == NULL || rom_path[0] == '\0') return true;
    if (!spectrum_load_file_exact(rom_path, image, sizeof(image), &file_size) ||
        (file_size != 0x3800 && file_size != 0x4000)) {
        snprintf(error_buffer, error_buffer_size,
                 "Didaktik ROM must be 14 KB or 16 KB: %s", rom_path);
        return false;
    }
    memcpy(spec->didaktik_rom, image, sizeof(spec->didaktik_rom));
    spec->didaktik_rom_loaded = true;
    return true;
}

bool spectrum_load_opus_rom(
    Spectrum *spec,
    const char *rom_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;
    spec->opus_rom_loaded = false;
    if (rom_path == NULL || rom_path[0] == '\0') return true;
    if (!spectrum_load_file_exact(rom_path, spec->opus_rom,
                                  sizeof(spec->opus_rom), &file_size) ||
        file_size != sizeof(spec->opus_rom)) {
        snprintf(error_buffer, error_buffer_size,
                 "Opus ROM must be exactly 8 KB: %s", rom_path);
        return false;
    }
    spec->opus_rom_loaded = true;
    return true;
}

/* Loads ROM data from disk, validates whether it matches the requested 48K,
   128K, or +3 layout, then creates and resets the embedded chips-based machine. */
bool spectrum_load_roms(
    Spectrum *spec,
    const char *rom_path_a,
    const char *rom_path_b,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t file_size = 0;
    uint8_t combined[0x10000];
    memset(spec->rom_loaded, 0, sizeof(spec->rom_loaded));
    spec->rom48_index = 0;

    {
        if (!spectrum_load_file_exact(rom_path_a, combined, sizeof(combined), &file_size))
        {
            snprintf(error_buffer, error_buffer_size, "Could not load ROM file: %s", rom_path_a);
            return false;
        }

        if (file_size == 0x4000)
        {
            memcpy(spec->rom[0], combined, 0x4000);
            spec->rom_loaded[0] = true;
        }
        else if (file_size == 0x8000)
        {
            memcpy(spec->rom[0], combined, 0x4000);
            memcpy(spec->rom[1], combined + 0x4000, 0x4000);
            spec->rom_loaded[0] = true;
            spec->rom_loaded[1] = true;
            spec->rom48_index = 1;
        }
        else if (file_size == 0x10000 &&
                 (spec->model == SPECTRUM_MODEL_PLUS2A ||
                  spec->model == SPECTRUM_MODEL_PLUS3))
        {
            for (size_t bank = 0; bank < 4; ++bank)
            {
                memcpy(spec->rom[bank], combined + (bank * 0x4000), 0x4000);
                spec->rom_loaded[bank] = true;
            }
        }
        else
        {
            snprintf(
                error_buffer,
                error_buffer_size,
                (spec->model == SPECTRUM_MODEL_PLUS2A ||
                 spec->model == SPECTRUM_MODEL_PLUS3)
                    ? "+2A/+3 mode needs one combined 64 KB ROM: %s"
                    : "ROM file must be 16 KB or 32 KB: %s",
                rom_path_a);
            return false;
        }
    }

    if (rom_path_b != NULL)
    {
        if (spec->model == SPECTRUM_MODEL_PLUS2A ||
            spec->model == SPECTRUM_MODEL_PLUS3)
        {
            snprintf(error_buffer, error_buffer_size,
                     "+2A/+3 mode uses one combined 64 KB ROM; no second ROM file.");
            return false;
        }
        if (spec->rom_loaded[1])
        {
            /* A combined 32 KB file already filled both banks; ignore the
               redundant second path instead of corrupting rom[1]. */
        }
        else
        {
            size_t second_size = 0;
            if (!spectrum_load_file_exact(rom_path_b, spec->rom[1], sizeof(spec->rom[1]), &second_size))
            {
                snprintf(error_buffer, error_buffer_size, "Could not load ROM file: %s", rom_path_b);
                return false;
            }
            if (second_size != 0x4000)
            {
                snprintf(error_buffer, error_buffer_size, "Second ROM must be exactly 16 KB: %s", rom_path_b);
                return false;
            }
            spec->rom_loaded[1] = true;
            spec->rom48_index = 1;
        }
    }

    if ((spec->model == SPECTRUM_MODEL_128K ||
         spec->model == SPECTRUM_MODEL_PENTAGON ||
         spec->model == SPECTRUM_MODEL_PLUS2) &&
        !spec->rom_loaded[1])
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "128K/+2 mode needs either a combined 32 KB ROM or two 16 KB ROMs.");
        return false;
    }
    if ((spec->model == SPECTRUM_MODEL_PLUS2A ||
         spec->model == SPECTRUM_MODEL_PLUS3) &&
        (!spec->rom_loaded[0] || !spec->rom_loaded[1] ||
         !spec->rom_loaded[2] || !spec->rom_loaded[3]))
    {
        snprintf(error_buffer, error_buffer_size, "+2A/+3 mode needs one combined 64 KB ROM.");
        return false;
    }

    spectrum_init_machine(spec);
    spectrum_reset(spec);
    return true;
}

/* Resets the embedded emulator if it has already been created and synchronizes
   the wrapper framebuffer with the machine's freshly reset display state. */
void spectrum_reset(Spectrum *spec)
{
    if (!spec->machine_ready)
    {
        return;
    }
    zx_reset(&spec->machine);
    wd1772_reset(&spec->plusd_fdc);
    wd1772_reset(&spec->disciple_fdc);
    wd1772_reset(&spec->beta_fdc);
    wd1772_reset(&spec->didaktik_fdc);
    wd1772_reset(&spec->opus_fdc);
    zx_refresh_display(&spec->machine);
    spectrum_render_frame(spec);
}

/* Converts the emulator's indexed display output into the 32-bit framebuffer
   consumed by the Win32 frontend for painting the current frame. */
void spectrum_render_frame(Spectrum *spec)
{
    if (!spec->machine_ready)
    {
        memset(spec->framebuffer, 0, sizeof(spec->framebuffer));
        return;
    }

    const uint8_t *src = (const uint8_t *)spec->display.frame.buffer.ptr;
    const int pitch = spec->display.frame.dim.width;
    const int width = zx_display_width(&spec->machine);
    spec->framebuffer_width = width;

    for (int y = 0; y < ZX_SCREEN_HEIGHT; ++y)
    {
        const uint8_t *src_row = src + y * pitch;
        uint32_t *dst_row = &spec->framebuffer[y * width];
        const bool double_pixels = width == ZX_HIRES_DISPLAY_WIDTH && !spec->machine.hires_scanline[y];
        for (int x = 0; x < width; ++x)
        {
            uint32_t color = zx_display_color(&spec->machine, y, src_row[double_pixels ? x / 2 : x]);
            dst_row[x] =
                ((color & 0x000000FFu) << 16) |
                (color & 0x0000FF00u) |
                ((color & 0x00FF0000u) >> 16);
        }
    }
}

int spectrum_framebuffer_width(const Spectrum *spec)
{
    if (spec == NULL || !spec->machine_ready)
    {
        return ZX_SCREEN_WIDTH;
    }
    return spec->framebuffer_width == ZX_HIRES_DISPLAY_WIDTH ? ZX_HIRES_DISPLAY_WIDTH : ZX_SCREEN_WIDTH;
}

/* Delivers a host key press to the embedded chips keyboard handler when the
   machine is initialized and ready to receive input. */
void spectrum_key_down(Spectrum *spec, int key_code)
{
    if (!spec->machine_ready)
    {
        return;
    }
    zx_key_down(&spec->machine, key_code);
}

/* Delivers a host key release to the embedded chips keyboard handler when the
   machine is initialized and ready to receive input. */
void spectrum_key_up(Spectrum *spec, int key_code)
{
    if (!spec->machine_ready)
    {
        return;
    }
    zx_key_up(&spec->machine, key_code);
}

void spectrum_set_joystick_type(Spectrum *spec, zx_joystick_type_t type)
{
    spec->joystick_type = type;
    if (spec->machine_ready)
    {
        zx_set_joystick_type(&spec->machine, type);
    }
}

/* Updates the emulated joystick lines so frontend controller input can feed
   the selected interface without interfering with normal keyboard input. */
void spectrum_set_joystick_mask(Spectrum *spec, uint8_t mask)
{
    if (!spec->machine_ready)
    {
        return;
    }
    zx_joystick(&spec->machine, mask);
}

void spectrum_set_kempston_mouse_enabled(Spectrum *spec, bool enabled)
{
    spec->kempston_mouse_enabled = enabled;
    if (spec->machine_ready)
    {
        zx_set_kempston_mouse_enabled(&spec->machine, enabled);
    }
}

void spectrum_set_amx_mouse_enabled(Spectrum *spec, bool enabled)
{
    spec->amx_mouse_enabled = enabled;
    if (spec->machine_ready)
    {
        zx_set_amx_mouse_enabled(&spec->machine, enabled);
    }
}

void spectrum_set_mouse(Spectrum *spec, uint8_t x, uint8_t y, uint8_t buttons)
{
    spec->mouse_x = x;
    spec->mouse_y = y;
    spec->mouse_buttons = buttons & 0x07u;
    if (spec->machine_ready)
    {
        zx_mouse(&spec->machine, spec->mouse_x, spec->mouse_y, spec->mouse_buttons);
    }
}

void spectrum_move_amx_mouse(Spectrum *spec, int delta_x, int delta_y)
{
    if (spec->machine_ready)
    {
        zx_amx_mouse_move(&spec->machine, delta_x, delta_y);
    }
}

void spectrum_set_expansion_audio(
    Spectrum *spec,
    bool fuller_audio,
    bool specdrum,
    bool covox)
{
    spec->fuller_audio_enabled = fuller_audio;
    spec->specdrum_enabled = specdrum;
    spec->covox_enabled = covox;
    if (spec->machine_ready)
    {
        zx_set_expansion_audio(&spec->machine, fuller_audio, specdrum, covox);
    }
}

void spectrum_set_multiface_enabled(Spectrum *spec, bool enabled)
{
    spec->multiface_enabled = enabled &&
                              (spec->multiface_rom_loaded ||
                               (spec->machine_ready && spec->machine.multiface_16k_ram_mode));
    if (spec->machine_ready)
    {
        zx_set_multiface_enabled(&spec->machine, spec->multiface_enabled);
    }
}

void spectrum_set_uspeech_enabled(Spectrum *spec, bool enabled)
{
    spec->uspeech_enabled = enabled;
    if (spec->machine_ready)
    {
        zx_set_uspeech_enabled(&spec->machine, enabled);
    }
}

void spectrum_multiface_nmi(Spectrum *spec)
{
    if (spec != NULL && spec->machine_ready && spec->multiface_enabled)
    {
        zx_multiface_nmi(&spec->machine);
    }
}

bool spectrum_load_screen_scr_data(
    Spectrum *spec,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t *display_bank;
    const uint8_t *palette = NULL;
    uint8_t video_mode = 0;
    if (spec == NULL || !spec->machine_ready || data == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "No running machine or SCR data is available.");
        return false;
    }
    if (spec->machine.display_ram_bank >= 8)
    {
        snprintf(error_buffer, error_buffer_size, "The current display RAM bank is invalid.");
        return false;
    }
    display_bank = spec->machine.ram[spec->machine.display_ram_bank];
    switch (data_size)
    {
    case SCR_SCREEN_SIZE:
        memcpy(display_bank, data, SCR_SCREEN_SIZE);
        break;
    case SCR_ULAPLUS_SIZE:
        memcpy(display_bank, data, SCR_SCREEN_SIZE);
        palette = data + SCR_SCREEN_SIZE;
        break;
    case SCR_TIMEX_SIZE:
        memcpy(display_bank, data, SCR_BITMAP_SIZE);
        memcpy(display_bank + 0x2000, data + SCR_BITMAP_SIZE, SCR_BITMAP_SIZE);
        video_mode = 2;
        break;
    case SCR_TIMEX_ULAPLUS_SIZE:
        memcpy(display_bank, data, SCR_BITMAP_SIZE);
        memcpy(display_bank + 0x2000, data + SCR_BITMAP_SIZE, SCR_BITMAP_SIZE);
        palette = data + SCR_TIMEX_SIZE;
        video_mode = 2;
        break;
    case SCR_HIRES_SIZE:
        memcpy(display_bank, data, SCR_BITMAP_SIZE);
        memcpy(display_bank + 0x2000, data + SCR_BITMAP_SIZE, SCR_BITMAP_SIZE);
        video_mode = (uint8_t)((data[SCR_TIMEX_SIZE] & 0xF8u) | 6u);
        break;
    case SCR_HIRES_ULAPLUS_SIZE:
        memcpy(display_bank, data, SCR_BITMAP_SIZE);
        memcpy(display_bank + 0x2000, data + SCR_BITMAP_SIZE, SCR_BITMAP_SIZE);
        video_mode = (uint8_t)((data[SCR_TIMEX_SIZE] & 0xF8u) | 6u);
        palette = data + SCR_HIRES_SIZE;
        break;
    default:
        snprintf(error_buffer, error_buffer_size,
                 "SCR images must be 6912, 6976, 12288, 12289, 12352, or 12353 bytes.");
        return false;
    }
    spec->machine.timex_video_mode = video_mode;
    spec->machine.ulaplus_enabled = palette != NULL;
    spec->machine.ulaplus_mode = palette != NULL ? 1 : 0;
    if (palette != NULL)
    {
        memcpy(spec->machine.ulaplus_palette, palette, ZX_ULAPLUS_PALETTE_SIZE);
    }
    _zx_ulaplus_begin_scanline(&spec->machine);
    zx_refresh_display(&spec->machine);
    spectrum_render_frame(spec);
    return true;
}

bool spectrum_save_screen_scr_file(
    const Spectrum *spec,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    FileWriteChunk chunks[4];
    size_t chunk_count = 0;
    uint8_t video_mode;
    uint8_t timex_ff;
    const uint8_t *display_bank;
    if (spec == NULL || !spec->machine_ready || path == NULL || path[0] == '\0' ||
        spec->machine.display_ram_bank >= 8)
    {
        snprintf(error_buffer, error_buffer_size, "No visible Spectrum screen is available to save.");
        return false;
    }
    display_bank = spec->machine.ram[spec->machine.display_ram_bank];
    video_mode = spec->machine.timex_video_mode & 7u;
    if (video_mode == 2 || video_mode == 6)
    {
        chunks[chunk_count++] = (FileWriteChunk){display_bank, SCR_BITMAP_SIZE};
        chunks[chunk_count++] = (FileWriteChunk){display_bank + 0x2000, SCR_BITMAP_SIZE};
        if (video_mode == 6)
        {
            timex_ff = spec->machine.timex_video_mode;
            chunks[chunk_count++] = (FileWriteChunk){&timex_ff, 1};
        }
    }
    else
    {
        const size_t screen_base = video_mode == 1 ? 0x2000u : 0u;
        chunks[chunk_count++] = (FileWriteChunk){display_bank + screen_base, SCR_SCREEN_SIZE};
    }
    if (spec->machine.ulaplus_enabled)
    {
        chunks[chunk_count++] = (FileWriteChunk){
            spec->machine.ulaplus_palette,
            ZX_ULAPLUS_PALETTE_SIZE};
    }
    return file_write_atomic(
        path, chunks, chunk_count, "SCR file", error_buffer, error_buffer_size);
}

static void spectrum_store_sna_registers(
    const zx_t *machine,
    uint8_t *header,
    uint16_t stack_pointer)
{
    header[0] = machine->cpu.i;
    spectrum_write_u16(&header[1], machine->cpu.hl2);
    spectrum_write_u16(&header[3], machine->cpu.de2);
    spectrum_write_u16(&header[5], machine->cpu.bc2);
    spectrum_write_u16(&header[7], machine->cpu.af2);
    spectrum_write_u16(&header[9], machine->cpu.hl);
    spectrum_write_u16(&header[11], machine->cpu.de);
    spectrum_write_u16(&header[13], machine->cpu.bc);
    spectrum_write_u16(&header[15], machine->cpu.iy);
    spectrum_write_u16(&header[17], machine->cpu.ix);
    header[19] = machine->cpu.iff2 ? 0x04 : 0;
    header[20] = machine->cpu.r;
    spectrum_write_u16(&header[21], machine->cpu.af);
    spectrum_write_u16(&header[23], stack_pointer);
    header[25] = machine->cpu.im;
    header[26] = machine->border_color & 0x07u;
}

static uint8_t spectrum_z80_hardware_mode(SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PENTAGON:
        return 9;
    case SPECTRUM_MODEL_128K:
        return 4;
    case SPECTRUM_MODEL_PLUS2:
        return 12;
    case SPECTRUM_MODEL_PLUS2A:
        return 13;
    case SPECTRUM_MODEL_PLUS3:
        return 7;
    case SPECTRUM_MODEL_48K:
    default:
        return 0;
    }
}

static void spectrum_store_z80_registers(
    const zx_t *machine,
    uint8_t *header,
    uint16_t program_counter)
{
    /* Version 3 keeps bytes 6-7 of the original header at zero and stores the
       real PC in its extended header. The caller zero-fills the whole header,
       so only fields with defined values need to be written here. */
    header[0] = machine->cpu.a;
    header[1] = machine->cpu.f;
    header[2] = machine->cpu.c;
    header[3] = machine->cpu.b;
    header[4] = machine->cpu.l;
    header[5] = machine->cpu.h;
    spectrum_write_u16(header + 8, machine->cpu.sp);
    header[10] = machine->cpu.i;
    header[11] = machine->cpu.r & 0x7Fu;
    header[12] = (uint8_t)(((machine->cpu.r >> 7) & 1u) |
                           ((machine->border_color & 7u) << 1));
    header[13] = machine->cpu.e;
    header[14] = machine->cpu.d;
    header[15] = (uint8_t)machine->cpu.bc2;
    header[16] = (uint8_t)(machine->cpu.bc2 >> 8);
    header[17] = (uint8_t)machine->cpu.de2;
    header[18] = (uint8_t)(machine->cpu.de2 >> 8);
    header[19] = (uint8_t)machine->cpu.hl2;
    header[20] = (uint8_t)(machine->cpu.hl2 >> 8);
    header[21] = (uint8_t)(machine->cpu.af2 >> 8);
    header[22] = (uint8_t)machine->cpu.af2;
    spectrum_write_u16(header + 23, machine->cpu.iy);
    spectrum_write_u16(header + 25, machine->cpu.ix);
    header[27] = machine->cpu.iff1 ? 1 : 0;
    header[28] = machine->cpu.iff2 ? 1 : 0;
    header[29] = machine->cpu.im & 3u;

    spectrum_write_u16(header + 30, 55);
    spectrum_write_u16(header + 32, program_counter);
}

/* Builds a side-effect-free copy of the live machine for snapshot
   export: zx_save_snapshot clears the host callbacks in the saved
   state, and loading it into a scratch view rebinds its memory pages
   to the copy. Ticking the view to an instruction boundary can never
   emit a tape edge, audio/printer output or a disk write on the live
   machine. Caller frees both allocations with
   spectrum_snapshot_view_free. */
static zx_t *spectrum_snapshot_view(
    Spectrum *spec, zx_t **saved_out, Spectrum **copy_out, uint32_t *version_out)
{
    zx_t *saved = (zx_t *)_aligned_malloc(sizeof(*saved), _Alignof(zx_t));
    Spectrum *copy = (Spectrum *)_aligned_malloc(sizeof(*copy), _Alignof(Spectrum));
    zx_t *view;
    uint32_t version;

    *saved_out = NULL;
    *copy_out = NULL;
    if (saved == NULL || copy == NULL)
    {
        _aligned_free(saved);
        _aligned_free(copy);
        return NULL;
    }
    version = zx_save_snapshot(&spec->machine, saved);
    *copy = *spec;
    view = &copy->machine;
    memset(view, 0, sizeof(*view));
    if (!zx_load_snapshot(view, version, saved))
    {
        _aligned_free(saved);
        _aligned_free(copy);
        return NULL;
    }
    view->plusd_rom = copy->plusd_rom;
    view->disciple_rom = copy->disciple_rom;
    view->beta_rom = copy->beta_rom;
    view->didaktik_rom = copy->didaktik_rom;
    view->opus_rom = copy->opus_rom;
    view->plusd_ram = copy->plusd_ram;
    view->disciple_ram = copy->disciple_ram;
    view->didaktik_ram = copy->didaktik_ram;
    view->opus_ram = copy->opus_ram;
    /* The saved copy cannot serialise external device paging (their
       buffers live outside zx_t), so a snapshot view would tick
       against the internal ROMs and export wrong state (e.g. a 128K
       SNA TR-DOS flag read from the always-unpaged view) when the
       live machine has a +D/DISCiPLE/Beta/Didaktik/Opus paged in.
       Restore the live enabled/paged flags and rebuild the overlay
       map over the rebound buffers so the view executes the same
       memory the live machine does. */
    view->plusd_enabled = spec->machine.plusd_enabled;
    view->disciple_enabled = spec->machine.disciple_enabled;
    view->beta_enabled = spec->machine.beta_enabled;
    view->didaktik_enabled = spec->machine.didaktik_enabled;
    view->opus_enabled = spec->machine.opus_enabled;
    view->plusd_paged = spec->machine.plusd_paged;
    view->disciple_paged = spec->machine.disciple_paged;
    view->disciple_swapped = spec->machine.disciple_swapped;
    view->beta_paged = spec->machine.beta_paged;
    view->didaktik_paged = spec->machine.didaktik_paged;
    view->opus_paged = spec->machine.opus_paged;
    _zx_reapply_paged_overlays(view);
    view->microdrive_ready = NULL;
    view->microdrive_write_protected = NULL;
    view->microdrive_length = NULL;
    view->microdrive_read = NULL;
    view->microdrive_write = NULL;
    view->microdrive_user_data = NULL;
    view->plusd_port_in = NULL;
    view->plusd_port_out = NULL;
    view->plusd_printer_write = NULL;
    view->disciple_port_in = NULL;
    view->disciple_port_out = NULL;
    view->disciple_printer_write = NULL;
    view->beta_port_in = NULL;
    view->beta_port_out = NULL;
    view->didaktik_port_in = NULL;
    view->didaktik_port_out = NULL;
    view->opus_memory_read = NULL;
    view->opus_memory_write = NULL;
    *saved_out = saved;
    *copy_out = copy;
    *version_out = version;
    return view;
}

static void spectrum_snapshot_view_free(zx_t *saved, Spectrum *copy)
{
    _aligned_free(saved);
    _aligned_free(copy);
}

bool spectrum_save_snapshot_z80_file(
    Spectrum *spec,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    zx_t *restore_state = NULL;
    Spectrum *copy = NULL;
    zx_t *machine;
    uint32_t restore_version = 0;
    uint16_t program_counter;
    const unsigned page_count = spec != NULL && spec->model == SPECTRUM_MODEL_48K ? 3u : 8u;
    const size_t data_size = Z80_V3_HEADER_SIZE +
                             ((size_t)page_count * (Z80_PAGE_HEADER_SIZE + SNA_RAM_BANK_SIZE));
    uint8_t *data;
    size_t offset = Z80_V3_HEADER_SIZE;
    FileWriteChunk chunk;
    bool ok;

    if (spec == NULL || !spec->machine_ready || path == NULL || path[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "No running machine or snapshot path is available.");
        return false;
    }
    data = (uint8_t *)calloc(1, data_size);
    if (data == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while creating the Z80 snapshot.");
        return false;
    }
    /* Snapshot only at an instruction boundary, ticking a side-effect-free
       copy so the live machine (tape edges, audio, disk writes) is never
       disturbed by the export. */
    machine = spectrum_snapshot_view(spec, &restore_state, &copy, &restore_version);
    if (machine == NULL)
    {
        free(data);
        snprintf(error_buffer, error_buffer_size, "Out of memory while creating the Z80 snapshot.");
        return false;
    }
    for (unsigned ticks = 0; ticks < 128 && !z80_opdone(&machine->cpu); ++ticks)
    {
        machine->pins = _zx_tick(machine, machine->pins);
    }
    program_counter = z80_opdone(&machine->cpu)
                          ? Z80_GET_ADDR(machine->pins)
                          : machine->cpu.pc;
    spectrum_store_z80_registers(machine, data, program_counter);
    data[34] = spectrum_z80_hardware_mode(spec->model);
    data[35] = machine->last_mem_config;
    data[38] = machine->ay.addr & 0x0Fu;
    memcpy(data + 39, machine->ay.reg, AY38910_NUM_REGISTERS);
    data[86] = (spec->model == SPECTRUM_MODEL_PLUS2A ||
                spec->model == SPECTRUM_MODEL_PLUS3)
                   ? machine->last_plus3_mem_config
                   : 0;
    /* Extended-header T-state counter (offsets 55-57) so external
       loaders resume the frame at the right phase. */
    data[55] = (uint8_t)(machine->frame_tstate & 0xFFu);
    data[56] = (uint8_t)((machine->frame_tstate >> 8) & 0xFFu);
    data[57] = (uint8_t)((machine->frame_tstate >> 16) & 0xFFu);

    if (spec->model == SPECTRUM_MODEL_48K)
    {
        /* .z80 page numbers are format IDs, not Spectrum bank numbers. In a
           48K snapshot IDs 8, 4, and 5 represent 4000h, 8000h, and C000h. */
        static const uint8_t page_ids[3] = {8, 4, 5};
        for (unsigned page = 0; page < 3; ++page)
        {
            data[offset] = 0xFF;
            data[offset + 1] = 0xFF;
            /* A length of FFFFh marks an uncompressed 16KB page. */
            data[offset + 2] = page_ids[page];
            memcpy(data + offset + 3, machine->ram[page], SNA_RAM_BANK_SIZE);
            offset += Z80_PAGE_HEADER_SIZE + SNA_RAM_BANK_SIZE;
        }
    }
    else
    {
        /* Version 3 numbers the eight 128K-family RAM banks from page ID 3. */
        for (uint8_t page = 0; page < 8; ++page)
        {
            data[offset] = 0xFF;
            data[offset + 1] = 0xFF;
            data[offset + 2] = (uint8_t)(page + 3u);
            memcpy(data + offset + 3, machine->ram[page], SNA_RAM_BANK_SIZE);
            offset += Z80_PAGE_HEADER_SIZE + SNA_RAM_BANK_SIZE;
        }
    }
    spectrum_snapshot_view_free(restore_state, copy);

    chunk.data = data;
    chunk.size = data_size;
    ok = file_write_atomic(
        path, &chunk, 1, "Z80 snapshot", error_buffer, error_buffer_size);
    free(data);
    return ok;
}

/* Saves the live BASIC program area (PROG..E_LINE, with the variables offset
   taken from VARS) as a standard SAVE-style TAP program block. */
bool spectrum_save_program_tap(
    Spectrum *spec,
    const char *path,
    const char *name,
    char *error_buffer,
    size_t error_buffer_size)
{
    enum
    {
        ZX_SYSVAR_VARS = 0x5C4B,
        ZX_SYSVAR_PROG = 0x5C53,
        ZX_SYSVAR_E_LINE = 0x5C59,
        ZX_TAPE_NO_AUTOSTART = 0x8000
    };
    uint16_t prog;
    uint16_t vars;
    uint16_t e_line;
    uint16_t length;
    uint8_t *data;
    bool ok;

    if (spec == NULL || !spec->machine_ready)
    {
        snprintf(error_buffer, error_buffer_size, "No running machine is available to save.");
        return false;
    }
    prog = mem_rd16(&spec->machine.mem, ZX_SYSVAR_PROG);
    vars = mem_rd16(&spec->machine.mem, ZX_SYSVAR_VARS);
    e_line = mem_rd16(&spec->machine.mem, ZX_SYSVAR_E_LINE);
    if (prog < 0x4000u || vars < prog || e_line < vars || vars == prog)
    {
        snprintf(error_buffer, error_buffer_size, "No BASIC program has been typed or loaded in RAM.");
        return false;
    }
    length = (uint16_t)(e_line - prog);
    if (length == 0)
    {
        snprintf(error_buffer, error_buffer_size, "The BASIC program is empty.");
        return false;
    }

    data = (uint8_t *)malloc(length);
    if (data == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while preparing the tape image.");
        return false;
    }
    for (uint16_t i = 0; i < length; ++i)
    {
        data[i] = mem_rd(&spec->machine.mem, (uint16_t)(prog + i));
    }
    ok = tape_write_tap(
        path,
        TAPE_SAVE_PROG,
        name,
        ZX_TAPE_NO_AUTOSTART,
        length,
        (uint16_t)(vars - prog),
        data,
        error_buffer,
        error_buffer_size);
    free(data);
    return ok;
}

/* Saves a range of the currently-visible 64K address space as a CODE block. */
bool spectrum_save_ram_tap(
    Spectrum *spec,
    const char *path,
    const char *name,
    uint16_t start,
    uint16_t length,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t *data;
    bool ok;

    if (spec == NULL || !spec->machine_ready)
    {
        snprintf(error_buffer, error_buffer_size, "No running machine is available to save.");
        return false;
    }
    if (length == 0 || (uint32_t)start + (uint32_t)length > 0x10000u)
    {
        snprintf(error_buffer, error_buffer_size, "The memory range does not fit inside the 64K address space.");
        return false;
    }

    data = (uint8_t *)malloc(length);
    if (data == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while preparing the tape image.");
        return false;
    }
    for (uint16_t i = 0; i < length; ++i)
    {
        data[i] = mem_rd(&spec->machine.mem, (uint16_t)(start + i));
    }
    ok = tape_write_tap(
        path,
        TAPE_SAVE_CODE,
        name,
        start,
        length,
        0x8000,
        data,
        error_buffer,
        error_buffer_size);
    free(data);
    return ok;
}

bool spectrum_save_snapshot_sna_file(
    Spectrum *spec,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    zx_t *machine;
    zx_t *restore_state = NULL;
    Spectrum *copy = NULL;
    uint32_t restore_version = 0;
    uint16_t program_counter;
    uint8_t *data;
    size_t data_size;
    size_t offset;
    uint8_t paged_bank;
    FileWriteChunk chunk;
    bool ok;

    if (spec == NULL || !spec->machine_ready || path == NULL || path[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "No running machine or snapshot path is available.");
        return false;
    }
    if (spec->model == SPECTRUM_MODEL_PLUS2A ||
        spec->model == SPECTRUM_MODEL_PLUS3)
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "SNA cannot store +2A/+3 paging. Save as SZX or Z80 instead.");
        return false;
    }
    if (spec->model == SPECTRUM_MODEL_48K && spec->machine.beta_paged)
    {
        snprintf(error_buffer, error_buffer_size, "48K SNA cannot store TR-DOS paging.");
        return false;
    }

    /* Export from a side-effect-free copy ticked to an instruction
       boundary; the live machine is never advanced by saving. */
    machine = spectrum_snapshot_view(spec, &restore_state, &copy, &restore_version);
    if (machine == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while preparing the snapshot.");
        return false;
    }
    for (unsigned ticks = 0; ticks < 128 && !z80_opdone(&machine->cpu); ++ticks)
    {
        machine->pins = _zx_tick(machine, machine->pins);
    }
    program_counter = z80_opdone(&machine->cpu)
                          ? Z80_GET_ADDR(machine->pins)
                          : machine->cpu.pc;
    paged_bank = machine->last_mem_config & 0x07u;
    data_size = spec->model == SPECTRUM_MODEL_48K
                    ? SNA_48K_SIZE
                    : ((paged_bank == 2 || paged_bank == 5)
                           ? SNA_128K_DUPLICATE_BANK_SIZE
                           : SNA_128K_SIZE);
    data = (uint8_t *)calloc(1, data_size);
    if (data == NULL)
    {
        spectrum_snapshot_view_free(restore_state, copy);
        snprintf(error_buffer, error_buffer_size, "Out of memory while creating the snapshot.");
        return false;
    }

    if (spec->model == SPECTRUM_MODEL_48K)
    {
        uint16_t saved_sp;
        size_t stack_offset;

        /* SP=0 is common (stack at the top of RAM): the pushed PC lands at
           FFFEh and the loader pops it back to SP=0. */
        if (machine->cpu.sp != 0 && machine->cpu.sp < 0x4002u)
        {
            free(data);
            spectrum_snapshot_view_free(restore_state, copy);
            snprintf(
                error_buffer,
                error_buffer_size,
                "The current stack is in ROM and cannot be represented by a 48K SNA file.");
            return false;
        }
        saved_sp = (uint16_t)(machine->cpu.sp - 2u);
        spectrum_store_sna_registers(machine, data, saved_sp);
        memcpy(&data[SNA_HEADER_SIZE], machine->ram[0], SNA_RAM_BANK_SIZE);
        memcpy(&data[SNA_HEADER_SIZE + SNA_RAM_BANK_SIZE], machine->ram[1], SNA_RAM_BANK_SIZE);
        memcpy(&data[SNA_HEADER_SIZE + (2 * SNA_RAM_BANK_SIZE)], machine->ram[2], SNA_RAM_BANK_SIZE);
        stack_offset = SNA_HEADER_SIZE + (size_t)(saved_sp - 0x4000u);
        spectrum_write_u16(&data[stack_offset], program_counter);
    }
    else
    {
        spectrum_store_sna_registers(machine, data, machine->cpu.sp);
        memcpy(&data[SNA_HEADER_SIZE], machine->ram[5], SNA_RAM_BANK_SIZE);
        memcpy(&data[SNA_HEADER_SIZE + SNA_RAM_BANK_SIZE], machine->ram[2], SNA_RAM_BANK_SIZE);
        memcpy(&data[SNA_HEADER_SIZE + (2 * SNA_RAM_BANK_SIZE)], machine->ram[paged_bank], SNA_RAM_BANK_SIZE);
        spectrum_write_u16(&data[SNA_48K_SIZE], program_counter);
        data[SNA_48K_SIZE + 2u] = machine->last_mem_config;
        data[SNA_48K_SIZE + 3u] = machine->beta_paged ? 1 : 0;
        offset = SNA_128K_BASE_SIZE;
        for (uint8_t bank = 0; bank < 8; ++bank)
        {
            if (bank == 5 || bank == 2 || bank == paged_bank)
            {
                continue;
            }
            memcpy(&data[offset], machine->ram[bank], SNA_RAM_BANK_SIZE);
            offset += SNA_RAM_BANK_SIZE;
        }
    }
    spectrum_snapshot_view_free(restore_state, copy);

    chunk.data = data;
    chunk.size = data_size;
    ok = file_write_atomic(
        path, &chunk, 1, "SNA snapshot", error_buffer, error_buffer_size);
    free(data);
    return ok;
}

bool spectrum_save_runtime_state(
    Spectrum *spec,
    zx_t *state,
    uint32_t *version)
{
    if (spec == NULL || state == NULL || version == NULL || !spec->machine_ready)
    {
        return false;
    }
    *version = zx_save_snapshot(&spec->machine, state);
    /* zx_save_snapshot strips external-device paging; a rewind
       restore must bring it back, so preserve the live flags in the
       runtime capture (the map is rebuilt on load). */
    state->plusd_paged = spec->machine.plusd_paged;
    state->disciple_paged = spec->machine.disciple_paged;
    state->disciple_swapped = spec->machine.disciple_swapped;
    state->beta_paged = spec->machine.beta_paged;
    state->didaktik_paged = spec->machine.didaktik_paged;
    state->opus_paged = spec->machine.opus_paged;
    return true;
}

bool spectrum_load_runtime_state(
    Spectrum *spec,
    SpectrumModel model,
    zx_t *state,
    uint32_t version)
{
    {
        zx_type_t expected_type;
        switch (model)
        {
        case SPECTRUM_MODEL_PLUS2A: expected_type = ZX_TYPE_PLUS2A; break;
        case SPECTRUM_MODEL_PLUS3: expected_type = ZX_TYPE_PLUS3; break;
        case SPECTRUM_MODEL_48K: expected_type = ZX_TYPE_48K; break;
        default: expected_type = ZX_TYPE_128; break;
        }
        if (spec == NULL || state == NULL || !spec->machine_ready ||
            spec->model != model || state->type != expected_type ||
            !zx_load_snapshot(&spec->machine, version, state))
        {
            return false;
        }
    }
    /* Rebuild any peripheral overlay windows the capture had paged
       (their pages were stripped from the saved map; the flags were
       preserved by spectrum_save_runtime_state). */
    _zx_reapply_paged_overlays(&spec->machine);
    /* The WD expansion controllers are external to the saved zx_t clock. */
    spectrum_cancel_wd_transfers(spec);
    spectrum_render_frame(spec);
    return true;
}

static void spectrum_restore_sna_registers(zx_t *machine, const uint8_t *header)
{
    z80_reset(&machine->cpu);
    machine->cpu.i = header[0];
    machine->cpu.hl2 = spectrum_read_u16(&header[1]);
    machine->cpu.de2 = spectrum_read_u16(&header[3]);
    machine->cpu.bc2 = spectrum_read_u16(&header[5]);
    machine->cpu.af2 = spectrum_read_u16(&header[7]);
    machine->cpu.hl = spectrum_read_u16(&header[9]);
    machine->cpu.de = spectrum_read_u16(&header[11]);
    machine->cpu.bc = spectrum_read_u16(&header[13]);
    machine->cpu.iy = spectrum_read_u16(&header[15]);
    machine->cpu.ix = spectrum_read_u16(&header[17]);
    machine->cpu.iff2 = (header[19] & 0x04u) != 0;
    machine->cpu.iff1 = machine->cpu.iff2;
    machine->cpu.r = header[20];
    machine->cpu.af = spectrum_read_u16(&header[21]);
    machine->cpu.sp = spectrum_read_u16(&header[23]);
    machine->cpu.im = header[25];
    machine->border_color = header[26] & 0x07u;
    machine->last_fe_out = machine->border_color;
    beeper_set(&machine->beeper, false);
}

bool spectrum_load_snapshot_sna_data(
    Spectrum *spec,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    SpectrumModel snapshot_model;
    uint8_t paged_bank = 0;
    uint8_t port_7ffd = 0;
    size_t expected_size = SNA_48K_SIZE;
    bool trdos_paged = false;

    if (spec == NULL || data == NULL ||
        !spectrum_detect_snapshot_sna_model_data(data, data_size, &snapshot_model))
    {
        snprintf(error_buffer, error_buffer_size, "Unsupported or corrupt .sna snapshot.");
        return false;
    }
    if (data[25] > 2)
    {
        snprintf(error_buffer, error_buffer_size, "Invalid interrupt mode in .sna snapshot.");
        return false;
    }

    if (snapshot_model == SPECTRUM_MODEL_48K)
    {
        const uint16_t stack_pointer = spectrum_read_u16(&data[23]);
        if (stack_pointer < 0x4000u || stack_pointer == 0xFFFFu)
        {
            snprintf(error_buffer, error_buffer_size, "Invalid 48K .sna program-counter stack address.");
            return false;
        }
    }
    else
    {
        port_7ffd = data[SNA_48K_SIZE + 2u];
        paged_bank = port_7ffd & 0x07u;
        expected_size = (paged_bank == 2 || paged_bank == 5)
                            ? SNA_128K_DUPLICATE_BANK_SIZE
                            : SNA_128K_SIZE;
        if (data_size != expected_size)
        {
            snprintf(error_buffer, error_buffer_size, "128K .sna snapshot has the wrong RAM-bank count.");
            return false;
        }
        trdos_paged = data[SNA_48K_SIZE + 3u] != 0;
        if (trdos_paged && !spec->beta_rom_loaded)
        {
            snprintf(error_buffer, error_buffer_size, "This snapshot requires a 16 KB trdos.rom.");
            return false;
        }
    }

    if (!spec->machine_ready ||
        !spectrum_snapshot_model_compatible(snapshot_model, spec->model))
    {
        if (!spectrum_rebuild_for_model(spec, snapshot_model, error_buffer, error_buffer_size))
        {
            return false;
        }
    }
    /* A paged Multiface or Interface 1 ROM must not survive into the
       snapshot, which expects its own ROM at 0000h. */
    zx_unpage_peripherals(&spec->machine);
    _zx_ulaplus_reset(&spec->machine);

    if (snapshot_model == SPECTRUM_MODEL_48K)
    {
        uint16_t program_counter;
        memcpy(spec->machine.ram[0], &data[SNA_HEADER_SIZE], SNA_RAM_BANK_SIZE);
        memcpy(spec->machine.ram[1], &data[SNA_HEADER_SIZE + SNA_RAM_BANK_SIZE], SNA_RAM_BANK_SIZE);
        memcpy(spec->machine.ram[2], &data[SNA_HEADER_SIZE + (2 * SNA_RAM_BANK_SIZE)], SNA_RAM_BANK_SIZE);
        spectrum_restore_sna_registers(&spec->machine, data);

        program_counter = (uint16_t)(mem_rd(&spec->machine.mem, spec->machine.cpu.sp) |
                                     (mem_rd(&spec->machine.mem, (uint16_t)(spec->machine.cpu.sp + 1u)) << 8));
        spec->machine.cpu.sp = (uint16_t)(spec->machine.cpu.sp + 2u);
        spec->machine.pins = z80_prefetch(&spec->machine.cpu, program_counter);
    }
    else
    {
        size_t remaining_offset = SNA_128K_BASE_SIZE;
        memcpy(spec->machine.ram[5], &data[SNA_HEADER_SIZE], SNA_RAM_BANK_SIZE);
        memcpy(spec->machine.ram[2], &data[SNA_HEADER_SIZE + SNA_RAM_BANK_SIZE], SNA_RAM_BANK_SIZE);
        memcpy(spec->machine.ram[paged_bank], &data[SNA_HEADER_SIZE + (2 * SNA_RAM_BANK_SIZE)], SNA_RAM_BANK_SIZE);

        for (uint8_t bank = 0; bank < 8; ++bank)
        {
            if (bank == 5 || bank == 2 || bank == paged_bank)
            {
                continue;
            }
            memcpy(spec->machine.ram[bank], &data[remaining_offset], SNA_RAM_BANK_SIZE);
            remaining_offset += SNA_RAM_BANK_SIZE;
        }
        if (remaining_offset != expected_size)
        {
            snprintf(error_buffer, error_buffer_size, "Could not map all RAM banks from .sna snapshot.");
            return false;
        }

        spectrum_restore_sna_registers(&spec->machine, data);
        ay38910_reset(&spec->machine.ay);
        spec->machine.memory_paging_disabled = false;
        _zx_update_memory_map_zx128(&spec->machine, port_7ffd);
        if (trdos_paged)
        {
            spec->machine.beta_enabled = true;
            _zx_beta_page(&spec->machine);
        }
        spec->machine.pins = z80_prefetch(
            &spec->machine.cpu,
            spectrum_read_u16(&data[SNA_48K_SIZE]));
    }

    zx_refresh_display(&spec->machine);
    spectrum_render_frame(spec);
    return true;
}

enum
{
    SZX_HEADER_SIZE = 8,
    SZX_BLOCK_HEADER_SIZE = 8,
    SZX_Z80R_SIZE = 37,
    SZX_SPCR_SIZE = 8,
    SZX_AY_SIZE = 18,
    SZX_IF1_BASE_SIZE = 40,
    SZX_PLTT_SIZE = 67,
    SZX_PAGE_SIZE = 0x4000,
    SZX_RAMP_COMPRESSED = 1,
    SZX_PLTT_ENABLED = 1,
    SZX_MF_PAGED = 0x01,
    SZX_MF_COMPRESSED = 0x02,
    SZX_MF_SOFTWARE_LOCKOUT = 0x04,
    SZX_MF_RED_BUTTON_DISABLED = 0x08,
    SZX_MF_DISABLED = 0x10,
    SZX_MF_16K_RAM = 0x20
};

static uint8_t *spectrum_szx_block(uint8_t **next, const char tag[4], uint32_t size)
{
    uint8_t *header = *next;
    memcpy(header, tag, 4);
    for (unsigned i = 0; i < 4; ++i)
        header[4 + i] = (uint8_t)(size >> (8 * i));
    *next += SZX_BLOCK_HEADER_SIZE + size;
    return header + SZX_BLOCK_HEADER_SIZE;
}

bool spectrum_save_snapshot_szx_file(
    Spectrum *spec, const char *path, char *error_buffer, size_t error_buffer_size)
{
    if (spec == NULL || !spec->machine_ready || path == NULL || path[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "No running machine or snapshot path is available.");
        return false;
    }
    if (spec->machine.beta_paged)
    {
        snprintf(error_buffer, error_buffer_size, "Save this TR-DOS-paged state as a 128K SNA.");
        return false;
    }
    const bool is_48k = spec->model == SPECTRUM_MODEL_48K;
    const unsigned pages = is_48k ? 3 : 8;
    const size_t capacity = SZX_HEADER_SIZE + 9 * SZX_BLOCK_HEADER_SIZE +
        SZX_IF1_BASE_SIZE + ZX_INTERFACE1_ROM_SIZE +
        SZX_Z80R_SIZE + SZX_SPCR_SIZE + SZX_AY_SIZE + SZX_PLTT_SIZE +
        1 + 4 + 1 + 2 + ZX_MULTIFACE_RAM_SIZE +
        pages * (SZX_BLOCK_HEADER_SIZE + 3 + SZX_PAGE_SIZE);
    uint8_t *data = calloc(1, capacity);
    zx_t *saved = _aligned_malloc(sizeof(*saved), _Alignof(zx_t));
    if (data == NULL || saved == NULL)
    {
        free(data);
        _aligned_free(saved);
        snprintf(error_buffer, error_buffer_size, "Out of memory creating SZX snapshot.");
        return false;
    }
    zx_t *machine = &spec->machine;
    const uint32_t version = zx_save_snapshot(machine, saved);
    /* Export a supported CPU instruction boundary. Snapshot export must
       never emit a cassette edge or change the host's mounted media. */
    Spectrum *copy = _aligned_malloc(sizeof(*copy), _Alignof(Spectrum));
    if (copy == NULL)
    {
        free(data);
        _aligned_free(saved);
        snprintf(error_buffer, error_buffer_size, "Out of memory capturing the Z80.");
        return false;
    }
    *copy = *spec;
    zx_t *view = &copy->machine;
    memset(view, 0, sizeof(*view));
    if (!zx_load_snapshot(view, version, saved))
    {
        free(data);
        _aligned_free(saved);
        _aligned_free(copy);
        snprintf(error_buffer, error_buffer_size, "Failed to rebuild the Z80 snapshot view.");
        return false;
    }
    view->plusd_rom = copy->plusd_rom;
    view->disciple_rom = copy->disciple_rom;
    view->beta_rom = copy->beta_rom;
    view->didaktik_rom = copy->didaktik_rom;
    view->opus_rom = copy->opus_rom;
    view->plusd_ram = copy->plusd_ram;
    view->disciple_ram = copy->disciple_ram;
    view->didaktik_ram = copy->didaktik_ram;
    view->opus_ram = copy->opus_ram;
    /* The saved copy cannot serialise external device paging (their
       buffers live outside zx_t), so a snapshot view would tick
       against the internal ROMs and export wrong state (e.g. a 128K
       SNA TR-DOS flag read from the always-unpaged view) when the
       live machine has a +D/DISCiPLE/Beta/Didaktik/Opus paged in.
       Restore the live enabled/paged flags and rebuild the overlay
       map over the rebound buffers so the view executes the same
       memory the live machine does. */
    view->plusd_enabled = spec->machine.plusd_enabled;
    view->disciple_enabled = spec->machine.disciple_enabled;
    view->beta_enabled = spec->machine.beta_enabled;
    view->didaktik_enabled = spec->machine.didaktik_enabled;
    view->opus_enabled = spec->machine.opus_enabled;
    view->plusd_paged = spec->machine.plusd_paged;
    view->disciple_paged = spec->machine.disciple_paged;
    view->disciple_swapped = spec->machine.disciple_swapped;
    view->beta_paged = spec->machine.beta_paged;
    view->didaktik_paged = spec->machine.didaktik_paged;
    view->opus_paged = spec->machine.opus_paged;
    _zx_reapply_paged_overlays(view);
    view->microdrive_ready = NULL;
    view->plusd_port_in = NULL;
    view->plusd_port_out = NULL;
    view->plusd_printer_write = NULL;
    view->disciple_port_in = NULL;
    view->disciple_port_out = NULL;
    view->disciple_printer_write = NULL;
    view->beta_port_in = NULL;
    view->beta_port_out = NULL;
    view->didaktik_port_in = NULL;
    view->didaktik_port_out = NULL;
    view->opus_memory_read = NULL;
    view->opus_memory_write = NULL;
    for (unsigned i = 0; i < 128 && !z80_opdone(&view->cpu); ++i)
        view->pins = _zx_tick(view, view->pins);
    machine = view;
    memcpy(data, "ZXST", 4);
    data[4] = 1;
    data[5] = 5;
    switch (spec->model)
    {
    case SPECTRUM_MODEL_48K: data[6] = 1; break;
    case SPECTRUM_MODEL_128K: data[6] = 2; break;
    case SPECTRUM_MODEL_PLUS2: data[6] = 3; break;
    case SPECTRUM_MODEL_PLUS2A: data[6] = 4; break;
    case SPECTRUM_MODEL_PLUS3: data[6] = 5; break;
    case SPECTRUM_MODEL_PENTAGON: data[6] = 7; break;
    }
    /* ZXSTMF_ALTERNATETIMINGS: flag 1 means late timings (libspectrum). */
    data[7] = machine->ula_timing == ZX_ULA_TIMING_LATE &&
              !machine->pentagon &&
              machine->type != ZX_TYPE_PLUS2A && machine->type != ZX_TYPE_PLUS3 ? 1 : 0;
    uint8_t *next = data + SZX_HEADER_SIZE;
    uint8_t *z80 = spectrum_szx_block(&next, "Z80R", SZX_Z80R_SIZE);
    const bool halted = (machine->pins & Z80_HALT) != 0;
    uint16_t pc = z80_opdone(&machine->cpu) ? Z80_GET_ADDR(machine->pins) : machine->cpu.pc;
    if (halted)
        ++pc;
    const uint16_t registers[] = {
        machine->cpu.af, machine->cpu.bc, machine->cpu.de, machine->cpu.hl,
        machine->cpu.af2, machine->cpu.bc2, machine->cpu.de2, machine->cpu.hl2,
        machine->cpu.ix, machine->cpu.iy, machine->cpu.sp, pc
    };
    for (unsigned i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i)
        spectrum_write_u16(z80 + 2 * i, registers[i]);
    z80[24] = machine->cpu.i;
    z80[25] = machine->cpu.r;
    z80[26] = machine->cpu.iff1;
    z80[27] = machine->cpu.iff2;
    z80[28] = machine->cpu.im;
    for (unsigned i = 0; i < 4; ++i)
        z80[29 + i] = (uint8_t)(machine->frame_tstate >> (8 * i));
    z80[33] = (machine->pins & Z80_INT) != 0 ? (uint8_t)(machine->int_counter + 1) : 0;
    z80[34] = (machine->cpu.suppress_int ? 1 : 0) | (halted ? 2 : 0);
    spectrum_write_u16(z80 + 35, machine->cpu.wz);

    uint8_t *spcr = spectrum_szx_block(&next, "SPCR", SZX_SPCR_SIZE);
    spcr[0] = machine->border_color;
    spcr[1] = machine->last_mem_config;
    spcr[2] = machine->last_plus3_mem_config;
    spcr[3] = machine->last_fe_out;
    if (!is_48k || machine->fuller_audio_enabled)
    {
        uint8_t *ay = spectrum_szx_block(&next, "AY\0\0", SZX_AY_SIZE);
        ay[0] = machine->fuller_audio_enabled ? 1 : 0;
        ay[1] = machine->ay.addr;
        memcpy(ay + 2, machine->ay.reg, AY38910_NUM_REGISTERS);
    }
    if (machine->ulaplus_enabled || machine->timex_video_mode != 0)
    {
        uint8_t *palette = spectrum_szx_block(&next, "PLTT", SZX_PLTT_SIZE);
        palette[0] = machine->ulaplus_enabled;
        palette[1] = machine->ulaplus_register;
        memcpy(palette + 2, machine->ulaplus_palette, ZX_ULAPLUS_PALETTE_SIZE);
        palette[66] = machine->timex_video_mode;
    }
    if (machine->specdrum_enabled)
        *spectrum_szx_block(&next, "DRUM", 1) = machine->specdrum_value;
    if (machine->covox_enabled)
        *spectrum_szx_block(&next, "COVX", 4) = machine->covox_value;
    if (machine->uspeech_enabled)
        *spectrum_szx_block(&next, "USPE", 1) = machine->uspeech_paged ? 1 : 0;
    if (spec->machine.multiface_enabled)
    {
        const size_t ram_size = machine->multiface_16k_ram_mode ?
                                ZX_MULTIFACE_RAM_SIZE : ZX_MULTIFACE_ROM_SIZE;
        uint8_t *mf = spectrum_szx_block(&next, "MFCE", (uint32_t)ram_size + 2);
        mf[0] = is_48k ? 0 : spec->model == SPECTRUM_MODEL_PLUS3 ||
                            spec->model == SPECTRUM_MODEL_PLUS2A ? 2 : 1;
        mf[1] = (machine->multiface_paged ? SZX_MF_PAGED : 0) |
                (machine->multiface_software_lockout ? SZX_MF_SOFTWARE_LOCKOUT : 0) |
                (machine->multiface_red_button_disabled ? SZX_MF_RED_BUTTON_DISABLED : 0) |
                (machine->multiface_16k_ram_mode ? SZX_MF_16K_RAM : 0);
        memcpy(mf + 2, machine->multiface_ram, ram_size);
    }
    if (machine->interface1_enabled)
    {
        uint8_t *if1 = spectrum_szx_block(&next, "IF1\0", SZX_IF1_BASE_SIZE + ZX_INTERFACE1_ROM_SIZE);
        if1[0] = (uint8_t)(1 | (machine->interface1_paged ? 4 : 0));
        if1[2] = ZX_MICRODRIVE_COUNT;
        spectrum_write_u16(if1 + 38, ZX_INTERFACE1_ROM_SIZE);
        memcpy(if1 + SZX_IF1_BASE_SIZE, machine->interface1_rom, ZX_INTERFACE1_ROM_SIZE);
    }
    const uint8_t banks_48k[] = {5, 2, 0};
    for (unsigned i = 0; i < pages; ++i)
    {
        uint8_t *page = spectrum_szx_block(&next, "RAMP", 3 + SZX_PAGE_SIZE);
        page[2] = is_48k ? banks_48k[i] : (uint8_t)i;
        memcpy(page + 3, machine->ram[i], SZX_PAGE_SIZE);
    }
    const FileWriteChunk chunk = {data, (size_t)(next - data)};
    const bool ok = file_write_atomic(path, &chunk, 1, "SZX snapshot", error_buffer, error_buffer_size);
    _aligned_free(copy);
    _aligned_free(saved);
    free(data);
    return ok;
}

typedef struct SpectrumSzxState
{
    SpectrumModel model;
    bool late_ula;
    uint8_t z80[SZX_Z80R_SIZE];
    uint8_t spcr[SZX_SPCR_SIZE];
    uint8_t ay[SZX_AY_SIZE];
    uint8_t ulaplus_palette[ZX_ULAPLUS_PALETTE_SIZE];
    uint8_t ulaplus_register;
    uint8_t timex_video_mode;
    uint8_t specdrum_value;
    uint8_t covox_value;
    uint8_t multiface_flags;
    uint8_t multiface_ram[ZX_MULTIFACE_RAM_SIZE];
    uint8_t *pages[8];
    uint8_t page_mask;
    bool has_z80;
    bool has_spcr;
    bool has_ay;
    bool has_ulaplus;
    bool ulaplus_enabled;
    bool has_specdrum;
    bool has_covox;
    bool has_uspeech;
    bool uspeech_paged;
    bool has_multiface;
    bool has_if1;
    uint8_t if1_flags;
    bool has_if1_rom;
    uint8_t if1_rom[ZX_INTERFACE1_ROM_SIZE];
} SpectrumSzxState;

bool spectrum_detect_snapshot_szx_model_data(
    const uint8_t *data,
    size_t size,
    SpectrumModel *model)
{
    if (data == NULL || model == NULL || size < SZX_HEADER_SIZE ||
        memcmp(data, "ZXST", 4) != 0 || data[4] != 1)
    {
        return false;
    }
    /* ZX-State ID 6 is +3e, ID 7 is Pentagon 128. */
    switch (data[6])
    {
    case 1:
        *model = SPECTRUM_MODEL_48K;
        return true;
    case 2:
        *model = SPECTRUM_MODEL_128K;
        return true;
    case 3:
        *model = SPECTRUM_MODEL_PLUS2;
        return true;
    case 4:
        *model = SPECTRUM_MODEL_PLUS2A;
        return true;
    case 7:
        *model = SPECTRUM_MODEL_PENTAGON;
        return true;
    case 5:
        *model = SPECTRUM_MODEL_PLUS3;
        return true;
    default:
        return false;
    }
}

static void spectrum_discard_szx_state(SpectrumSzxState *state)
{
    for (unsigned page = 0; page < 8; ++page)
    {
        free(state->pages[page]);
        state->pages[page] = NULL;
    }
}

static bool spectrum_parse_szx(
    const uint8_t *data,
    size_t data_size,
    SpectrumSzxState *state,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t offset = SZX_HEADER_SIZE;
    SpectrumModel model;
    /* Decode into temporary storage first. The running machine is only
       mutated after every required block and payload has been validated. */
    memset(state, 0, sizeof(*state));

    if (!spectrum_detect_snapshot_szx_model_data(data, data_size, &model))
    {
        snprintf(error_buffer, error_buffer_size,
                 "Unsupported SZX version or machine.");
        return false;
    }
    state->model = model;

    state->late_ula = (data[7] & 1) != 0;
    state->covox_value = 0x80;
    while (offset < data_size)
    {
        const uint8_t *header;
        const uint8_t *payload;
        uint32_t payload_size;
        if (data_size - offset < SZX_BLOCK_HEADER_SIZE)
        {
            snprintf(error_buffer, error_buffer_size, "Truncated SZX block header.");
            goto fail;
        }
        header = data + offset;
        payload_size = spectrum_read_u32(header + 4);
        offset += SZX_BLOCK_HEADER_SIZE;
        if (payload_size > data_size - offset)
        {
            snprintf(error_buffer, error_buffer_size, "Truncated SZX block payload.");
            goto fail;
        }
        payload = data + offset;

        if (memcmp(header, "Z80R", 4) == 0)
        {
            if (state->has_z80 || payload_size != SZX_Z80R_SIZE)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX Z80R block.");
                goto fail;
            }
            memcpy(state->z80, payload, sizeof(state->z80));
            state->has_z80 = true;
        }
        else if (memcmp(header, "SPCR", 4) == 0)
        {
            if (state->has_spcr || payload_size != SZX_SPCR_SIZE)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX SPCR block.");
                goto fail;
            }
            memcpy(state->spcr, payload, sizeof(state->spcr));
            state->has_spcr = true;
        }
        else if (memcmp(header, "AY\0\0", 4) == 0)
        {
            if (state->has_ay || payload_size != SZX_AY_SIZE)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX AY block.");
                goto fail;
            }
            memcpy(state->ay, payload, sizeof(state->ay));
            state->has_ay = true;
        }
        else if (memcmp(header, "PLTT", 4) == 0)
        {
            if (state->has_ulaplus || payload_size != SZX_PLTT_SIZE ||
                (payload[0] & ~SZX_PLTT_ENABLED) != 0)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX PLTT block.");
                goto fail;
            }
            state->ulaplus_enabled = (payload[0] & SZX_PLTT_ENABLED) != 0;
            state->ulaplus_register = payload[1];
            memcpy(
                state->ulaplus_palette,
                payload + 2,
                sizeof(state->ulaplus_palette));
            state->timex_video_mode = payload[66];
            state->has_ulaplus = true;
        }
        else if (memcmp(header, "DRUM", 4) == 0)
        {
            if (state->has_specdrum || payload_size != 1)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX DRUM block.");
                goto fail;
            }
            state->specdrum_value = payload[0];
            state->has_specdrum = true;
        }
        else if (memcmp(header, "COVX", 4) == 0)
        {
            if (state->has_covox || payload_size != 4)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX COVX block.");
                goto fail;
            }
            state->covox_value = payload[0];
            state->has_covox = true;
        }
        else if (memcmp(header, "USPE", 4) == 0)
        {
            if (state->has_uspeech || payload_size != 1)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX USPE block.");
                goto fail;
            }
            state->has_uspeech = true;
            state->uspeech_paged = payload[0] != 0;
        }
        else if (memcmp(header, "IF1\0", 4) == 0)
        {
            if (state->has_if1 || payload_size < SZX_IF1_BASE_SIZE)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX IF1 block.");
                goto fail;
            }
            const uint16_t flags = spectrum_read_u16(payload);
            const uint16_t rom_size = spectrum_read_u16(payload + 38);
            const size_t stored = payload_size - SZX_IF1_BASE_SIZE;
            if ((flags & ~7u) != 0 || payload[2] == 0 || payload[2] > 8 ||
                (rom_size != 0 && rom_size != ZX_INTERFACE1_ROM_SIZE) ||
                (rom_size == 0 && ((flags & 2) != 0 || stored != 0)))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported SZX Interface 1 ROM or flags.");
                goto fail;
            }
            if (rom_size != 0)
            {
                if ((flags & 2) != 0)
                {
                    size_t expanded = 0;
                    if (!szx_inflate_zlib_bounded(payload + SZX_IF1_BASE_SIZE, stored,
                            state->if1_rom, sizeof(state->if1_rom), &expanded) ||
                        expanded != rom_size)
                    {
                        snprintf(error_buffer, error_buffer_size, "Invalid compressed SZX Interface 1 ROM.");
                        goto fail;
                    }
                }
                else
                {
                    if (stored != rom_size)
                    {
                        snprintf(error_buffer, error_buffer_size, "Invalid SZX Interface 1 ROM size.");
                        goto fail;
                    }
                    memcpy(state->if1_rom, payload + SZX_IF1_BASE_SIZE, rom_size);
                }
                state->has_if1_rom = true;
            }
            state->has_if1 = true;
            state->if1_flags = (uint8_t)flags;
        }
        else if (memcmp(header, "MFCE", 4) == 0)
        {
            uint8_t flags;
            size_t ram_size;
            if (state->has_multiface || payload_size < 2)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX MFCE block.");
                goto fail;
            }
            /* Byte 0 identifies the Multiface model; byte 1 contains paging,
               compression, lockout, and RAM-size flags. The remaining bytes
               are the device RAM image. */
            flags = payload[1];
            ram_size = (flags & SZX_MF_16K_RAM) != 0
                           ? ZX_MULTIFACE_RAM_SIZE
                           : ZX_MULTIFACE_ROM_SIZE;
            if ((flags & SZX_MF_COMPRESSED) != 0)
            {
                if (!szx_inflate_zlib(
                        payload + 2,
                        payload_size - 2,
                        state->multiface_ram,
                        ram_size))
                {
                    snprintf(error_buffer, error_buffer_size, "Could not decompress SZX Multiface RAM.");
                    goto fail;
                }
            }
            else if (payload_size == 2 + ram_size)
            {
                memcpy(state->multiface_ram, payload + 2, ram_size);
            }
            else
            {
                snprintf(error_buffer, error_buffer_size, "Uncompressed SZX Multiface RAM has the wrong size.");
                goto fail;
            }
            state->multiface_flags = flags;
            state->has_multiface = true;
        }
        else if (memcmp(header, "RAMP", 4) == 0)
        {
            uint16_t flags;
            uint8_t page;
            if (payload_size < 3)
            {
                snprintf(error_buffer, error_buffer_size, "Invalid SZX RAMP block.");
                goto fail;
            }
            flags = spectrum_read_u16(payload);
            page = payload[2];
            /* A 48K SZX still uses physical 128K bank IDs: banks 5, 2, and 0
               correspond to the three visible 16KB RAM regions. */
            if (page >= 8 || (flags & ~SZX_RAMP_COMPRESSED) != 0 ||
                state->pages[page] != NULL ||
                (state->model == SPECTRUM_MODEL_48K && page != 0 && page != 2 && page != 5))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid or duplicate SZX RAM page %u.", page);
                goto fail;
            }
            state->pages[page] = (uint8_t *)malloc(SZX_PAGE_SIZE);
            if (state->pages[page] == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Out of memory while decoding SZX RAM.");
                goto fail;
            }
            if ((flags & SZX_RAMP_COMPRESSED) != 0)
            {
                if (!szx_inflate_zlib(
                        payload + 3, payload_size - 3,
                        state->pages[page], SZX_PAGE_SIZE))
                {
                    snprintf(error_buffer, error_buffer_size,
                             "Could not decompress SZX RAM page %u.", page);
                    goto fail;
                }
            }
            else
            {
                if (payload_size != 3 + SZX_PAGE_SIZE)
                {
                    snprintf(error_buffer, error_buffer_size,
                             "Uncompressed SZX RAM page %u is not 16 KB.", page);
                    goto fail;
                }
                memcpy(state->pages[page], payload + 3, SZX_PAGE_SIZE);
            }
            state->page_mask |= (uint8_t)(1u << page);
        }
        /* ZX-State is extensible: blocks for unsupported peripherals can be
           skipped without losing the core machine state. */
        offset += payload_size;
    }

    if (!state->has_z80 || !state->has_spcr ||
        (state->model == SPECTRUM_MODEL_48K && state->page_mask != 0x25u) ||
        (state->model != SPECTRUM_MODEL_48K && state->page_mask != 0xFFu))
    {
        snprintf(error_buffer, error_buffer_size, "SZX snapshot is missing required machine-state blocks.");
        goto fail;
    }
    if (state->z80[28] > 2)
    {
        snprintf(error_buffer, error_buffer_size, "Invalid interrupt mode in SZX Z80R block.");
        goto fail;
    }
    {
        const uint32_t frame_tstates = state->model == SPECTRUM_MODEL_48K
                                           ? 312u * 224u
                                           : state->model == SPECTRUM_MODEL_PENTAGON ? 320u * 224u : 311u * 228u;
        if (spectrum_read_u32(state->z80 + 29) >= frame_tstates)
        {
            snprintf(error_buffer, error_buffer_size, "Invalid frame timing in SZX Z80R block.");
            goto fail;
        }
    }
    return true;

fail:
    spectrum_discard_szx_state(state);
    return false;
}

static void spectrum_restore_szx_cpu(zx_t *machine, const uint8_t *state)
{
    const uint16_t program_counter = spectrum_read_u16(state + 22);
    const uint8_t flags = state[34];
    z80_reset(&machine->cpu);
    machine->cpu.af = spectrum_read_u16(state);
    machine->cpu.bc = spectrum_read_u16(state + 2);
    machine->cpu.de = spectrum_read_u16(state + 4);
    machine->cpu.hl = spectrum_read_u16(state + 6);
    machine->cpu.af2 = spectrum_read_u16(state + 8);
    machine->cpu.bc2 = spectrum_read_u16(state + 10);
    machine->cpu.de2 = spectrum_read_u16(state + 12);
    machine->cpu.hl2 = spectrum_read_u16(state + 14);
    machine->cpu.ix = spectrum_read_u16(state + 16);
    machine->cpu.iy = spectrum_read_u16(state + 18);
    machine->cpu.sp = spectrum_read_u16(state + 20);
    machine->cpu.i = state[24];
    machine->cpu.r = state[25];
    machine->cpu.iff1 = state[26] != 0;
    machine->cpu.iff2 = state[27] != 0;
    machine->cpu.im = state[28];
    machine->cpu.wz = spectrum_read_u16(state + 35);
    machine->cpu.suppress_int = (flags & 0x01u) != 0;
    machine->pins = z80_prefetch(&machine->cpu, program_counter);
    if ((flags & 0x02u) != 0)
    {
        /* chips keeps PC on the HALT opcode while the bus repeats its fetch. */
        machine->cpu.pc--;
        machine->pins |= Z80_HALT;
    }
}

static void spectrum_restore_szx_timing(zx_t *machine, const uint8_t *state)
{
    const uint32_t frame_tstate = spectrum_read_u32(state + 29);
    const uint8_t interrupt_cycles = state[33];
    const uint32_t line_position = frame_tstate % (uint32_t)machine->scanline_period;

    /* tick_count is the monotonic clock the tape player, WD1772 sync
       and +3 FDC readiness all key off; rewinding it to a frame-relative
       value would wedge them against deadlines from the old timeline.
       Only the frame phase is restored. */
    machine->frame_tstate = frame_tstate;
    memset(&machine->plus3_fdc, 0, sizeof(machine->plus3_fdc));
    machine->scanline_y = (int)(frame_tstate / (uint32_t)machine->scanline_period);
    machine->scanline_counter = machine->scanline_period - (int)line_position;
    machine->int_counter = interrupt_cycles != 0 ? (int)interrupt_cycles - 1 : 0;
    if (interrupt_cycles != 0)
    {
        machine->pins |= Z80_INT;
        machine->cpu.int_bits |= Z80_INT;
    }
    else
    {
        machine->pins &= ~Z80_INT;
        machine->cpu.int_bits &= ~Z80_INT;
    }
}

bool spectrum_load_snapshot_szx_data(
    Spectrum *spec,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    SpectrumSzxState state;
    if (spec == NULL || data == NULL ||
        !spectrum_parse_szx(data, data_size, &state, error_buffer, error_buffer_size))
    {
        return false;
    }
    if (state.has_if1 && (state.if1_flags & 1) != 0 &&
        (state.model == SPECTRUM_MODEL_PLUS2A || state.model == SPECTRUM_MODEL_PLUS3 ||
         (!state.has_if1_rom && !spec->interface1_rom_loaded)))
    {
        snprintf(error_buffer, error_buffer_size, "This SZX needs Interface 1 and an 8 KB Interface 1 ROM.");
        spectrum_discard_szx_state(&state);
        return false;
    }
    if (state.has_uspeech && !spec->uspeech_rom_loaded)
    {
        /* Same guard as Interface 1: paging in a µSpeech ROM that was never
           loaded overlays 0000h-0FFFh with zeros and destroys the vectors. */
        snprintf(error_buffer, error_buffer_size, "This SZX needs µSpeech and a 2 KB µSpeech ROM.");
        spectrum_discard_szx_state(&state);
        return false;
    }
    if ((!spec->machine_ready ||
         !spectrum_snapshot_model_compatible(state.model, spec->model)) &&
        !spectrum_rebuild_for_model(spec, state.model, error_buffer, error_buffer_size))
    {
        spectrum_discard_szx_state(&state);
        return false;
    }
    zx_unpage_peripherals(&spec->machine);
    spec->machine.ula_timing = state.late_ula &&
        !spec->machine.pentagon &&
        spec->machine.type != ZX_TYPE_PLUS2A && spec->machine.type != ZX_TYPE_PLUS3
        ? ZX_ULA_TIMING_LATE : ZX_ULA_TIMING_STANDARD;

    if (state.model == SPECTRUM_MODEL_48K)
    {
        /* The chips 48K backend stores visible RAM in address order, whereas
           SZX names the same regions by physical bank number. */
        memcpy(spec->machine.ram[0], state.pages[5], SZX_PAGE_SIZE);
        memcpy(spec->machine.ram[1], state.pages[2], SZX_PAGE_SIZE);
        memcpy(spec->machine.ram[2], state.pages[0], SZX_PAGE_SIZE);
    }
    else
    {
        for (unsigned page = 0; page < 8; ++page)
        {
            memcpy(spec->machine.ram[page], state.pages[page], SZX_PAGE_SIZE);
        }
        spec->machine.memory_paging_disabled = false;
        if (state.model == SPECTRUM_MODEL_PLUS2A ||
            state.model == SPECTRUM_MODEL_PLUS3)
        {
            /* Restore both paging latches before rebuilding the +2A/+3 map;
               1FFD may select an all-RAM layout instead of a ROM at 0000h. */
            spec->machine.last_mem_config = state.spcr[1];
            spec->machine.last_plus3_mem_config = state.spcr[2];
            spec->machine.display_ram_bank = (state.spcr[1] & 0x08u) ? 7 : 5;
            _zx_update_memory_map_plus3(&spec->machine);
            spec->machine.memory_paging_disabled = (state.spcr[1] & 0x20u) != 0;
        }
        else
        {
            _zx_update_memory_map_zx128(&spec->machine, state.spcr[1]);
        }
    }
    ay38910_reset(&spec->machine.ay);
    if (state.has_ay)
    {
        for (uint8_t reg = 0; reg < AY38910_NUM_REGISTERS; ++reg)
        {
            ay38910_set_register(&spec->machine.ay, reg, state.ay[2 + reg]);
        }
        ay38910_set_addr_latch(&spec->machine.ay, state.ay[1] & 0x0Fu);
    }
    _zx_ulaplus_reset(&spec->machine);
    if (state.has_ulaplus)
    {
        spec->machine.ulaplus_register = state.ulaplus_register;
        spec->machine.ulaplus_enabled = state.ulaplus_enabled;
        spec->machine.ulaplus_mode = state.ulaplus_enabled ? 1 : 0;
        spec->machine.timex_video_mode = state.timex_video_mode;
        memcpy(
            spec->machine.ulaplus_palette,
            state.ulaplus_palette,
            sizeof(spec->machine.ulaplus_palette));
        _zx_ulaplus_begin_scanline(&spec->machine);
    }
    spectrum_set_expansion_audio(
        spec,
        /* Bit 0 of the AY block identifies a Fuller Box AY on a 48K machine. */
        state.model == SPECTRUM_MODEL_48K && state.has_ay &&
            (state.ay[0] & 0x01u) != 0,
        state.has_specdrum,
        state.has_covox);
    spec->machine.specdrum_value = state.specdrum_value;
    spec->machine.covox_value = state.covox_value;
    /* ZXSTUSPEECH: block presence enables µSpeech; absent means off. */
    spectrum_set_uspeech_enabled(spec, state.has_uspeech);
    if (state.has_uspeech && state.uspeech_paged)
    {
        _zx_uspeech_page(&spec->machine);
    }
    if (state.has_if1)
    {
        if (state.has_if1_rom)
        {
            memcpy(spec->interface1_rom, state.if1_rom, sizeof(state.if1_rom));
            memcpy(spec->machine.interface1_rom, state.if1_rom, sizeof(state.if1_rom));
            spec->interface1_rom_loaded = true;
        }
        spec->machine.interface1_enabled = (state.if1_flags & 1) != 0;
        if (spec->machine.interface1_enabled && (state.if1_flags & 4) != 0)
            _zx_interface1_page(&spec->machine);
    }
    spec->machine.multiface_software_lockout = false;
    spec->machine.multiface_red_button_disabled = false;
    spec->machine.multiface_16k_ram_mode = state.has_multiface &&
                                           (state.multiface_flags & SZX_MF_16K_RAM) != 0;
    spectrum_set_multiface_enabled(
        spec,
        state.has_multiface &&
            (state.multiface_flags & SZX_MF_DISABLED) == 0);
    if (state.has_multiface && spec->machine.multiface_enabled)
    {
        memcpy(
            spec->machine.multiface_ram,
            state.multiface_ram,
            sizeof(state.multiface_ram));
        spec->machine.multiface_software_lockout =
            (state.multiface_flags & SZX_MF_SOFTWARE_LOCKOUT) != 0;
        spec->machine.multiface_red_button_disabled =
            (state.multiface_flags & SZX_MF_RED_BUTTON_DISABLED) != 0;
        if ((state.multiface_flags & SZX_MF_PAGED) != 0)
        {
            _zx_multiface_page(&spec->machine);
        }
    }
    spectrum_restore_szx_cpu(&spec->machine, state.z80);
    spectrum_restore_szx_timing(&spec->machine, state.z80);
    spec->machine.border_color = state.spcr[0] & 0x07u;
    spec->machine.last_fe_out = state.spcr[3];
    beeper_set(&spec->machine.beeper, (state.spcr[3] & 0x10u) != 0);
    spectrum_discard_szx_state(&state);
    zx_refresh_display(&spec->machine);
    spectrum_render_frame(spec);
    return true;
}

/* Loads a `.z80` snapshot file, switches the backend model when necessary,
   then asks the chips ZX implementation to restore the machine state. */
bool spectrum_load_snapshot_z80_data(
    Spectrum *spec,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    Spectrum *previous_spec;
    SpectrumModel snapshot_model;

    if (!spectrum_detect_snapshot_model_data(data, data_size, &snapshot_model))
    {
        snprintf(error_buffer, error_buffer_size, "Unsupported or corrupt .z80 snapshot.");
        return false;
    }

    /* Spectrum contains the emulated RAM and framebuffer and is too large for
       a safe worker-thread stack backup. Keep the transactional rollback copy
       on the heap in case the core rejects a damaged snapshot after a model
       rebuild has already taken place. */
    previous_spec = (Spectrum *)malloc(sizeof(*previous_spec));
    if (previous_spec == NULL)
    {
        snprintf(error_buffer, error_buffer_size,
                 "Out of memory while preparing to load .z80 snapshot.");
        return false;
    }
    *previous_spec = *spec;

    if (!spec->machine_ready ||
        !spectrum_snapshot_model_compatible(snapshot_model, spec->model))
    {
        if (!spectrum_rebuild_for_model(spec, snapshot_model, error_buffer, error_buffer_size))
        {
            free(previous_spec);
            return false;
        }
    }

    zx_unpage_peripherals(&spec->machine);
    if (!zx_quickload(&spec->machine, (chips_range_t){.ptr = (void *)data, .size = data_size}))
    {
        *spec = *previous_spec;
        free(previous_spec);
        snprintf(
            error_buffer,
            error_buffer_size,
            "Could not load .z80 snapshot into the current machine.");
        return false;
    }

    free(previous_spec);
    _zx_ulaplus_reset(&spec->machine);
    zx_refresh_display(&spec->machine);
    spectrum_render_frame(spec);
    return true;
}
