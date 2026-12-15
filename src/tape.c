#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#endif

#include "tape.h"

#include "chips/chips_common.h"
#include "chips/z80.h"
#include "chips/beeper.h"
#include "chips/ay38910.h"
#include "chips/sp0256.h"
#include "chips/mem.h"
#include "chips/kbd.h"
#include "chips/clk.h"
#include "systems/zx.h"
#include "szx_inflate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(MAX_PATH)
#define MAX_PATH 1024
#endif

enum {
    TAPE_TZX_HEADER_SIZE = 10,
    TAPE_TZX_LOOP_DEPTH = 16,
    TAPE_TZX_MAX_BLOCK_EXECUTIONS = 1000000,
    TAPE_TZX_MAX_GENERALIZED_SYMBOLS = 4000000,
    TAPE_FILE_MAX_SIZE = 128 * 1024 * 1024,
    TAPE_PILOT_PULSE_TICKS = 2168,
    TAPE_SYNC1_PULSE_TICKS = 667,
    TAPE_SYNC2_PULSE_TICKS = 735,
    TAPE_ZERO_PULSE_TICKS = 855,
    TAPE_ONE_PULSE_TICKS = 1710,
    TAPE_HEADER_PILOT_PULSES = 8063,
    TAPE_DATA_PILOT_PULSES = 3223,
    TAPE_TAP_BLOCK_PAUSE_MS = 1000,
    TAPE_DECODE_BASE_WORK = 65536,
    TAPE_DECODE_WORK_PER_BYTE = 512,
    TAPE_MAX_DECODE_WORK = 8 * 1024 * 1024,
    TAPE_MAX_SEGMENTS = 8 * 1024 * 1024
};

typedef struct TapeBuilder {
    TapePlayer *player;
    bool current_level;
    size_t work_remaining;
} TapeBuilder;

typedef struct TapeTzxLoop {
    size_t body_block_index;
    uint16_t remaining;
} TapeTzxLoop;

typedef struct TapeTzxDirectory {
    size_t *offsets;
    size_t count;
    size_t capacity;
} TapeTzxDirectory;

typedef struct TapeTzxCall {
    const uint8_t *offsets;
    size_t call_block_index;
    size_t return_block_index;
    uint16_t count;
    uint16_t next;
    bool active;
} TapeTzxCall;

static bool tape_is_standard_header_block(const TapeBlock *block, uint8_t *type_out) {
    if (block == NULL || block->length != 19 || block->bytes == NULL || block->bytes[0] != 0x00) {
        return false;
    }
    if (type_out != NULL) {
        *type_out = block->bytes[1];
    }
    return true;
}

static bool tape_program_uses_128_basic_tokens(const TapeBlock *block) {
    if (block == NULL || block->length < 3 || block->bytes == NULL || block->bytes[0] != 0xFF) {
        return false;
    }

    for (size_t i = 1; i + 1 < block->length; ++i) {
        if (block->bytes[i] == 0xA3 || block->bytes[i] == 0xA4) {
            return true;
        }
    }
    return false;
}

bool tape_first_header_name(const TapePlayer *player, char *name, size_t name_size) {
    if (player == NULL || name == NULL || name_size == 0) {
        return false;
    }
    name[0] = '\0';
    for (size_t i = 0; i < player->block_count; ++i) {
        const TapeBlock *block = &player->blocks[i];
        if (block->bytes == NULL || block->length < 19 ||
            block->bytes[0] != 0x00) {
            continue;
        }
        size_t copy = 10;
        if (copy >= name_size) {
            copy = name_size - 1;
        }
        memcpy(name, &block->bytes[2], copy);
        name[copy] = '\0';
        while (copy > 0 && (name[copy - 1] == ' ' || name[copy - 1] == '\0')) {
            name[--copy] = '\0';
        }
        return copy > 0;
    }
    return false;
}

/* Removes the temporary file used while writing a tape image, so the caller
   does not depend on a platform-specific deletion routine. */
static void tape_remove_file(const char *path) {
#if defined(_WIN32)
    DeleteFileA(path);
#else
    remove(path);
#endif
}

bool tape_write_tap(
    const char *path,
    TapeSaveKind kind,
    const char *name,
    uint16_t header_param1,
    uint16_t length,
    uint16_t header_param2,
    const uint8_t *data,
    char *error_buffer,
    size_t error_buffer_size)
{
    enum { TAPE_HEADER_BLOCK_LENGTH = 19 };
    FILE *file;
    char temporary_path[MAX_PATH];
    uint8_t header[TAPE_HEADER_BLOCK_LENGTH];
    uint8_t block_length[2];
    uint8_t checksum;
    size_t data_payload;
    bool ok = false;

    if (path == NULL || path[0] == '\0') {
        snprintf(error_buffer, error_buffer_size, "No tape file path was supplied.");
        return false;
    }
    if (data == NULL || (size_t)length + 2u > 0xFFFFu) {
        snprintf(error_buffer, error_buffer_size, "The requested data cannot be represented as a TAP block.");
        return false;
    }

#if defined(_WIN32)
    {
        char directory[MAX_PATH];
        const char *last_forward_slash = strrchr(path, '/');
        const char *last_backslash = strrchr(path, '\\');
        const char *last_separator = last_forward_slash;

        if (last_separator == NULL ||
            (last_backslash != NULL && last_backslash > last_separator)) {
            last_separator = last_backslash;
        }
        if (last_separator == NULL) {
            snprintf(directory, sizeof(directory), ".");
        } else {
            const size_t directory_length = (size_t)(last_separator - path) + 1u;
            if (directory_length >= sizeof(directory)) {
                snprintf(error_buffer, error_buffer_size, "The tape file path is too long.");
                return false;
            }
            memcpy(directory, path, directory_length);
            directory[directory_length] = '\0';
        }
        /* Create the temporary file with CREATE_NEW under a generated
           name, so a planted symlink cannot redirect the write. */
        file = NULL;
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            HANDLE handle;
            if (snprintf(temporary_path, sizeof(temporary_path),
                         "%szxt%lu%llu%u.tmp", directory,
                         (unsigned long)GetCurrentProcessId(),
                         (unsigned long long)GetTickCount64(), attempt) >=
                (int)sizeof(temporary_path)) {
                snprintf(error_buffer, error_buffer_size, "The tape file path is too long.");
                return false;
            }
            handle = CreateFileA(temporary_path, GENERIC_WRITE, 0, NULL,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (handle != INVALID_HANDLE_VALUE) {
                file = _fdopen(_open_osfhandle((intptr_t)handle, _O_BINARY), "wb");
                if (file == NULL) {
                    CloseHandle(handle);
                    tape_remove_file(temporary_path);
                }
                break;
            }
            if (GetLastError() != ERROR_FILE_EXISTS) {
                break;
            }
        }
        if (file == NULL) {
            snprintf(error_buffer, error_buffer_size, "Could not create a temporary tape file.");
            return false;
        }
    }
#else
    if (snprintf(temporary_path, sizeof(temporary_path), "%s.tmp", path) >=
        (int)sizeof(temporary_path)) {
        snprintf(error_buffer, error_buffer_size, "The tape file path is too long.");
        return false;
    }
#endif

    header[0] = 0x00;
    header[1] = (kind == TAPE_SAVE_PROG) ? 0x00u : 0x03u;
    memset(&header[2], ' ', 10);
    if (name != NULL) {
        size_t copy = strlen(name);
        if (copy > 10) {
            copy = 10;
        }
        memcpy(&header[2], name, copy);
    }
    header[12] = (uint8_t)(length & 0xFFu);
    header[13] = (uint8_t)(length >> 8);
    header[14] = (uint8_t)(header_param1 & 0xFFu);
    header[15] = (uint8_t)(header_param1 >> 8);
    header[16] = (uint8_t)(header_param2 & 0xFFu);
    header[17] = (uint8_t)(header_param2 >> 8);
    checksum = 0;
    for (size_t i = 0; i < 18; ++i) {
        checksum ^= header[i];
    }
    header[18] = checksum;

#if !defined(_WIN32)
    file = fopen(temporary_path, "wb");
#endif
    if (file == NULL) {
        tape_remove_file(temporary_path);
        snprintf(error_buffer, error_buffer_size, "Could not open the tape file for writing.");
        return false;
    }

    block_length[0] = (uint8_t)(TAPE_HEADER_BLOCK_LENGTH & 0xFFu);
    block_length[1] = (uint8_t)(TAPE_HEADER_BLOCK_LENGTH >> 8);
    if (fwrite(block_length, 1, sizeof(block_length), file) != sizeof(block_length) ||
        fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
        ok = false;
    }
    else {
        data_payload = (size_t)length + 2u;
        block_length[0] = (uint8_t)(data_payload & 0xFFu);
        block_length[1] = (uint8_t)(data_payload >> 8);
        checksum = 0xFF;
        ok = fwrite(block_length, 1, sizeof(block_length), file) == sizeof(block_length);
        if (ok) {
            ok = fputc(0xFF, file) != EOF;
        }
        for (size_t i = 0; ok && i < (size_t)length; ++i) {
            checksum ^= data[i];
            ok = fputc(data[i], file) != EOF;
        }
        if (ok) {
            ok = fputc(checksum, file) != EOF;
        }
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        tape_remove_file(temporary_path);
        snprintf(error_buffer, error_buffer_size, "Could not save the complete tape file.");
        return false;
    }
#if defined(_WIN32)
    if (!MoveFileExA(
            temporary_path,
            path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        tape_remove_file(temporary_path);
        snprintf(error_buffer, error_buffer_size, "Could not replace the destination tape file.");
        return false;
    }
#else
    /* rename() cannot be relied on to overwrite, so drop the target first. */
    remove(path);
    if (rename(temporary_path, path) != 0) {
        tape_remove_file(temporary_path);
        snprintf(error_buffer, error_buffer_size, "Could not replace the destination tape file.");
        return false;
    }
#endif
    return true;
}

/* Bare 16 KB data blocks without a preceding header are the classic shape of
   a 128K multi-bank loader; 48K programs have no reason to dump whole RAM
   banks, so a couple of them pin the machine to a 128K model. */
static bool tape_has_full_ram_banks(const TapePlayer *player) {
    size_t bank_count = 0;

    for (size_t i = 0; i < player->block_count; ++i) {
        const TapeBlock *block = &player->blocks[i];
        const TapeBlock *previous = i > 0 ? &player->blocks[i - 1] : NULL;
        if (block->length == 16386u &&
            block->bytes != NULL &&
            block->bytes[0] == 0xFF &&
            (previous == NULL ||
             previous->length == 0 ||
             previous->bytes[0] != 0x00)) {
            if (++bank_count >= 2) {
                return true;
            }
        }
    }
    return false;
}

/* Classifies the likely ROM-side autoload path from the first indexed blocks.
   Ambiguous tapes fall back to 48 BASIC because most standard program images
   use a 48K loader even when opened from a 128K-capable frontend. */
static TapeAutoloadTarget tape_detect_autoload_target(const TapePlayer *player) {
    uint8_t first_type;

    if (player == NULL) {
        return TAPE_AUTOLOAD_TARGET_UNKNOWN;
    }
    if (player->autoload_target == TAPE_AUTOLOAD_TARGET_128_MENU) {
        return TAPE_AUTOLOAD_TARGET_128_MENU;
    }
    if (player->block_count == 0) {
        return TAPE_AUTOLOAD_TARGET_UNKNOWN;
    }
    if (tape_has_full_ram_banks(player)) {
        return TAPE_AUTOLOAD_TARGET_128_MENU;
    }
    if (!tape_is_standard_header_block(&player->blocks[0], &first_type)) {
        return TAPE_AUTOLOAD_TARGET_48_BASIC;
    }
    if (first_type != 0x00) {
        return TAPE_AUTOLOAD_TARGET_48_BASIC;
    }
    if (player->block_count > 1 && tape_program_uses_128_basic_tokens(&player->blocks[1])) {
        return TAPE_AUTOLOAD_TARGET_128_MENU;
    }
    return TAPE_AUTOLOAD_TARGET_48_BASIC;
}

static bool tape_reserve_blocks(TapePlayer *player, size_t additional_count) {
    TapeBlock *blocks;
    size_t required;
    size_t new_capacity;

    if (additional_count > SIZE_MAX - player->block_count) {
        return false;
    }
    required = player->block_count + additional_count;
    if (required <= player->block_capacity) {
        return true;
    }

    new_capacity = (player->block_capacity > 0) ? player->block_capacity : 64;
    while (new_capacity < required) {
        if (new_capacity > (SIZE_MAX / 2)) {
            new_capacity = required;
            break;
        }
        new_capacity *= 2;
    }

    blocks = (TapeBlock *)realloc(player->blocks, new_capacity * sizeof(TapeBlock));
    if (blocks == NULL) {
        return false;
    }
    player->blocks = blocks;
    player->block_capacity = new_capacity;
    return true;
}

static bool tape_append_fast_block(
    TapePlayer *player,
    const uint8_t *data,
    size_t length,
    size_t resume_segment_index
) {
    TapeBlock *block;

    if (!tape_reserve_blocks(player, 1)) {
        return false;
    }
    block = &player->blocks[player->block_count++];
    /* Zero-length blocks keep a NULL buffer; malloc(0) may legitimately
       return NULL and must not be mistaken for running out of memory. */
    block->bytes = NULL;
    if (length > 0) {
        block->bytes = (uint8_t *)malloc(length);
        if (block->bytes == NULL) {
            player->block_count--;
            return false;
        }
        memcpy(block->bytes, data, length);
    }
    block->length = length;
    block->resume_segment_index = resume_segment_index;
    return true;
}

static void tape_set_error(char *buffer, size_t buffer_size, const char *message, const char *path) {
    if (buffer == NULL || buffer_size == 0) {
        return;
    }
    if (path != NULL && path[0] != '\0') {
        snprintf(buffer, buffer_size, "%s: %s", message, path);
    } else {
        snprintf(buffer, buffer_size, "%s", message);
    }
}

static uint16_t tape_read_u16(const uint8_t *ptr) {
    return (uint16_t)(ptr[0] | (ptr[1] << 8));
}

static uint32_t tape_read_u24(const uint8_t *ptr) {
    return (uint32_t)ptr[0] |
        ((uint32_t)ptr[1] << 8) |
        ((uint32_t)ptr[2] << 16);
}

static uint32_t tape_read_u32(const uint8_t *ptr) {
    return (uint32_t)ptr[0] |
        ((uint32_t)ptr[1] << 8) |
        ((uint32_t)ptr[2] << 16) |
        ((uint32_t)ptr[3] << 24);
}

static uint8_t tape_cp_flags(uint8_t left, uint8_t right) {
    const uint8_t result = (uint8_t)(left - right);
    uint8_t flags = Z80_NF | (result & (Z80_SF | Z80_YF | Z80_XF));

    if (result == 0) {
        flags |= Z80_ZF;
    }
    if (((left ^ right ^ result) & 0x10u) != 0) {
        flags |= Z80_HF;
    }
    if (((left ^ right) & (left ^ result) & 0x80u) != 0) {
        flags |= Z80_PF;
    }
    if (left < right) {
        flags |= Z80_CF;
    }
    return flags;
}

static bool tape_has_bytes(size_t offset, size_t count, size_t total) {
    return offset <= total && count <= (total - offset);
}

static uint32_t tape_ms_to_ticks(uint32_t tick_hz, uint16_t duration_ms) {
    if (duration_ms == 0 || tick_hz == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)duration_ms * (uint64_t)tick_hz + 999u) / 1000u);
}

