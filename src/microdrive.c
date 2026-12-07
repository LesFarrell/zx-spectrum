#include "microdrive.h"
#include "file_util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RMD_HEADER_SIZE = 256, RMD_MAX_CELLS = 1024 * 1024 };

void microdrive_bank_init(MicrodriveBank *bank) {
    if (bank != NULL) {
        memset(bank, 0, sizeof(*bank));
    }
}

void microdrive_eject(MicrodriveBank *bank, uint8_t drive) {
    MicrodriveCartridge *cartridge;

    if (bank == NULL || drive >= MICRODRIVE_COUNT) {
        return;
    }
    cartridge = &bank->drives[drive];
    free(cartridge->data);
    memset(cartridge, 0, sizeof(*cartridge));
}

void microdrive_bank_discard(MicrodriveBank *bank) {
    if (bank == NULL) {
        return;
    }
    for (uint8_t drive = 0; drive < MICRODRIVE_COUNT; ++drive) {
        microdrive_eject(bank, drive);
    }
}

static bool microdrive_read_file(
    const char *path,
    uint8_t **out_data,
    size_t *out_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    FILE *file;
    uint8_t *data;
    int64_t file_size;

    file = fopen(path, "rb");
    if (file == NULL) {
        snprintf(error_buffer, error_buffer_size, "Could not open Microdrive cartridge: %s", path);
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (file_size = _ftelli64(file)) < 0) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not determine Microdrive cartridge size: %s", path);
        return false;
    }
    if (file_size < 1 || file_size > RMD_HEADER_SIZE + 2 * RMD_MAX_CELLS) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Invalid Microdrive cartridge size: %s", path);
        return false;
    }
    rewind(file);

    data = (uint8_t *)malloc((size_t)file_size);
    if (data == NULL) {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Out of memory while loading Microdrive cartridge.");
        return false;
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(data);
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not read Microdrive cartridge: %s", path);
        return false;
    }
    fclose(file);
    *out_data = data;
    *out_size = (size_t)file_size;
    return true;
}

bool microdrive_load_file(
    MicrodriveBank *bank,
    uint8_t drive,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t *data = NULL;
    size_t data_size = 0;
    bool loaded;

    if (bank == NULL || drive >= MICRODRIVE_COUNT || path == NULL) {
        snprintf(error_buffer, error_buffer_size, "Invalid Microdrive drive or path.");
        return false;
    }

    if (!microdrive_read_file(path, &data, &data_size, error_buffer, error_buffer_size)) {
        return false;
    }

    loaded = microdrive_load_data(
        bank,
        drive,
        data,
        data_size,
        path,
        false,
        error_buffer,
        error_buffer_size);
    free(data);
    return loaded;
}

bool microdrive_load_data(
    MicrodriveBank *bank,
    uint8_t drive,
    const uint8_t *data,
    size_t data_size,
    const char *display_path,
    bool source_read_only,
    char *error_buffer,
    size_t error_buffer_size)
{
    MicrodriveCartridge loaded;
    size_t sector_bytes;

    if (bank == NULL || drive >= MICRODRIVE_COUNT || data == NULL ||
        display_path == NULL) {
        snprintf(error_buffer, error_buffer_size, "Invalid Microdrive image data.");
        return false;
    }

    const bool raw = data_size >= 6 && memcmp(data, "RAWMDV", 6) == 0;
    if (raw ? (data_size <= RMD_HEADER_SIZE || data_size > RMD_HEADER_SIZE + 2 * RMD_MAX_CELLS ||
               data[6] != 0 || (data_size - RMD_HEADER_SIZE) % 2 != 0 ||
               memcmp(data + 37, "QL", 2) == 0) :
              (data_size < MICRODRIVE_MIN_SECTORS * MICRODRIVE_SECTOR_SIZE ||
               data_size > MICRODRIVE_MAX_SECTORS * MICRODRIVE_SECTOR_SIZE + 1)) {
        snprintf(error_buffer, error_buffer_size, "Invalid or unsupported MDR/RMD cartridge.");
        return false;
    }
    memset(&loaded, 0, sizeof(loaded));
    loaded.data = (uint8_t *)malloc(data_size);
    if (loaded.data == NULL) {
        snprintf(error_buffer, error_buffer_size, "Out of memory while loading Microdrive cartridge.");
        return false;
    }
    memcpy(loaded.data, data, data_size);
    loaded.data_size = data_size;
    if (raw) {
        loaded.data_size = (data_size - RMD_HEADER_SIZE) / 2;
        loaded.raw = true;
        loaded.inserted = true;
        loaded.source_read_only = source_read_only;
        loaded.write_protected = source_read_only;
        snprintf(loaded.path, sizeof(loaded.path), "%s", display_path);
        microdrive_eject(bank, drive);
        bank->drives[drive] = loaded;
        return true;
    }

    sector_bytes = loaded.data_size - (loaded.data_size % MICRODRIVE_SECTOR_SIZE);
    if ((loaded.data_size % MICRODRIVE_SECTOR_SIZE) > 1 ||
        sector_bytes < MICRODRIVE_MIN_SECTORS * MICRODRIVE_SECTOR_SIZE ||
        sector_bytes > MICRODRIVE_MAX_SECTORS * MICRODRIVE_SECTOR_SIZE) {
        free(loaded.data);
        snprintf(
            error_buffer,
            error_buffer_size,
            "Invalid MDR image. Expected 10-254 sectors of 543 bytes, with an optional write-protect byte.");
        return false;
    }

    loaded.source_read_only = source_read_only;
    loaded.write_protected = source_read_only ||
        (loaded.data_size == sector_bytes + 1 && loaded.data[sector_bytes] != 0);
    loaded.data_size = sector_bytes;
    loaded.inserted = true;
    snprintf(loaded.path, sizeof(loaded.path), "%s", display_path);

    microdrive_eject(bank, drive);
    bank->drives[drive] = loaded;
    return true;
}

