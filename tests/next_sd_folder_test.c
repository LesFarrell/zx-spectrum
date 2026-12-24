#include <windows.h>
#include <direct.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "next_sd_folder.h"

static bool make_boot_image(const char *path)
{
    /* Minimal 1.44 MB FAT12 volume with two FATs and an empty root. */
    uint8_t sector[512] = {
        0xEB, 0x3C, 0x90, 'Z', 'X', 'T', 'E', 'S', 'T', ' ', ' ',
        0, 2, 1, 1, 0, 2, 224, 0, 0x40, 0x0B, 0xF0, 9, 0, 18, 0, 2, 0
    };
    sector[510] = 0x55;
    sector[511] = 0xAA;
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    bool ok = true;
    for (unsigned i = 0; i < 2880; ++i)
    {
        ok = ok && fwrite(sector, 1, sizeof(sector), file) == sizeof(sector);
        memset(sector, 0, sizeof(sector));
        if (i == 0 || i == 9)
        {
            sector[0] = 0xF0;
            sector[1] = sector[2] = 0xFF;
        }
    }
    return fclose(file) == 0 && ok;
}

static bool write_host_file(const char *path)
{
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    const bool ok = fputs("Next SD folder regression", file) >= 0;
    return fclose(file) == 0 && ok;
}

static long find_data(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return -1;
    char sector[512];
    long position = 0;
    while (fread(sector, 1, sizeof(sector), file) == sizeof(sector))
    {
        if (memcmp(sector, "Next SD folder regression", 25) == 0)
        {
            fclose(file);
            return position;
        }
        position += sizeof(sector);
    }
    fclose(file);
    return -1;
}

static bool set_file_times(const char *path, const SYSTEMTIME *when, bool creation)
{
    HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    FILETIME value;
    const bool converted = SystemTimeToFileTime(when, &value) != 0;
    const bool set = converted &&
        SetFileTime(file, creation ? &value : NULL, NULL, creation ? NULL : &value) != 0;
    return CloseHandle(file) != 0 && set;
}

static bool file_starts_with(const char *path, int chr)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return false;
    const int got = fgetc(file);
    fclose(file);
    return got == chr;
}

/* Patch the terminator after `name` in a single-entry FAT LFN record, adding
   a trailing character that Windows would strip or treat specially. */
static bool set_lfn_terminator(const char *path, const char *name,
                               uint16_t expected, uint16_t replacement)
{
    static const size_t offsets[13] = {
        1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
    };
    const size_t length = strlen(name);
    if (length >= 13)
        return false;
    FILE *file = fopen(path, "r+b");
    if (file == NULL)
        return false;
    uint8_t entry[32];
    bool patched = false;
    while (fread(entry, 1, sizeof(entry), file) == sizeof(entry))
    {
        if (entry[11] != 0x0F || entry[0] != 0x41)
            continue;
        uint16_t chars[13];
        for (size_t i = 0; i < 13; ++i)
            chars[i] = (uint16_t)(entry[offsets[i]] |
                                  ((uint16_t)entry[offsets[i] + 1] << 8));
        bool match = chars[length] == expected;
        for (size_t i = 0; i < length && match; ++i)
            if (chars[i] != (uint8_t)name[i])
                match = false;
        for (size_t i = length + 1; i < 13 && match; ++i)
            if (chars[i] != 0xFFFF)
                match = false;
        if (!match)
            continue;
        const long position = ftell(file) - (long)sizeof(entry) + (long)offsets[length];
        const uint8_t bytes[2] = {
            (uint8_t)replacement, (uint8_t)(replacement >> 8)
        };
        patched = fseek(file, position, SEEK_SET) == 0 &&
                  fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
        break;
    }
    return fclose(file) == 0 && patched;
}