static bool tape_tstates_to_ticks(uint32_t tick_hz, uint32_t tstates, uint32_t *ticks_out) {
    uint64_t ticks;
    if (tstates == 0 || ticks_out == NULL) {
        return false;
    }
    ticks = ((uint64_t)tstates * tick_hz + 1749999u) / 3500000u;
    if (ticks == 0) {
        ticks = 1;
    }
    if (ticks > UINT32_MAX) {
        return false;
    }
    *ticks_out = (uint32_t)ticks;
    return true;
}

static bool tape_reserve_segments(TapePlayer *player, size_t additional_count) {
    TapeSegment *segments;
    size_t required;
    size_t new_capacity;

    if (additional_count > SIZE_MAX - player->segment_count) {
        return false;
    }
    required = player->segment_count + additional_count;
    if (required > TAPE_MAX_SEGMENTS || required > SIZE_MAX / sizeof(*segments)) {
        return false;
    }
    if (required <= player->segment_capacity) {
        return true;
    }

    new_capacity = (player->segment_capacity > 0) ? player->segment_capacity : 1024;
    while (new_capacity < required) {
        if (new_capacity > (SIZE_MAX / sizeof(*segments)) / 2) {
            new_capacity = required;
            break;
        }
        new_capacity *= 2;
    }

    segments = (TapeSegment *)realloc(player->segments, new_capacity * sizeof(TapeSegment));
    if (segments == NULL) {
        return false;
    }
    player->segments = segments;
    player->segment_capacity = new_capacity;
    return true;
}

/* Limits decoded waveform work relative to the source size while retaining a
   generous allowance for short standard blocks and pilot tones. */
static size_t tape_decode_work_budget(size_t source_size) {
    if (source_size >= (TAPE_MAX_DECODE_WORK - TAPE_DECODE_BASE_WORK) /
            TAPE_DECODE_WORK_PER_BYTE) {
        return TAPE_MAX_DECODE_WORK;
    }
    return TAPE_DECODE_BASE_WORK + (source_size * TAPE_DECODE_WORK_PER_BYTE);
}

static bool tape_consume_work(TapeBuilder *builder, size_t amount) {
    if (amount > builder->work_remaining) {
        return false;
    }
    builder->work_remaining -= amount;
    return true;
}

static bool tape_append_level(
    TapePlayer *player,
    uint32_t duration_ticks,
    bool level_high,
    bool is_pause)
{
    TapeSegment *segment;

    if (duration_ticks == 0) {
        return true;
    }
    /* Never extend a segment that precedes a recorded fast-load resume point,
       or resuming there would skip the merged waveform. */
    if (player->segment_count > player->merge_floor) {
        segment = &player->segments[player->segment_count - 1];
        if (segment->level_high == level_high && segment->is_pause == is_pause &&
            segment->stop_after == TAPE_STOP_NONE) {
            if (segment->duration_ticks > UINT32_MAX - duration_ticks) {
                return false;
            }
            segment->duration_ticks += duration_ticks;
            return true;
        }
    }
    if (!tape_reserve_segments(player, 1)) {
        return false;
    }
    segment = &player->segments[player->segment_count++];
    segment->duration_ticks = duration_ticks;
    segment->level_high = level_high;
    segment->is_pause = is_pause;
    segment->stop_after = TAPE_STOP_NONE;
    return true;
}

static bool tape_mark_stop(TapePlayer *player, TapeStopMode stop_mode) {
    TapeSegment *segment;

    if (player->segment_count > 0) {
        segment = &player->segments[player->segment_count - 1];
        if (segment->duration_ticks == 0) {
            if (stop_mode == TAPE_STOP_ALWAYS || segment->stop_after == TAPE_STOP_NONE) {
                segment->stop_after = stop_mode;
            }
            return true;
        }
    }
    if (!tape_reserve_segments(player, 1)) {
        return false;
    }
    segment = &player->segments[player->segment_count++];
    segment->duration_ticks = 0;
    segment->level_high = false;
    segment->is_pause = false;
    segment->stop_after = stop_mode;
    return true;
}