static uint8_t microdrive_checksum(const uint8_t *data, size_t length) {
    uint16_t checksum = 0;

    for (size_t index = 0; index < length; ++index) {
        checksum += data[index];
        if (checksum == 0xFF) {
            checksum = 0;
        }
        else if (checksum > 0xFF) {
            checksum = (checksum & 0xFF) + 1;
        }
    }
    return (uint8_t)checksum;
}

static void microdrive_label_from_path(const char *path, uint8_t label[10]) {
    const char *name = path;
    const char *cursor;
    size_t length = 0;

    memset(label, ' ', 10);
    for (cursor = path; *cursor != '\0'; ++cursor) {
        if (*cursor == '\\' || *cursor == '/') {
            name = cursor + 1;
        }
    }
    while (name[length] != '\0' && name[length] != '.' && length < 10) {
        const unsigned char value = (unsigned char)name[length];
        label[length] = (uint8_t)(
            value >= 32 && value <= 126 ? toupper(value) : '_');
        length++;
    }
    if (length == 0) {
        memcpy(label, "BLANK     ", 10);
    }
}

bool microdrive_create_file(
    MicrodriveBank *bank,
    uint8_t drive,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    MicrodriveCartridge created;
    uint8_t label[10];
    uint8_t write_protect = 0;
    FileWriteChunk chunks[2];

    if (bank == NULL || drive >= MICRODRIVE_COUNT || path == NULL || path[0] == '\0') {
        snprintf(error_buffer, error_buffer_size, "Invalid Microdrive drive or path.");
        return false;
    }

    memset(&created, 0, sizeof(created));
    created.data_size = MICRODRIVE_MAX_SECTORS * MICRODRIVE_SECTOR_SIZE;
    created.data = (uint8_t *)calloc(created.data_size, 1);
    if (created.data == NULL) {
        snprintf(error_buffer, error_buffer_size, "Out of memory while creating Microdrive cartridge.");
        return false;
    }

    const char *extension = strrchr(path, '.');
    if (extension != NULL && _stricmp(extension, ".rmd") == 0) {
        free(created.data);
        created.raw = true;
        created.data_size = 160 * 1024;
        created.data = calloc(1, RMD_HEADER_SIZE + 2 * created.data_size);
        if (created.data == NULL) {
            snprintf(error_buffer, error_buffer_size, "Out of memory creating raw cartridge.");
            return false;
        }
        memcpy(created.data, "RAWMDV", 6);
        memcpy(created.data + 7, "ZX Spectrum Emulator", 20);
        memcpy(created.data + 37, "Spectrum", 8);
    }
    microdrive_label_from_path(path, label);
    for (size_t sector_index = 0; !created.raw && sector_index < MICRODRIVE_MAX_SECTORS; ++sector_index) {
        uint8_t *sector = created.data + sector_index * MICRODRIVE_SECTOR_SIZE;
        sector[0] = 0x01;
        sector[1] = (uint8_t)(MICRODRIVE_MAX_SECTORS - sector_index);
        memcpy(sector + 4, label, sizeof(label));
        sector[14] = microdrive_checksum(sector, 14);
        /* A zero record header and zero data/checksum mark a free sector. */
    }

    chunks[0] = (FileWriteChunk){created.data, created.raw ?
        RMD_HEADER_SIZE + 2 * created.data_size : created.data_size};
    chunks[1] = (FileWriteChunk){&write_protect, 1};
    if (!file_write_atomic(
            path,
            chunks,
            created.raw ? 1 : 2,
            "Microdrive cartridge",
            error_buffer,
            error_buffer_size)) {
        free(created.data);
        return false;
    }

    created.inserted = true;
    snprintf(created.path, sizeof(created.path), "%s", path);
    microdrive_eject(bank, drive);
    bank->drives[drive] = created;
    return true;
}

