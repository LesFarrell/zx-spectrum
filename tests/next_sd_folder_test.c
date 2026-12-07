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
    bool ok = make_boot_image(boot) && _mkdir(folder) == 0 && _mkdir(nested) == 0 &&
              write_host_file(host) && next_sd_prepare_folder(directory, boot, image, sizeof(image), error, sizeof(error));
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
        ok = ok && next_sd_prepare_folder(directory, boot, image, sizeof(image), error, sizeof(error)) &&
             find_data(image) < 0;
    }
    if (ok)
    {
        /* A conflicting directory cannot replace the guest file. The
           previous image is retained and becomes usable again on retry. */
        ok = remove(host) == 0 && _mkdir(host) == 0 &&
             !next_sd_prepare_folder(directory, boot, image, sizeof(image), error, sizeof(error)) &&
             _rmdir(host) == 0 && next_sd_prepare_folder(directory, boot, image, sizeof(image), error, sizeof(error));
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