static bool tape_append_pulse(TapeBuilder *builder, uint32_t duration_ticks) {
    uint32_t machine_ticks;
    if (!tape_consume_work(builder, 1)) {
        return false;
    }
    builder->current_level = !builder->current_level;
    /* A zero-length TZX pulse only flips the signal polarity. */
    if (duration_ticks == 0) {
        return true;
    }
    if (!tape_tstates_to_ticks(builder->player->tick_hz, duration_ticks, &machine_ticks)) {
        return false;
    }
    return tape_append_level(
        builder->player,
        machine_ticks,
        builder->current_level,
        false);
}

static bool tape_append_pause(TapeBuilder *builder, uint16_t duration_ms) {
    uint32_t duration_ticks;
    uint32_t finishing_ticks;

    if (duration_ms == 0) {
        return true;
    }
    if (!tape_consume_work(builder, 2)) {
        return false;
    }

    duration_ticks = tape_ms_to_ticks(builder->player->tick_hz, duration_ms);
    finishing_ticks = tape_ms_to_ticks(builder->player->tick_hz, 1);
    if (finishing_ticks > duration_ticks) {
        finishing_ticks = duration_ticks;
    }

    /* TZX pauses first finish the preceding pulse at the opposite level for
       at least 1 ms, then hold EAR low for the rest of the pause. */
    builder->current_level = !builder->current_level;
    if (!tape_append_level(
            builder->player,
            finishing_ticks,
            builder->current_level,
            true)) {
        return false;
    }
    builder->current_level = false;
    return tape_append_level(
        builder->player,
        duration_ticks - finishing_ticks,
        false,
        true);
}

static bool tape_append_direct_samples(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint8_t used_bits_last,
    uint16_t sample_ticks
) {
    if (length == 0) {
        return true;
    }
    if (sample_ticks == 0 || used_bits_last == 0 || used_bits_last > 8) {
        return false;
    }

    for (size_t index = 0; index < length; ++index) {
        const int bits_in_byte = (index + 1 == length) ? used_bits_last : 8;
        for (int bit = 7; bit >= 8 - bits_in_byte; --bit) {
            uint32_t machine_ticks;
            builder->current_level = (data[index] & (1u << bit)) != 0;
            if (!tape_consume_work(builder, 1) ||
                !tape_tstates_to_ticks(builder->player->tick_hz, sample_ticks, &machine_ticks) ||
                !tape_append_level(
                    builder->player,
                    machine_ticks,
                    builder->current_level,
                    false)) {
                return false;
            }
        }
    }
    return true;
}

static bool tape_append_generalized_symbol(
    TapeBuilder *builder,
    const uint8_t *definition,
    uint8_t max_pulses
) {
    const uint8_t polarity = definition[0] & 0x03u;

    /* Charge work per symbol as well as per pulse: a zero-pulse symbol
       otherwise iterates for free and looped blocks can force billions
       of no-op appends past the per-block symbol cap. */
    if (!tape_consume_work(builder, 1)) {
        return false;
    }
    if (polarity == 0) {
        builder->current_level = !builder->current_level;
    } else if (polarity == 2) {
        builder->current_level = false;
    } else if (polarity == 3) {
        builder->current_level = true;
    }

    for (uint8_t pulse_index = 0; pulse_index < max_pulses; ++pulse_index) {
        const uint16_t pulse_ticks = tape_read_u16(&definition[1u + ((size_t)pulse_index * 2u)]);
        uint32_t machine_ticks;
        if (pulse_ticks == 0) {
            break;
        }
        if (pulse_index > 0) {
            builder->current_level = !builder->current_level;
        }
        if (!tape_consume_work(builder, 1) ||
            !tape_tstates_to_ticks(builder->player->tick_hz, pulse_ticks, &machine_ticks) ||
            !tape_append_level(
                builder->player,
                machine_ticks,
                builder->current_level,
                false)) {
            return false;
        }
    }
    return true;
}

static bool tape_append_csw_rle(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint32_t sample_rate,
    uint32_t expected_pulses
) {
    size_t offset = 0;
    uint32_t pulse_count = 0;

    if (sample_rate == 0) {
        return false;
    }
    while (offset < length) {
        uint32_t samples = data[offset++];
        uint64_t scaled_ticks;

        if (samples == 0) {
            if (!tape_has_bytes(offset, 4, length)) {
                return false;
            }
            samples = tape_read_u32(&data[offset]);
            offset += 4;
        }
        if (samples == 0) {
            return false;
        }
        scaled_ticks = ((uint64_t)samples * 3500000u + (sample_rate / 2u)) / sample_rate;
        if (scaled_ticks == 0) {
            scaled_ticks = 1;
        }
        uint32_t machine_ticks;
        if (scaled_ticks > UINT32_MAX || !tape_consume_work(builder, 1) ||
            !tape_tstates_to_ticks(builder->player->tick_hz, (uint32_t)scaled_ticks, &machine_ticks) ||
            !tape_append_level(builder->player, machine_ticks, builder->current_level, false)) {
            return false;
        }
        /* CSW begins at the current level and finishes at the last played level. */
        if (offset < length)
            builder->current_level = !builder->current_level;
        pulse_count++;
    }
    return pulse_count == expected_pulses;
}

/* CSW compression type 0: pulse durations are stored uncompressed as
   little-endian 16-bit counts in units of 1/sample_rate seconds. */
static bool tape_append_csw_raw(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint32_t sample_rate,
    uint32_t expected_pulses
) {
    if (sample_rate == 0 || length < (size_t)expected_pulses * 2u) {
        return false;
    }
    for (uint32_t pulse = 0; pulse < expected_pulses; ++pulse) {
        const uint32_t samples = tape_read_u16(&data[2u * pulse]);
        uint64_t scaled_ticks;
        uint32_t machine_ticks;
        if (samples == 0) {
            return false;
        }
        scaled_ticks = ((uint64_t)samples * 3500000u + (sample_rate / 2u)) / sample_rate;
        if (scaled_ticks == 0) {
            scaled_ticks = 1;
        }
        if (scaled_ticks > UINT32_MAX || !tape_consume_work(builder, 1) ||
            !tape_tstates_to_ticks(builder->player->tick_hz, (uint32_t)scaled_ticks, &machine_ticks) ||
            !tape_append_level(builder->player, machine_ticks, builder->current_level, false)) {
            return false;
        }
        if (pulse + 1u < expected_pulses) {
            builder->current_level = !builder->current_level;
        }
    }
    return true;
}

static bool tape_append_csw_zrle(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint32_t sample_rate,
    uint32_t expected_pulses)
{
    uint8_t *expanded;
    size_t capacity;
    size_t expanded_size = 0;
    bool ok;

    if (expected_pulses == 0 || expected_pulses > TAPE_MAX_SEGMENTS) {
        return false;
    }
    capacity = (size_t)expected_pulses * 5u;
    expanded = (uint8_t *)malloc(capacity);
    if (expanded == NULL) {
        return false;
    }
    ok = szx_inflate_zlib_bounded(
            data, length, expanded, capacity, &expanded_size) &&
        tape_append_csw_rle(
            builder,
            expanded,
            expanded_size,
            sample_rate,
            expected_pulses);
    free(expanded);
    return ok;
}

static bool tape_append_data_bits(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint8_t used_bits_last,
    uint16_t zero_pulse_ticks,
    uint16_t one_pulse_ticks
) {
    size_t index;

    if (length == 0) {
        return true;
    }

    for (index = 0; index < length; ++index) {
        int bits_in_byte = 8;
        if (index + 1 == length && used_bits_last > 0 && used_bits_last < 8) {
            bits_in_byte = used_bits_last;
        }

        for (int bit = 7; bit >= (8 - bits_in_byte); --bit) {
            const uint16_t pulse_ticks = (data[index] & (1u << bit)) ? one_pulse_ticks : zero_pulse_ticks;
            if (!tape_append_pulse(builder, pulse_ticks) || !tape_append_pulse(builder, pulse_ticks)) {
                return false;
            }
        }
    }
    return true;
}

static bool tape_append_standard_block(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint16_t pause_ms,
    size_t *resume_segment_index_out
) {
    uint16_t pilot_count;

    pilot_count = (length > 0 && data[0] < 0x80) ? TAPE_HEADER_PILOT_PULSES : TAPE_DATA_PILOT_PULSES;
    for (uint16_t pulse_index = 0; pulse_index < pilot_count; ++pulse_index) {
        if (!tape_append_pulse(builder, TAPE_PILOT_PULSE_TICKS)) {
            return false;
        }
    }
    if (!tape_append_pulse(builder, TAPE_SYNC1_PULSE_TICKS) ||
        !tape_append_pulse(builder, TAPE_SYNC2_PULSE_TICKS)) {
        return false;
    }
    if (!tape_append_data_bits(builder, data, length, 8, TAPE_ZERO_PULSE_TICKS, TAPE_ONE_PULSE_TICKS)) {
        return false;
    }
    if (resume_segment_index_out != NULL) {
        *resume_segment_index_out = builder->player->segment_count;
        builder->player->merge_floor = builder->player->segment_count;
    }
    if (pause_ms > 0) {
        return tape_append_pause(builder, pause_ms);
    }
    return true;
}

static bool tape_append_turbo_block(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length,
    uint16_t pilot_pulse_ticks,
    uint16_t sync1_pulse_ticks,
    uint16_t sync2_pulse_ticks,
    uint16_t zero_pulse_ticks,
    uint16_t one_pulse_ticks,
    uint16_t pilot_count,
    uint8_t used_bits_last,
    uint16_t pause_ms
) {
    for (uint16_t pulse_index = 0; pulse_index < pilot_count; ++pulse_index) {
        if (!tape_append_pulse(builder, pilot_pulse_ticks)) {
            return false;
        }
    }
    if (!tape_append_pulse(builder, sync1_pulse_ticks) ||
        !tape_append_pulse(builder, sync2_pulse_ticks)) {
        return false;
    }
    if (!tape_append_data_bits(builder, data, length, used_bits_last, zero_pulse_ticks, one_pulse_ticks)) {
        return false;
    }
    if (pause_ms > 0) {
        return tape_append_pause(builder, pause_ms);
    }
    return true;
}