bool microdrive_save(
    MicrodriveBank *bank,
    uint8_t drive,
    char *error_buffer,
    size_t error_buffer_size)
{
    MicrodriveCartridge *cartridge;
    FileWriteChunk chunks[2];
    uint8_t write_protect;

    if (bank == NULL || drive >= MICRODRIVE_COUNT || !bank->drives[drive].inserted) {
        snprintf(error_buffer, error_buffer_size, "No cartridge is inserted in that Microdrive.");
        return false;
    }
    cartridge = &bank->drives[drive];
    if (cartridge->source_read_only) {
        snprintf(error_buffer, error_buffer_size, "A cartridge loaded from a ZIP archive is read-only.");
        return false;
    }
    if (cartridge->path[0] == '\0') {
        snprintf(error_buffer, error_buffer_size, "The cartridge has no destination filename.");
        return false;
    }

    write_protect = cartridge->write_protected ? 1 : 0;
    chunks[0] = (FileWriteChunk){cartridge->data, cartridge->raw ?
        RMD_HEADER_SIZE + 2 * cartridge->data_size : cartridge->data_size};
    chunks[1] = (FileWriteChunk){&write_protect, 1};
    if (!file_write_atomic(
            cartridge->path,
            chunks,
            cartridge->raw ? 1 : 2,
            "Microdrive cartridge",
            error_buffer,
            error_buffer_size)) {
        return false;
    }
    cartridge->dirty = false;
    return true;
}

int microdrive_first_empty(const MicrodriveBank *bank) {
    if (bank == NULL) {
        return -1;
    }
    for (int drive = 0; drive < MICRODRIVE_COUNT; ++drive) {
        if (!bank->drives[drive].inserted) {
            return drive;
        }
    }
    return -1;
}

bool microdrive_ready(void *user_data, uint8_t drive) {
    MicrodriveBank *bank = (MicrodriveBank *)user_data;
    return bank != NULL && drive < MICRODRIVE_COUNT && bank->drives[drive].inserted;
}

bool microdrive_write_protected(void *user_data, uint8_t drive) {
    MicrodriveBank *bank = (MicrodriveBank *)user_data;
    return bank == NULL || drive >= MICRODRIVE_COUNT ||
        !bank->drives[drive].inserted || bank->drives[drive].write_protected ||
        bank->drives[drive].source_read_only;
}

uint32_t microdrive_length(void *user_data, uint8_t drive) {
    MicrodriveBank *bank = (MicrodriveBank *)user_data;
    if (bank == NULL || drive >= MICRODRIVE_COUNT || !bank->drives[drive].inserted) {
        return 0;
    }
    return (uint32_t)bank->drives[drive].data_size;
}

uint8_t microdrive_read_byte(void *user_data, uint8_t drive, uint32_t offset) {
    MicrodriveBank *bank = (MicrodriveBank *)user_data;
    if (bank == NULL || drive >= MICRODRIVE_COUNT ||
        !bank->drives[drive].inserted || offset >= bank->drives[drive].data_size) {
        return 0xFF;
    }
    MicrodriveCartridge *cartridge = &bank->drives[drive];
    return cartridge->data[offset + (cartridge->raw ? RMD_HEADER_SIZE : 0)];
}

void microdrive_write_byte(void *user_data, uint8_t drive, uint32_t offset, uint8_t value) {
    MicrodriveBank *bank = (MicrodriveBank *)user_data;
    MicrodriveCartridge *cartridge;

    if (bank == NULL || drive >= MICRODRIVE_COUNT) {
        return;
    }
    cartridge = &bank->drives[drive];
    if (!cartridge->inserted || cartridge->write_protected || offset >= cartridge->data_size) {
        return;
    }
    if (cartridge->raw) {
        microdrive_raw_write(user_data, drive, offset, value, true);
        return;
    }
    if (cartridge->data[offset] != value) {
        cartridge->data[offset] = value;
        cartridge->dirty = true;
    }
}

uint8_t microdrive_raw_flags(void *user_data, uint8_t drive, uint32_t offset)
{
    MicrodriveBank *bank = user_data;
    if (!microdrive_ready(bank, drive) || !bank->drives[drive].raw)
        return 0xFF;
    MicrodriveCartridge *cartridge = &bank->drives[drive];
    return offset < cartridge->data_size ?
        cartridge->data[RMD_HEADER_SIZE + cartridge->data_size + offset] & 3 : 0;
}

void microdrive_raw_write(void *user_data, uint8_t drive, uint32_t offset,
                          uint8_t value, bool has_data)
{
    MicrodriveBank *bank = user_data;
    if (microdrive_write_protected(bank, drive))
        return;
    MicrodriveCartridge *cartridge = &bank->drives[drive];
    if (!cartridge->raw || offset >= cartridge->data_size)
        return;
    uint8_t *flags = cartridge->data + RMD_HEADER_SIZE + cartridge->data_size + offset;
    uint8_t *byte = cartridge->data + RMD_HEADER_SIZE + offset;
    if ((*flags & 2) == 0 && (*byte != value || (*flags & 1) != has_data)) {
        *byte = value;
        *flags = (uint8_t)((*flags & 0xFE) | has_data);
        cartridge->dirty = true;
    }
}