int main(void)
{
    char directory[MAX_PATH], boot[MAX_PATH], folder[MAX_PATH], nested[MAX_PATH], host[MAX_PATH];
    char image[MAX_PATH] = {0};
    char error[256] = {0};
    if (!GetTempFileNameA("build\\tests", "zsd", 0, directory) ||
        !DeleteFileA(directory) || _mkdir(directory) != 0)
        return 1;
    snprintf(boot, sizeof(boot), "%s\\boot.img", directory);
    snprintf(folder, sizeof(folder), "%s\\sdcard", directory);
    snprintf(nested, sizeof(nested), "%s\\Games and Demos", folder);
    snprintf(host, sizeof(host), "%s\\A long file name.txt", nested);
    snprintf(image, sizeof(image), "%s\\cache.img", directory);
    bool ok = make_boot_image(boot) && _mkdir(folder) == 0 && _mkdir(nested) == 0 &&
              write_host_file(host) && next_sd_prepare_folder(folder, image, boot, error, sizeof(error));
    const long offset = ok ? find_data(image) : -1;
    ok = ok && offset >= 0 && find_data(boot) < 0;
    if (ok)
    {
        FILE *guest = fopen(image, "r+b");
        ok = guest != NULL;
        if (guest != NULL)
        {
            ok = fseek(guest, offset, SEEK_SET) == 0 && fputc('G', guest) != EOF;
            ok = fclose(guest) == 0 && ok;
        }
        ok = ok && next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             find_data(image) < 0;
    }
    if (ok)
    {
        /* Export direction: a card file newer than its folder copy wins
           over the folder (the guest flipped its first byte above, and
           making the folder copy look older must not undo the guest's
           change). A guest-created file (no folder copy, timestamp not
           older than the card image) is exported into the folder. */
        const SYSTEMTIME old_time = {2020, 1, 1, 1, 12, 0, 0, 0};
        ok = set_file_times(host, &old_time, false) &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             find_data(image) < 0 && file_starts_with(host, 'G');
        ok = ok && remove(host) == 0 &&
             set_file_times(image, &old_time, true) &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             file_starts_with(host, 'G');
    }
    if (ok)
    {
        /* A conflicting directory cannot replace the guest file. The
           previous image is retained and becomes usable again on retry. */
        ok = remove(host) == 0 && _mkdir(host) == 0 &&
             !next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             _rmdir(host) == 0 && next_sd_prepare_folder(folder, image, boot, error, sizeof(error));
    }
    if (ok)
    {
        /* A guest-created subdirectory absent from the host folder is
           created on export, along with the file inside it. */
        char guest_dir[MAX_PATH], guest_file[MAX_PATH];
        const SYSTEMTIME old_time = {2020, 1, 1, 1, 12, 0, 0, 0};
        snprintf(guest_dir, sizeof(guest_dir), "%s\\GuestDir", folder);
        snprintf(guest_file, sizeof(guest_file), "%s\\Inner file.txt", guest_dir);
        ok = _mkdir(guest_dir) == 0 && write_host_file(guest_file) &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             remove(guest_file) == 0 && _rmdir(guest_dir) == 0 &&
             set_file_times(image, &old_time, true) &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             GetFileAttributesA(guest_dir) != INVALID_FILE_ATTRIBUTES &&
             file_starts_with(guest_file, 'N');
        remove(guest_file);
        _rmdir(guest_dir);
        ok = ok && GetFileAttributesA(guest_dir) == INVALID_FILE_ATTRIBUTES;
    }
    if (ok)
    {
        /* A legacy sdcard.img beside the folder migrates to the working
           image path and disappears. */
        char legacy[MAX_PATH];
        snprintf(legacy, sizeof(legacy), "%s\\sdcard.img", directory);
        FILE *legacy_file = fopen(legacy, "rb");
        ok = rename(image, legacy) == 0 && legacy_file == NULL &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             fopen(legacy, "rb") == NULL && file_starts_with(host, 'G');
    }
    if (ok)
    {
        /* Card entries with trailing dots or spaces alias an existing host
           file on Windows and must be rejected before export overwrites it. */
        char aliased[MAX_PATH];
        snprintf(aliased, sizeof(aliased), "%s\\Bad Name.txt", folder);
        ok = write_host_file(aliased) &&
             next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             set_lfn_terminator(image, "Bad Name.txt", 0, '.') &&
             !next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             set_lfn_terminator(image, "Bad Name.txt", '.', ' ') &&
             !next_sd_prepare_folder(folder, image, boot, error, sizeof(error)) &&
             file_starts_with(aliased, 'N');
        remove(aliased);
    }
    if (ok)
    {
        /* Open an external game twice, then check the guest directory by
           exporting it. Unrelated documents must stay off the card. */
        char game[MAX_PATH], asset[MAX_PATH], note[MAX_PATH], guest[MAX_PATH], again[MAX_PATH];
        char exported[MAX_PATH], path[MAX_PATH];
        const SYSTEMTIME old_time = {2020, 1, 1, 1, 12, 0, 0, 0};
        snprintf(game, sizeof(game), "%s\\My game.nex", directory);
        snprintf(asset, sizeof(asset), "%s\\Level.dat", directory);
        snprintf(note, sizeof(note), "%s\\Private.txt", directory);
        ok = make_boot_image(image) && set_file_times(image, &old_time, true) &&
             !next_sd_stage_nex(image, game, guest, sizeof(guest), error, sizeof(error)) &&
             write_host_file(game) && write_host_file(asset) && write_host_file(note) &&
             next_sd_stage_nex(image, game, guest, sizeof(guest), error, sizeof(error)) &&
             next_sd_stage_nex(image, game, again, sizeof(again), error, sizeof(error)) &&
             strcmp(guest, again) == 0 && strstr(guest, "/game.nex") != NULL &&
             next_sd_export_folder(folder, image, error, sizeof(error));
        if (ok)
        {
            *strrchr(guest, '/') = 0;
            snprintf(exported, sizeof(exported), "%s\\%s", folder, guest + 1);
            snprintf(path, sizeof(path), "%s\\game.nex", exported);
            ok = file_starts_with(path, 'N');
            remove(path);
            snprintf(path, sizeof(path), "%s\\Level.dat", exported);
            ok = ok && file_starts_with(path, 'N');
            remove(path);
            ok = ok && _rmdir(exported) == 0;
        }
        remove(game);
        remove(asset);
        remove(note);
    }
    if (!ok)
        fprintf(stderr, "Next SD folder test failed: %s\n", error);
    else
        puts("Next SD folder import, guest persistence and conflict checks passed.");
    _rmdir(host);
    remove(host);
    _rmdir(nested);
    _rmdir(folder);
    remove(image);
    remove(boot);
    _rmdir(directory);
    return !ok;
}