static bool tape_parse_tap(
    TapePlayer *player,
    const uint8_t *data,
    size_t size,
    char *error_buffer,
    size_t error_buffer_size,
    const char *path
) {
    TapeBuilder builder;
    size_t offset = 0;

    builder.player = player;
    builder.current_level = false;
    /* TAP pilot tones expand each short block into thousands of pulses,
       so the decode budget (as used for TZX/PZX) bounds the expansion
       of crafted many-tiny-blocks files. */
    builder.work_remaining = tape_decode_work_budget(size);

    while (offset < size) {
        uint16_t block_length;
        size_t resume_segment_index;

        if (!tape_has_bytes(offset, 2, size)) {
            tape_set_error(error_buffer, error_buffer_size, "Corrupt TAP block header", path);
            return false;
        }
        block_length = tape_read_u16(&data[offset]);
        offset += 2;
        if (!tape_has_bytes(offset, block_length, size)) {
            tape_set_error(error_buffer, error_buffer_size, "Truncated TAP block", path);
            return false;
        }
        if (!tape_append_standard_block(
                &builder,
                &data[offset],
                block_length,
                TAPE_TAP_BLOCK_PAUSE_MS,
                &resume_segment_index)) {
            tape_set_error(error_buffer, error_buffer_size, "Out of memory while decoding TAP file", path);
            return false;
        }
        if (!tape_append_fast_block(player, &data[offset], block_length, resume_segment_index)) {
            tape_set_error(error_buffer, error_buffer_size, "Out of memory while indexing TAP blocks", path);
            return false;
        }
        offset += block_length;
    }
    return true;
}

/* PZX defines the level of each pulse directly and toggles after the pulse,
   unlike the TZX helpers above which toggle before appending. */
static bool tape_append_pzx_pulse(
    TapeBuilder *builder,
    uint32_t duration_tstates,
    bool is_pause)
{
    uint32_t machine_ticks;
    if (!tape_consume_work(builder, 1))
    {
        return false;
    }
    if (duration_tstates != 0)
    {
        if (!tape_tstates_to_ticks(
                builder->player->tick_hz,
                duration_tstates,
                &machine_ticks) ||
            !tape_append_level(
                builder->player,
                machine_ticks,
                builder->current_level,
                is_pause))
        {
            return false;
        }
    }
    builder->current_level = !builder->current_level;
    return true;
}

static bool tape_pzx_standard_data(
    uint8_t p0,
    uint8_t p1,
    const uint8_t *sequence0,
    const uint8_t *sequence1)
{
    return p0 == 2 && p1 == 2 &&
        tape_read_u16(sequence0) == TAPE_ZERO_PULSE_TICKS &&
        tape_read_u16(sequence0 + 2) == TAPE_ZERO_PULSE_TICKS &&
        tape_read_u16(sequence1) == TAPE_ONE_PULSE_TICKS &&
        tape_read_u16(sequence1 + 2) == TAPE_ONE_PULSE_TICKS;
}

static bool tape_parse_pzx(
    TapePlayer *player,
    const uint8_t *data,
    size_t size,
    char *error_buffer,
    size_t error_buffer_size,
    const char *path)
{
    TapeBuilder builder;
    size_t offset = 0;
    bool saw_header = false;

    builder.player = player;
    builder.current_level = false;
    builder.work_remaining = tape_decode_work_budget(size);

    while (offset < size)
    {
        const uint8_t *payload;
        uint32_t payload_size;
        char tag[5];
        if (!tape_has_bytes(offset, 8, size))
        {
            tape_set_error(error_buffer, error_buffer_size, "Truncated PZX block header", path);
            return false;
        }
        /* Every PZX block starts with a four-byte ASCII tag followed by a
           little-endian payload length, which also makes extensions skippable. */
        memcpy(tag, data + offset, 4);
        tag[4] = '\0';
        payload_size = tape_read_u32(data + offset + 4);
        offset += 8;
        if (!tape_has_bytes(offset, payload_size, size))
        {
            tape_set_error(error_buffer, error_buffer_size, "Truncated PZX block payload", path);
            return false;
        }
        payload = data + offset;

        if (memcmp(tag, "PZXT", 4) == 0)
        {
            if (saw_header)
            {
                tape_set_error(error_buffer, error_buffer_size, "Duplicate PZX header", path);
                return false;
            }
            if (payload_size < 2 || payload[0] != 1)
            {
                tape_set_error(error_buffer, error_buffer_size, "Unsupported PZX version", path);
                return false;
            }
            saw_header = true;
        }
        else if (!saw_header)
        {
            tape_set_error(error_buffer, error_buffer_size, "PZX header is missing", path);
            return false;
        }
        else if (memcmp(tag, "PULS", 4) == 0)
        {
            size_t pos = 0;
            /* PULS defines its own waveform and therefore starts at low level.
               Each emitted duration ends by toggling the signal. */
            builder.current_level = false;
            while (pos < payload_size)
            {
                uint32_t count = 1;
                uint32_t duration;
                uint16_t word;
                if (!tape_has_bytes(pos, 2, payload_size)) goto invalid_pzx;
                word = tape_read_u16(payload + pos);
                pos += 2;
                /* Values above 8000h are repeat counts for the duration that
                   follows. A duration with bit 15 set continues into another
                   word, giving PZX its extended 31-bit timing form. */
                if (word > 0x8000u)
                {
                    count = word & 0x7FFFu;
                    if (count == 0 || !tape_has_bytes(pos, 2, payload_size)) goto invalid_pzx;
                    word = tape_read_u16(payload + pos);
                    pos += 2;
                }
                duration = word;
                if (word >= 0x8000u)
                {
                    if (!tape_has_bytes(pos, 2, payload_size)) goto invalid_pzx;
                    duration = ((uint32_t)(word & 0x7FFFu) << 16) |
                        tape_read_u16(payload + pos);
                    pos += 2;
                }
                for (uint32_t repeat = 0; repeat < count; ++repeat)
                {
                    if (!tape_append_pzx_pulse(&builder, duration, false)) goto decode_limit;
                }
            }
        }
        else if (memcmp(tag, "DATA", 4) == 0)
        {
            uint32_t count_field;
            uint32_t bit_count;
            uint16_t tail;
            uint8_t p0;
            uint8_t p1;
            const uint8_t *sequence0;
            const uint8_t *sequence1;
            const uint8_t *bytes;
            size_t sequence_bytes;
            size_t byte_count;
            size_t resume_segment_index;
            if (payload_size < 8) goto invalid_pzx;
            count_field = tape_read_u32(payload);
            /* The high bit supplies the initial signal level; the remaining
               31 bits are the number of meaningful, MSB-first data bits. */
            bit_count = count_field & 0x7FFFFFFFu;
            tail = tape_read_u16(payload + 4);
            p0 = payload[6];
            p1 = payload[7];
            sequence_bytes = ((size_t)p0 + p1) * 2u;
            byte_count = ((size_t)bit_count + 7u) / 8u;
            if (!tape_has_bytes(8, sequence_bytes, payload_size) ||
                !tape_has_bytes(8 + sequence_bytes, byte_count, payload_size) ||
                8 + sequence_bytes + byte_count != payload_size)
            {
                goto invalid_pzx;
            }
            sequence0 = payload + 8;
            sequence1 = sequence0 + ((size_t)p0 * 2u);
            bytes = payload + 8 + sequence_bytes;
            builder.current_level = (count_field & 0x80000000u) != 0;
            for (uint32_t bit_index = 0; bit_index < bit_count; ++bit_index)
            {
                const bool one = (bytes[bit_index >> 3] &
                    (uint8_t)(0x80u >> (bit_index & 7u))) != 0;
                const uint8_t pulse_count = one ? p1 : p0;
                const uint8_t *sequence = one ? sequence1 : sequence0;
                for (uint8_t pulse = 0; pulse < pulse_count; ++pulse)
                {
                    if (!tape_append_pzx_pulse(
                            &builder,
                            tape_read_u16(sequence + ((size_t)pulse * 2u)),
                            false))
                    {
                        goto decode_limit;
                    }
                }
            }
            if (!tape_append_pzx_pulse(&builder, tail, false)) goto decode_limit;
            resume_segment_index = player->segment_count;
            player->merge_floor = resume_segment_index;
            /* ROM fast loading is safe only for the canonical Spectrum pulse
               pairs. Non-standard DATA blocks still play through the waveform. */
            if ((bit_count & 7u) == 0 && byte_count > 0 &&
                tape_pzx_standard_data(p0, p1, sequence0, sequence1) &&
                !tape_append_fast_block(player, bytes, byte_count, resume_segment_index))
            {
                goto decode_limit;
            }
        }
        else if (memcmp(tag, "PAUS", 4) == 0)
        {
            uint32_t duration;
            if (payload_size != 4) goto invalid_pzx;
            duration = tape_read_u32(payload);
            /* PAUS also stores its starting level in the duration's high bit. */
            builder.current_level = (duration & 0x80000000u) != 0;
            if (!tape_append_pzx_pulse(
                    &builder,
                    duration & 0x7FFFFFFFu,
                    true)) goto decode_limit;
        }
        else if (memcmp(tag, "STOP", 4) == 0)
        {
            uint16_t flags;
            if (payload_size < 2) goto invalid_pzx;
            flags = tape_read_u16(payload);
            if (!tape_mark_stop(
                    player,
                    flags == 1 ? TAPE_STOP_48K_ONLY : TAPE_STOP_ALWAYS))
            {
                goto decode_limit;
            }
        }
        /* BRWS and unknown extension blocks contain no waveform and are
           intentionally skipped as required by the PZX specification. */
        offset += payload_size;
    }

    if (!saw_header)
    {
        tape_set_error(error_buffer, error_buffer_size, "PZX header is missing", path);
        return false;
    }
    return true;

invalid_pzx:
    tape_set_error(error_buffer, error_buffer_size, "Invalid PZX block", path);
    return false;
decode_limit:
    tape_set_error(error_buffer, error_buffer_size, "PZX waveform exceeds the decode limit", path);
    return false;
}

static bool tape_tzx_directory_append(TapeTzxDirectory *directory, size_t offset) {
    size_t new_capacity;
    size_t *new_offsets;

    /* Bound the pre-pass directory: a file of 1-byte blocks would
       otherwise allocate several bytes of offsets per input byte
       before the execution cap is ever reached. */
    if (directory->count >= TAPE_TZX_MAX_BLOCK_EXECUTIONS) {
        return false;
    }
    if (directory->count < directory->capacity) {
        directory->offsets[directory->count++] = offset;
        return true;
    }
    new_capacity = directory->capacity > 0 ? directory->capacity * 2u : 128u;
    if (new_capacity < directory->capacity || new_capacity > SIZE_MAX / sizeof(size_t)) {
        return false;
    }
    new_offsets = (size_t *)realloc(directory->offsets, new_capacity * sizeof(size_t));
    if (new_offsets == NULL) {
        return false;
    }
    directory->offsets = new_offsets;
    directory->capacity = new_capacity;
    directory->offsets[directory->count++] = offset;
    return true;
}

/* Returns the byte offset of the next block while validating this block's
   complete encoded extent. This first pass makes relative block control flow
   safe to execute during the decoding pass. */
static bool tape_tzx_next_block_offset(
    const uint8_t *data,
    size_t size,
    size_t block_offset,
    size_t *next_offset
) {
    size_t offset;
    size_t body_length;
    uint8_t block_id;

    if (!tape_has_bytes(block_offset, 1, size)) {
        return false;
    }
    block_id = data[block_offset];
    offset = block_offset + 1u;

    switch (block_id) {
        case 0x10:
            if (!tape_has_bytes(offset, 4, size)) return false;
            body_length = 4u + tape_read_u16(&data[offset + 2u]);
            break;
        case 0x11:
            if (!tape_has_bytes(offset, 18, size)) return false;
            body_length = 18u + tape_read_u24(&data[offset + 15u]);
            break;
        case 0x12:
            body_length = 4;
            break;
        case 0x13:
            if (!tape_has_bytes(offset, 1, size)) return false;
            body_length = 1u + ((size_t)data[offset] * 2u);
            break;
        case 0x14:
            if (!tape_has_bytes(offset, 10, size)) return false;
            body_length = 10u + tape_read_u24(&data[offset + 7u]);
            break;
        case 0x15:
            if (!tape_has_bytes(offset, 8, size)) return false;
            body_length = 8u + tape_read_u24(&data[offset + 5u]);
            break;
        case 0x18:
        case 0x19:
        case 0x2B:
            if (!tape_has_bytes(offset, 4, size)) return false;
            body_length = 4u + tape_read_u32(&data[offset]);
            break;
        case 0x20:
        case 0x23:
        case 0x24:
            body_length = 2;
            break;
        case 0x21:
        case 0x30:
            if (!tape_has_bytes(offset, 1, size)) return false;
            body_length = 1u + data[offset];
            break;
        case 0x22:
        case 0x25:
        case 0x27:
            body_length = 0;
            break;
        case 0x26:
            if (!tape_has_bytes(offset, 2, size)) return false;
            body_length = 2u + ((size_t)tape_read_u16(&data[offset]) * 2u);
            break;
        case 0x28:
        case 0x32:
            if (!tape_has_bytes(offset, 2, size)) return false;
            body_length = 2u + tape_read_u16(&data[offset]);
            break;
        case 0x2A:
            body_length = 4;
            break;
        case 0x31:
            if (!tape_has_bytes(offset, 2, size)) return false;
            body_length = 2u + data[offset + 1u];
            break;
        case 0x33:
            if (!tape_has_bytes(offset, 1, size)) return false;
            body_length = 1u + ((size_t)data[offset] * 3u);
            break;
        case 0x35:
            if (!tape_has_bytes(offset, 20, size)) return false;
            body_length = 20u + tape_read_u32(&data[offset + 16u]);
            break;
        case 0x34:
            body_length = 8;
            break;
        case 0x40:
            if (!tape_has_bytes(offset, 4, size)) return false;
            body_length = 4u + tape_read_u24(&data[offset + 1u]);
            break;
        case 0x5A:
            body_length = 9;
            break;
        default:
            /* TZX 1.10+ gives deprecated (0x16, 0x17) and unknown blocks a
               leading DWORD length so readers can skip them. */
            if (!tape_has_bytes(offset, 4, size)) return false;
            body_length = 4u + (size_t)tape_read_u32(&data[offset]);
            break;
    }

    if (!tape_has_bytes(offset, body_length, size)) {
        return false;
    }
    *next_offset = offset + body_length;
    return true;
}

static bool tape_build_tzx_directory(
    TapeTzxDirectory *directory,
    const uint8_t *data,
    size_t size
) {
    size_t offset = TAPE_TZX_HEADER_SIZE;

    memset(directory, 0, sizeof(*directory));
    while (offset < size) {
        size_t next_offset;
        if (!tape_tzx_directory_append(directory, offset) ||
            !tape_tzx_next_block_offset(data, size, offset, &next_offset) ||
            next_offset <= offset) {
            free(directory->offsets);
            memset(directory, 0, sizeof(*directory));
            return false;
        }
        offset = next_offset;
    }
    return offset == size;
}

static bool tape_tzx_relative_target(
    size_t block_index,
    int16_t relative,
    size_t block_count,
    size_t *target
) {
    const int64_t destination = (int64_t)block_index + relative;
    if (destination < 0 || destination >= (int64_t)block_count) {
        return false;
    }
    *target = (size_t)destination;
    return true;
}

static unsigned tape_tzx_symbol_bits(uint16_t alphabet_size) {
    unsigned bits = 0;
    uint16_t values = 1;
    while (values < alphabet_size) {
        values <<= 1;
        bits++;
    }
    return bits;
}

static bool tape_append_generalized_data(
    TapeBuilder *builder,
    const uint8_t *payload,
    size_t payload_length
) {
    uint16_t pause_ms;
    uint32_t pilot_records;
    uint8_t pilot_pulses;
    uint16_t pilot_alphabet_size;
    uint32_t data_symbols;
    uint8_t data_pulses;
    uint16_t data_alphabet_size;
    size_t offset = 14;
    size_t pilot_definition_size;
    size_t data_definition_size;
    size_t symbols_appended = 0;

    if (payload_length < 14) {
        return false;
    }
    pause_ms = tape_read_u16(&payload[0]);
    pilot_records = tape_read_u32(&payload[2]);
    pilot_pulses = payload[6];
    pilot_alphabet_size = payload[7] == 0 ? 256u : payload[7];
    data_symbols = tape_read_u32(&payload[8]);
    data_pulses = payload[12];
    data_alphabet_size = payload[13] == 0 ? 256u : payload[13];

    pilot_definition_size = 1u + ((size_t)pilot_pulses * 2u);
    data_definition_size = 1u + ((size_t)data_pulses * 2u);

    if (pilot_records > 0) {
        const size_t definitions_length = pilot_definition_size * pilot_alphabet_size;
        const uint8_t *definitions;
        if (!tape_has_bytes(offset, definitions_length, payload_length)) return false;
        definitions = &payload[offset];
        offset += definitions_length;
        if (!tape_has_bytes(offset, (size_t)pilot_records * 3u, payload_length)) return false;
        for (uint32_t record = 0; record < pilot_records; ++record) {
            const uint8_t symbol = payload[offset];
            const uint16_t repetitions = tape_read_u16(&payload[offset + 1u]);
            if (symbol >= pilot_alphabet_size) return false;
            /* Cap each record's repetitions (and the running block total) so a
               crafted alphabet with tiny records cannot force billions of
               symbol appends as a CPU/memory denial of service. */
            if (repetitions > TAPE_TZX_MAX_GENERALIZED_SYMBOLS - symbols_appended) return false;
            for (uint16_t repeat = 0; repeat < repetitions; ++repeat) {
                if (!tape_append_generalized_symbol(
                        builder,
                        &definitions[(size_t)symbol * pilot_definition_size],
                        pilot_pulses)) return false;
            }
            symbols_appended += repetitions;
            offset += 3;
        }
    }

    if (data_symbols > 0) {
        const size_t definitions_length = data_definition_size * data_alphabet_size;
        const uint8_t *definitions;
        const unsigned symbol_bits = tape_tzx_symbol_bits(data_alphabet_size);
        const uint64_t stream_bits = (uint64_t)symbol_bits * data_symbols;
        const uint64_t stream_bytes = (stream_bits + 7u) / 8u;
        uint64_t bit_offset = 0;

        if (!tape_has_bytes(offset, definitions_length, payload_length)) return false;
        definitions = &payload[offset];
        offset += definitions_length;
        if (stream_bytes > SIZE_MAX || !tape_has_bytes(offset, (size_t)stream_bytes, payload_length)) return false;

        for (uint32_t record = 0; record < data_symbols; ++record) {
            uint16_t symbol = 0;
            for (unsigned bit = 0; bit < symbol_bits; ++bit) {
                const size_t byte_index = offset + (size_t)(bit_offset / 8u);
                symbol = (uint16_t)((symbol << 1u) |
                    ((payload[byte_index] >> (7u - (bit_offset % 8u))) & 1u));
                bit_offset++;
            }
            if (symbol >= data_alphabet_size ||
                symbols_appended >= TAPE_TZX_MAX_GENERALIZED_SYMBOLS ||
                !tape_append_generalized_symbol(
                    builder,
                    &definitions[(size_t)symbol * data_definition_size],
                    data_pulses)) return false;
            symbols_appended++;
        }
        offset += (size_t)stream_bytes;
    }

    if (offset != payload_length) {
        return false;
    }
    return pause_ms == 0 || tape_append_pause(builder, pause_ms);
}

/* TSX/TZX 0x4B Kansas City block: a 12-byte header (pause ms, pilot
   pulse duration, pilot pulse count, zero/one pulse durations, pulses
   per bit for 0/1 in nibbles (0 means 16), and a byte-framing config:
   leading count+value, trailing count+value, MSB-first flag) followed
   by the data. The usual MSX framing is 1 start(0) + 8 data bits LSB
   first + 2 stop(1), with no parity bit. */
static bool tape_append_kansas_city(
    TapeBuilder *builder,
    const uint8_t *data,
    size_t length
) {
    if (length < 12) {
        return false;
    }
    const uint16_t pause_ms = tape_read_u16(data);
    const uint16_t pilot_duration = tape_read_u16(data + 2);
    const uint16_t pilot_count = tape_read_u16(data + 4);
    const uint16_t zero_duration = tape_read_u16(data + 6);
    const uint16_t one_duration = tape_read_u16(data + 8);
    const uint8_t bit_config = data[10];
    const uint8_t byte_config = data[11];
    const unsigned zero_pulses = (bit_config >> 4) != 0 ? (bit_config >> 4) : 16u;
    const unsigned one_pulses = (bit_config & 0x0F) != 0 ? (bit_config & 0x0F) : 16u;
    const unsigned leading_count = (byte_config >> 6) & 3u;
    const unsigned leading_bit = (byte_config >> 5) & 1u;
    const unsigned trailing_count = (byte_config >> 3) & 3u;
    const unsigned trailing_bit = (byte_config >> 2) & 1u;
    const bool msb_first = (byte_config & 1u) != 0;

    for (unsigned pilot = 0; pilot < pilot_count; ++pilot) {
        if (!tape_append_pulse(builder, pilot_duration)) {
            return false;
        }
    }
    for (size_t index = 12; index < length; ++index) {
        const uint8_t byte = data[index];
        for (unsigned frame = 0; frame < leading_count + 8u + trailing_count; ++frame) {
            unsigned value;
            if (frame < leading_count) {
                value = leading_bit;
            } else if (frame < leading_count + 8u) {
                const unsigned bit = frame - leading_count;
                value = (byte >> (msb_first ? 7u - bit : bit)) & 1u;
            } else {
                value = trailing_bit;
            }
            const uint32_t half_period = value ? one_duration : zero_duration;
            const unsigned halves = value ? one_pulses : zero_pulses;
            for (unsigned half = 0; half < halves; ++half) {
                if (!tape_append_pulse(builder, half_period)) {
                    return false;
                }
            }
        }
    }
    return pause_ms == 0 || tape_append_pause(builder, pause_ms);
}

static bool tape_parse_tzx(
    TapePlayer *player,
    const uint8_t *data,
    size_t size,
    char *error_buffer,
    size_t error_buffer_size,
    const char *path,
    const TapeLoadOptions *options
) {
    TapeBuilder builder;
    TapeTzxDirectory directory;
    TapeTzxLoop loop_stack[TAPE_TZX_LOOP_DEPTH];
    TapeTzxCall call = {0};
    int loop_depth = 0;
    size_t block_index = 0;
    size_t executions = 0;
    const char *failure_message = NULL;
    bool ok = false;

    builder.player = player;
    builder.current_level = false;
    builder.work_remaining = tape_decode_work_budget(size);

    if (size < TAPE_TZX_HEADER_SIZE || memcmp(data, "ZXTape!\x1A", 8) != 0) {
        tape_set_error(error_buffer, error_buffer_size, "Invalid TZX header", path);
        return false;
    }

    /* Byte 8 is the TZX major version; only 1.x files are understood and a
       newer revision would be silently mis-parsed, so reject it clearly. */
    if (data[8] != 1) {
        tape_set_error(error_buffer, error_buffer_size, "Unsupported TZX major version", path);
        return false;
    }

    if (!tape_build_tzx_directory(&directory, data, size)) {
        tape_set_error(
            error_buffer,
            error_buffer_size,
            "Invalid, truncated, or unsupported TZX block",
            path);
        return false;
    }

    while (block_index < directory.count) {
        const size_t current_block_index = block_index;
        size_t next_block_index = block_index + 1u;
        size_t offset = directory.offsets[block_index] + 1u;
        const uint8_t block_id = data[directory.offsets[block_index]];

        if (++executions > TAPE_TZX_MAX_BLOCK_EXECUTIONS) {
            failure_message = "TZX control flow does not terminate";
            goto finished;
        }

        switch (block_id) {
            case 0x10: {
                const uint16_t pause_ms = tape_read_u16(&data[offset]);
                const uint16_t block_length = tape_read_u16(&data[offset + 2]);
                size_t resume_segment_index;
                offset += 4;
                if (!tape_append_standard_block(
                        &builder,
                        &data[offset],
                        block_length,
                        pause_ms,
                        &resume_segment_index)) {
                    failure_message = "Could not decode TZX standard data block";
                    goto finished;
                }
                if (!tape_append_fast_block(
                        player,
                        &data[offset],
                        block_length,
                        resume_segment_index)) {
                    failure_message = "Out of memory while indexing TZX blocks";
                    goto finished;
                }
                break;
            }

            case 0x11: {
                const uint16_t pilot_pulse_ticks = tape_read_u16(&data[offset]);
                const uint16_t sync1_pulse_ticks = tape_read_u16(&data[offset + 2]);
                const uint16_t sync2_pulse_ticks = tape_read_u16(&data[offset + 4]);
                const uint16_t zero_pulse_ticks = tape_read_u16(&data[offset + 6]);
                const uint16_t one_pulse_ticks = tape_read_u16(&data[offset + 8]);
                const uint16_t pilot_count = tape_read_u16(&data[offset + 10]);
                const uint8_t used_bits_last = data[offset + 12];
                const uint16_t pause_ms = tape_read_u16(&data[offset + 13]);
                const uint32_t block_length = tape_read_u24(&data[offset + 15]);
                offset += 18;
                if (!tape_append_turbo_block(
                        &builder,
                        &data[offset],
                        block_length,
                        pilot_pulse_ticks,
                        sync1_pulse_ticks,
                        sync2_pulse_ticks,
                        zero_pulse_ticks,
                        one_pulse_ticks,
                        pilot_count,
                        used_bits_last,
                        pause_ms)) {
                    failure_message = "Could not decode TZX turbo data block";
                    goto finished;
                }
                break;
            }

            case 0x12: {
                const uint16_t pulse_ticks = tape_read_u16(&data[offset]);
                const uint16_t pulse_count = tape_read_u16(&data[offset + 2]);
                for (uint16_t pulse_index = 0; pulse_index < pulse_count; ++pulse_index) {
                    if (!tape_append_pulse(&builder, pulse_ticks)) {
                        failure_message = "Could not decode TZX pure tone block";
                        goto finished;
                    }
                }
                break;
            }

            case 0x13: {
                const uint8_t pulse_count = data[offset++];
                for (uint8_t pulse_index = 0; pulse_index < pulse_count; ++pulse_index) {
                    if (!tape_append_pulse(&builder, tape_read_u16(&data[offset + (pulse_index * 2)]))) {
                        failure_message = "Could not decode TZX pulse sequence block";
                        goto finished;
                    }
                }
                break;
            }

            case 0x14: {
                const uint16_t zero_pulse_ticks = tape_read_u16(&data[offset]);
                const uint16_t one_pulse_ticks = tape_read_u16(&data[offset + 2]);
                const uint8_t used_bits_last = data[offset + 4];
                const uint16_t pause_ms = tape_read_u16(&data[offset + 5]);
                const uint32_t block_length = tape_read_u24(&data[offset + 7]);
                offset += 10;
                if (!tape_append_data_bits(
                        &builder,
                        &data[offset],
                        block_length,
                        used_bits_last,
                        zero_pulse_ticks,
                        one_pulse_ticks) ||
                    (pause_ms > 0 && !tape_append_pause(&builder, pause_ms))) {
                    failure_message = "Could not decode TZX pure data block";
                    goto finished;
                }
                break;
            }

            case 0x15: {
                const uint16_t sample_ticks = tape_read_u16(&data[offset]);
                const uint16_t pause_ms = tape_read_u16(&data[offset + 2]);
                const uint8_t used_bits_last = data[offset + 4];
                const uint32_t block_length = tape_read_u24(&data[offset + 5]);
                offset += 8;
                if (!tape_append_direct_samples(
                        &builder,
                        &data[offset],
                        block_length,
                        used_bits_last,
                        sample_ticks) ||
                    (pause_ms > 0 && !tape_append_pause(&builder, pause_ms))) {
                    failure_message = "Invalid or too large TZX direct recording block";
                    goto finished;
                }
                break;
            }

            case 0x18: {
                const uint32_t block_length = tape_read_u32(&data[offset]);
                if (block_length < 10) {
                    failure_message = "Invalid TZX CSW recording block";
                    goto finished;
                }
                const uint16_t pause_ms = tape_read_u16(&data[offset + 4]);
                const uint32_t sample_rate = tape_read_u24(&data[offset + 6]);
                const uint8_t compression = data[offset + 9];
                const uint32_t pulse_count = tape_read_u32(&data[offset + 10]);
                if (compression > 2) {
                    failure_message = "Unknown TZX CSW compression type";
                    goto finished;
                }
                if (!(compression == 0
                        ? tape_append_csw_raw(
                            &builder,
                            &data[offset + 14],
                            block_length - 10u,
                            sample_rate,
                            pulse_count)
                        : compression == 1
                        ? tape_append_csw_rle(
                            &builder,
                            &data[offset + 14],
                            block_length - 10u,
                            sample_rate,
                            pulse_count)
                        : tape_append_csw_zrle(
                            &builder,
                            &data[offset + 14],
                            block_length - 10u,
                            sample_rate,
                            pulse_count)) ||
                    (pause_ms > 0 && !tape_append_pause(&builder, pause_ms))) {
                    failure_message = "Invalid or too large TZX CSW recording block";
                    goto finished;
                }
                break;
            }

            case 0x19: {
                const uint32_t block_length = tape_read_u32(&data[offset]);
                if (!tape_append_generalized_data(&builder, &data[offset + 4], block_length)) {
                    failure_message = "Invalid or too large TZX generalized data block";
                    goto finished;
                }
                break;
            }

            case 0x4B: {
                const uint32_t block_length = tape_read_u32(&data[offset]);
                if (!tape_append_kansas_city(&builder, &data[offset + 4], block_length)) {
                    failure_message = "Invalid or too large TZX Kansas City block";
                    goto finished;
                }
                break;
            }

            case 0x20: {
                const uint16_t pause_ms = tape_read_u16(&data[offset]);
                if (pause_ms == 0) {
                    if (!tape_mark_stop(player, TAPE_STOP_ALWAYS)) {
                        failure_message = "TZX waveform exceeds the decode limit";
                        goto finished;
                    }
                    break;
                }
                if (!tape_append_pause(&builder, pause_ms)) {
                    failure_message = "Could not decode TZX pause block";
                    goto finished;
                }
                break;
            }

            case 0x21:
            case 0x22:
                break;

            case 0x23: {
                const int16_t relative = (int16_t)tape_read_u16(&data[offset]);
                if (!tape_tzx_relative_target(
                        current_block_index,
                        relative,
                        directory.count,
                        &next_block_index)) {
                    failure_message = "TZX jump target is outside the tape";
                    goto finished;
                }
                break;
            }

            case 0x24: {
                const uint16_t repeat_count = tape_read_u16(&data[offset]);
                if (loop_depth >= TAPE_TZX_LOOP_DEPTH) {
                    failure_message = "TZX loop nesting too deep";
                    goto finished;
                }
                if (repeat_count == 0 || next_block_index >= directory.count) {
                    failure_message = "Invalid TZX loop start block";
                    goto finished;
                }
                loop_stack[loop_depth].body_block_index = next_block_index;
                loop_stack[loop_depth].remaining = repeat_count;
                loop_depth++;
                break;
            }

            case 0x25:
                if (loop_depth <= 0) {
                    failure_message = "TZX loop end without loop start";
                    goto finished;
                }
                if (loop_stack[loop_depth - 1].remaining > 1) {
                    loop_stack[loop_depth - 1].remaining--;
                    next_block_index = loop_stack[loop_depth - 1].body_block_index;
                } else {
                    loop_depth--;
                }
                break;

            case 0x26: {
                const uint16_t call_count = tape_read_u16(&data[offset]);
                if (call.active) {
                    failure_message = "Nested TZX call sequences are not valid";
                    goto finished;
                }
                if (call_count == 0) {
                    break;
                }
                call.offsets = &data[offset + 2];
                call.call_block_index = current_block_index;
                call.return_block_index = next_block_index;
                call.count = call_count;
                call.next = 1;
                call.active = true;
                if (!tape_tzx_relative_target(
                        current_block_index,
                        (int16_t)tape_read_u16(call.offsets),
                        directory.count,
                        &next_block_index)) {
                    failure_message = "TZX call target is outside the tape";
                    goto finished;
                }
                break;
            }

            case 0x27:
                if (!call.active) {
                    failure_message = "TZX return without a call sequence";
                    goto finished;
                }
                if (call.next < call.count) {
                    const int16_t relative =
                        (int16_t)tape_read_u16(&call.offsets[(size_t)call.next * 2u]);
                    call.next++;
                    if (!tape_tzx_relative_target(
                            call.call_block_index,
                            relative,
                            directory.count,
                            &next_block_index)) {
                        failure_message = "TZX call target is outside the tape";
                        goto finished;
                    }
                } else {
                    next_block_index = call.return_block_index;
                    call.active = false;
                }
                break;

            case 0x28: {
                const uint16_t select_length = tape_read_u16(&data[offset]);
                uint8_t selection_count;
                if (select_length < 1u) {
                    failure_message = "Invalid TZX select block";
                    goto finished;
                }
                selection_count = data[offset + 2];
                if (selection_count > 0) {
                    const size_t select_end = offset + 2u + select_length;
                    size_t entry_offset = offset + 3u;
                    char (*labels)[256] = (char (*)[256])calloc(selection_count, 256u);
                    const char **label_pointers =
                        (const char **)calloc(selection_count, sizeof(*label_pointers));
                    int selected = 0;
                    bool valid = labels != NULL && label_pointers != NULL;
                    for (uint8_t selection = 0; valid && selection < selection_count; ++selection) {
                        uint8_t description_length;
                        if (entry_offset + 3u > select_end) {
                            valid = false;
                            break;
                        }
                        description_length = data[entry_offset + 2u];
                        if (entry_offset + 3u + description_length > select_end) {
                            valid = false;
                            break;
                        }
                        memcpy(
                            labels[selection],
                            &data[entry_offset + 3u],
                            description_length);
                        labels[selection][description_length] = '\0';
                        label_pointers[selection] = labels[selection];
                        entry_offset += 3u + description_length;
                    }
                    if (valid && entry_offset != select_end) valid = false;
                    if (valid && options != NULL && options->select != NULL) {
                        selected = options->select(
                            options->user_data,
                            label_pointers,
                            selection_count);
                    }
                    if (valid && (selected < 0 || selected >= selection_count)) {
                        failure_message = "TZX selection was cancelled";
                        valid = false;
                    }
                    if (valid) {
                        size_t chosen_offset = offset + 3u;
                        for (int selection = 0; selection < selected; ++selection) {
                            chosen_offset += 3u + data[chosen_offset + 2u];
                        }
                        valid = tape_tzx_relative_target(
                            current_block_index,
                            (int16_t)tape_read_u16(&data[chosen_offset]),
                            directory.count,
                            &next_block_index);
                    }
                    free(label_pointers);
                    free(labels);
                    if (!valid) {
                        if (failure_message == NULL) failure_message = "Invalid TZX select block";
                        goto finished;
                    }
                }
                break;
            }

            case 0x2A:
                player->autoload_target = TAPE_AUTOLOAD_TARGET_128_MENU;
                if (!tape_mark_stop(player, TAPE_STOP_48K_ONLY)) {
                    failure_message = "TZX waveform exceeds the decode limit";
                    goto finished;
                }
                break;

            case 0x2B: {
                const uint32_t payload_length = tape_read_u32(&data[offset]);
                if (payload_length != 1) {
                    failure_message = "Invalid TZX signal level block";
                    goto finished;
                }
                builder.current_level = (data[offset + 4] != 0);
                break;
            }

            /* Informational, deprecated, and unknown blocks carry no waveform;
               the directory pass has already validated their extents. */
            default:
                break;
        }
        block_index = next_block_index;
    }

    if (loop_depth != 0) {
        failure_message = "TZX loop start without loop end";
        goto finished;
    }
    if (call.active) {
        failure_message = "TZX call sequence without return";
        goto finished;
    }
    ok = true;

finished:
    free(directory.offsets);
    if (!ok) {
        tape_set_error(
            error_buffer,
            error_buffer_size,
            failure_message != NULL ? failure_message : "Could not decode TZX file",
            path);
    }
    return ok;
}

void tape_init(TapePlayer *player) {
    if (player == NULL) return;
    memset(player, 0, sizeof(*player));
}

void tape_discard(TapePlayer *player) {
    if (player == NULL) {
        return;
    }
    if (player->blocks != NULL) {
        for (size_t i = 0; i < player->block_count; ++i) {
            free(player->blocks[i].bytes);
        }
    }
    free(player->blocks);
    free(player->segments);
    tape_init(player);
}

bool tape_load_file_with_options(
    TapePlayer *player,
    const char *path,
    uint32_t tick_hz,
    char *error_buffer,
    size_t error_buffer_size,
    const TapeLoadOptions *options
) {
    FILE *file;
    uint8_t *data = NULL;
    int64_t file_size;
    bool ok;

    if (player == NULL || path == NULL) {
        tape_set_error(error_buffer, error_buffer_size, "Invalid tape load request", path);
        return false;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        tape_set_error(error_buffer, error_buffer_size, "Could not open tape file", path);
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        tape_set_error(error_buffer, error_buffer_size, "Could not size tape file", path);
        return false;
    }
    file_size = _ftelli64(file);
    if (file_size <= 0) {
        fclose(file);
        tape_set_error(error_buffer, error_buffer_size, "Tape file is empty", path);
        return false;
    }
    if ((uint64_t)file_size > SIZE_MAX) {
        fclose(file);
        tape_set_error(error_buffer, error_buffer_size, "Tape file is too large to load", path);
        return false;
    }
    if ((uint64_t)file_size > TAPE_FILE_MAX_SIZE) {
        fclose(file);
        tape_set_error(
            error_buffer,
            error_buffer_size,
            "Tape file exceeds the 128 MB safety limit",
            path);
        return false;
    }
    rewind(file);

    data = (uint8_t *)malloc((size_t)file_size);
    if (data == NULL) {
        fclose(file);
        tape_set_error(error_buffer, error_buffer_size, "Out of memory while loading tape", path);
        return false;
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        fclose(file);
        free(data);
        tape_set_error(error_buffer, error_buffer_size, "Could not read tape file", path);
        return false;
    }
    fclose(file);

    ok = tape_load_data_with_options(
        player,
        data,
        (size_t)file_size,
        path,
        tick_hz,
        error_buffer,
        error_buffer_size,
        options);
    free(data);
    return ok;
}

bool tape_load_data_with_options(
    TapePlayer *player,
    const uint8_t *data,
    size_t data_size,
    const char *name,
    uint32_t tick_hz,
    char *error_buffer,
    size_t error_buffer_size,
    const TapeLoadOptions *options)
{
    bool ok = false;
    const char *extension;

    if (player == NULL || data == NULL || data_size == 0 || name == NULL) {
        tape_set_error(error_buffer, error_buffer_size, "Invalid tape data", name);
        return false;
    }
    if (data_size > TAPE_FILE_MAX_SIZE) {
        tape_set_error(
            error_buffer,
            error_buffer_size,
            "Tape file exceeds the 128 MB safety limit",
            name);
        return false;
    }
    tape_discard(player);
    player->tick_hz = tick_hz;

    extension = strrchr(name, '.');
    if (extension != NULL && _stricmp(extension, ".tap") == 0) {
        ok = tape_parse_tap(player, data, data_size, error_buffer, error_buffer_size, name);
    } else if (extension != NULL && _stricmp(extension, ".tzx") == 0) {
        ok = tape_parse_tzx(
            player,
            data,
            data_size,
            error_buffer,
            error_buffer_size,
            name,
            options);
    } else if (extension != NULL && _stricmp(extension, ".pzx") == 0) {
        ok = tape_parse_pzx(
            player,
            data,
            data_size,
            error_buffer,
            error_buffer_size,
            name);
    } else {
        tape_set_error(error_buffer, error_buffer_size, "Unsupported tape extension", name);
    }

    if (!ok) {
        tape_discard(player);
        return false;
    }

    if (player->segment_count == 0) {
        tape_set_error(error_buffer, error_buffer_size, "Tape contains no playable data", name);
        tape_discard(player);
        return false;
    }

    player->autoload_target = tape_detect_autoload_target(player);
    player->inserted = true;
    player->playing = false;
    player->next_block_index = 0;
    player->play_index = 0;
    player->segment_end_tick = 0;
    player->paused_remaining_valid = false;
    return true;
}

void tape_rewind(TapePlayer *player, uint32_t tick_hz) {
    if (player == NULL) {
        return;
    }
    /* A tape may be decoded before autoload switches from a 48K to a 128K
       machine. Preserve its real-time pulse lengths across that clock change. */
    if (tick_hz > 0 && player->tick_hz > 0 && tick_hz != player->tick_hz) {
        const uint32_t previous_tick_hz = player->tick_hz;
        for (size_t index = 0; index < player->segment_count; ++index) {
            TapeSegment *segment = &player->segments[index];
            uint64_t scaled_ticks;
            if (segment->duration_ticks == 0) {
                continue;
            }
            scaled_ticks =
                ((uint64_t)segment->duration_ticks * tick_hz + (previous_tick_hz / 2u)) /
                previous_tick_hz;
            if (scaled_ticks == 0) {
                scaled_ticks = 1;
            } else if (scaled_ticks > UINT32_MAX) {
                scaled_ticks = UINT32_MAX;
            }
            segment->duration_ticks = (uint32_t)scaled_ticks;
        }
    }
    player->tick_hz = tick_hz;
    player->next_block_index = 0;
    player->play_index = 0;
    player->segment_end_tick = 0;
    player->paused_remaining_valid = false;
    player->playing = false;
}

void tape_set_stop_mode(TapePlayer *player, bool stop_in_48k_mode) {
    if (player == NULL) {
        return;
    }
    player->stop_in_48k_mode = stop_in_48k_mode;
}

void tape_start(TapePlayer *player, uint64_t tick_count) {
    if (player == NULL || !player->inserted || player->segment_count == 0 || player->playing) {
        return;
    }
    if (player->play_index >= player->segment_count) {
        player->play_index = 0;
        player->next_block_index = 0;
        player->paused_remaining_valid = false;
    }
    player->playing = true;
    player->last_tick = tick_count;
    if (player->paused_remaining_valid)
    {
        /* Resume the interrupted segment where it stopped instead of
           replaying it (notably the long inter-block pauses). */
        player->segment_end_tick = tick_count + player->paused_remaining;
        player->paused_remaining_valid = false;
    }
    else
    {
        player->segment_end_tick = tick_count + player->segments[player->play_index].duration_ticks;
    }
}

void tape_stop(TapePlayer *player) {
    if (player == NULL) {
        return;
    }
    if (player->playing && player->play_index < player->segment_count)
    {
        player->paused_remaining =
            player->segment_end_tick > player->last_tick
                ? player->segment_end_tick - player->last_tick
                : 0;
        player->paused_remaining_valid = true;
    }
    /* Already stopped: keep any saved resume position so a repeated
       stop does not silently restart the interrupted segment. */
    player->playing = false;
}

bool tape_input_level(TapePlayer *player, uint64_t tick_count) {
    if (player == NULL || !player->inserted || !player->playing || player->segment_count == 0) {
        return false;
    }
    player->last_tick = tick_count;

    while (tick_count >= player->segment_end_tick) {
        const TapeSegment *segment = &player->segments[player->play_index];
        const bool should_stop =
            segment->stop_after == TAPE_STOP_ALWAYS ||
            (segment->stop_after == TAPE_STOP_48K_ONLY && player->stop_in_48k_mode);

        player->play_index++;
        if (should_stop) {
            player->playing = false;
            return false;
        }
        if (player->play_index >= player->segment_count) {
            player->playing = false;
            return false;
        }
        player->segment_end_tick += player->segments[player->play_index].duration_ticks;
    }
    return player->segments[player->play_index].level_high;
}

bool tape_is_in_pause(TapePlayer *player, uint64_t tick_count) {
    if (player == NULL || !player->playing) {
        return false;
    }
    (void)tape_input_level(player, tick_count);
    return player->playing && player->play_index < player->segment_count &&
        player->segments[player->play_index].is_pause;
}

bool tape_has_tape(const TapePlayer *player) {
    return player != NULL && player->inserted && player->segment_count > 0;
}

TapeAutoloadTarget tape_autoload_target(const TapePlayer *player) {
    if (player == NULL) {
        return TAPE_AUTOLOAD_TARGET_UNKNOWN;
    }
    return player->autoload_target;
}

bool tape_try_fast_load_cpu(TapePlayer *player, void *cpu_state, uint64_t ticks,
    void *memory, TapeReadByte read_byte, TapeWriteByte write_byte) {
    z80_t *cpu = cpu_state;
    TapeBlock *block;
    uint8_t expected_flag;
    bool is_load;
    uint8_t parity;
    uint16_t requested_length;
    uint16_t start_addr;
    uint16_t bytes_processed = 0;

    if (player == NULL || cpu == NULL) {
        return false;
    }
    /* Blocks whose waveform has already played in real time (for example a
       headerless block the trap declined) must not be injected again or
       rewind playback; resume at the first block still ahead of the tape. */
    while (player->next_block_index < player->block_count &&
           player->blocks[player->next_block_index].resume_segment_index <= player->play_index) {
        player->next_block_index++;
    }
    if (player->next_block_index >= player->block_count) {
        return false;
    }

    block = &player->blocks[player->next_block_index];
    expected_flag = (uint8_t)(cpu->af2 >> 8);
    is_load = (cpu->af2 & Z80_CF) != 0;
    requested_length = cpu->de;
    start_addr = cpu->ix;

    if (block->length != ((size_t)requested_length + 2u) || block->length < 2) {
        return false;
    }

    player->next_block_index++;

    parity = block->bytes[0];
    cpu->a = 0;
    cpu->l = parity;

    if (requested_length == 0) {
        /* Zero-length transfers still verify the flag byte, and exit
           with the same AF' convention as the data path. */
        cpu->af2 = 0x0145;
        cpu->b = 0xB0;
        cpu->a = parity;
        cpu->f = tape_cp_flags(parity, 1);
        if (parity != expected_flag) {
            cpu->f &= (uint8_t)~Z80_CF;
        }
        goto finished;
    }

    cpu->af2 = 0x0145;

    if (parity != expected_flag) {
        /* The ROM leaves the tape flag byte in A on this path. */
        cpu->a = parity;
        cpu->f &= (uint8_t)~Z80_CF;
        goto finished;
    }

    cpu->l = block->bytes[block->length - 1];

    if (is_load) {
        for (uint16_t i = 0; i < requested_length; ++i) {
            const uint8_t value = block->bytes[1u + i];
            parity ^= value;
            write_byte(memory, (uint16_t)(start_addr + i), value);
            bytes_processed++;
        }
    } else {
        for (uint16_t i = 0; i < requested_length; ++i) {
            const uint8_t value = block->bytes[1u + i];
            parity ^= value;
            bytes_processed++;
            if (read_byte(memory, (uint16_t)(start_addr + i)) != value) {
                cpu->l = value;
                /* The ROM leaves the mismatching tape byte in A. */
                cpu->a = value;
                cpu->f &= (uint8_t)~Z80_CF;
                goto finished;
            }
        }
    }

    parity ^= block->bytes[1u + requested_length];
    cpu->a = parity;
    cpu->f = tape_cp_flags(parity, 1);
    cpu->b = 0xB0;

finished:
    /* Skip the waveform already injected by the trap, retain its post-block
       pause, and continue timed playback for any custom loader that follows. */
    player->play_index = block->resume_segment_index;
    /* The jump invalidates any resume position saved before it. */
    player->paused_remaining_valid = false;
    player->last_tick = ticks;
    if (player->play_index < player->segment_count) {
        player->playing = true;
        player->segment_end_tick =
            ticks + player->segments[player->play_index].duration_ticks;
    } else {
        player->playing = false;
        player->segment_end_tick = 0;
    }
    cpu->c = 1;
    cpu->h = parity;
    cpu->de = (uint16_t)(requested_length - bytes_processed);
    cpu->ix = (uint16_t)(start_addr + bytes_processed);
    cpu->pc = 0x05E2;
    return true;
}

static uint8_t tape_classic_read(void *memory, uint16_t address) {
    return mem_rd(memory, address);
}

static void tape_classic_write(void *memory, uint16_t address, uint8_t value) {
    mem_wr(memory, address, value);
}

bool tape_try_fast_load(TapePlayer *player, void *machine_ptr) {
    zx_t *machine = machine_ptr;
    return machine != NULL && tape_try_fast_load_cpu(player, &machine->cpu,
        machine->tick_count, &machine->mem, tape_classic_read, tape_classic_write);
}
