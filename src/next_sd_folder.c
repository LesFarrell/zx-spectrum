#include "next_sd_folder.h"

#include <stdio.h>
#include <stdint.h>
#include <share.h>
#include <wchar.h>

#include "ff.h"
#include "diskio.h"
#include "next_sd.h"

/* FatFs is only mounted synchronously while preparing the guest's card.
   The SPI device opens its own file after this filesystem is unmounted. */
static FILE *next_sd_import_image;
static bool next_sd_import_writable;
static uint64_t next_sd_import_sectors;

DSTATUS disk_status(BYTE drive)
{
    if (drive != 0 || next_sd_import_image == NULL)
        return STA_NOINIT;
    return next_sd_import_writable ? 0 : STA_PROTECT;
}

DSTATUS disk_initialize(BYTE drive)
{
    return disk_status(drive);
}

DRESULT disk_read(BYTE drive, BYTE *buffer, LBA_t sector, UINT count)
{
    if (disk_status(drive) & STA_NOINIT)
        return RES_NOTRDY;
    if ((uint64_t)sector + count > next_sd_import_sectors)
        return RES_PARERR;
    return _fseeki64(next_sd_import_image, (int64_t)sector * NEXT_SD_BLOCK_SIZE, SEEK_SET) == 0 &&
           fread(buffer, NEXT_SD_BLOCK_SIZE, count, next_sd_import_image) == count ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE drive, const BYTE *buffer, LBA_t sector, UINT count)
{
    const DSTATUS status = disk_status(drive);
    if (status & STA_NOINIT)
        return RES_NOTRDY;
    if (status & STA_PROTECT)
        return RES_WRPRT;
    if ((uint64_t)sector + count > next_sd_import_sectors)
        return RES_PARERR;
    return _fseeki64(next_sd_import_image, (int64_t)sector * NEXT_SD_BLOCK_SIZE, SEEK_SET) == 0 &&
           fwrite(buffer, NEXT_SD_BLOCK_SIZE, count, next_sd_import_image) == count ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    (void)buffer;
    if (disk_status(drive) & STA_NOINIT)
        return RES_NOTRDY;
    if (command != CTRL_SYNC)
        return RES_PARERR;
    return !next_sd_import_writable || fflush(next_sd_import_image) == 0 ? RES_OK : RES_ERROR;
}

static FRESULT next_sd_copy_host_file(const wchar_t *source, const char *target, const FILINFO *stamp)
{
    FILE *input = _wfsopen(source, L"rb", _SH_DENYWR);
    if (input == NULL)
        return FR_DISK_ERR;
    FIL output;
    FRESULT result = f_open(&output, target, FA_CREATE_ALWAYS | FA_WRITE);
    if (result == FR_OK)
    {
        uint8_t buffer[32768];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), input)) != 0)
        {
            UINT written = 0;
            result = f_write(&output, buffer, (UINT)count, &written);
            if (result == FR_OK && written != count)
                result = FR_DENIED;
            if (result != FR_OK)
                break;
        }
        const FRESULT closed = f_close(&output);
        if (result == FR_OK)
            result = ferror(input) ? FR_DISK_ERR : closed;
        if (result == FR_OK)
            result = f_utime(target, stamp);
    }
    fclose(input);
    return result;
}

static FRESULT next_sd_import_folder(const wchar_t *folder, const char *destination,
                                    bool write, bool *changed, char *error, size_t error_size)
{
    wchar_t search[MAX_PATH];
    WIN32_FIND_DATAW entry;
    if (swprintf(search, _countof(search), L"%ls\\*", folder) < 0)
        return FR_INVALID_NAME;
    HANDLE find = FindFirstFileW(search, &entry);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? FR_OK : FR_DISK_ERR;
    FRESULT result = FR_OK;
    do
    {
        if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0 ||
            (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            continue;

        wchar_t source[MAX_PATH];
        char target[MAX_PATH * 4];
        char name[MAX_PATH * 4];
        if (swprintf(source, _countof(source), L"%ls\\%ls", folder, entry.cFileName) < 0 ||
            !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry.cFileName, -1,
                                name, sizeof(name), NULL, NULL))
        {
            result = FR_INVALID_NAME;
            break;
        }
        const int length = snprintf(target, sizeof(target), "%s/%s", destination, name);
        if (length < 0 || (size_t)length >= sizeof(target))
        {
            result = FR_INVALID_NAME;
            break;
        }

        FILINFO existing;
        const FRESULT stat = f_stat(target, &existing);
        const bool directory = (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (stat != FR_OK && stat != FR_NO_FILE)
            result = stat;
        else if (stat == FR_OK && directory != ((existing.fattrib & AM_DIR) != 0))
            result = FR_DENIED;
        else if (directory)
        {
            if (stat == FR_NO_FILE)
            {
                *changed = true;
                if (!write)
                    break;
                result = f_mkdir(target);
            }
            if (result == FR_OK)
                result = next_sd_import_folder(source, target, write, changed, error, error_size);
        }
        else
        {
            FILETIME local;
            FILINFO stamp = {0};
            if (entry.nFileSizeHigh != 0)
                result = FR_DENIED;
            else if (!FileTimeToLocalFileTime(&entry.ftLastWriteTime, &local) ||
                     !FileTimeToDosDateTime(&local, &stamp.fdate, &stamp.ftime))
                result = FR_INVALID_PARAMETER;
            else if (stat == FR_NO_FILE || stamp.fdate > existing.fdate ||
                     (stamp.fdate == existing.fdate && stamp.ftime > existing.ftime))
            {
                *changed = true;
                if (!write)
                    break;
                result = next_sd_copy_host_file(source, target, &stamp);
            }
        }
        if (result != FR_OK && error[0] == '\0')
            snprintf(error, error_size, "Could not import '%s' into the Next SD card (FAT error %d).",
                     target, (int)result);
        if (result != FR_OK || (!write && *changed))
            break;
    } while (FindNextFileW(find, &entry));
    const DWORD enumeration_error = GetLastError();
    FindClose(find);
    if (result == FR_OK && (write || !*changed) && enumeration_error != ERROR_NO_MORE_FILES)
        result = FR_DISK_ERR;
    return result;
}

static bool next_sd_sync_folder(const wchar_t *image, const wchar_t *folder, bool write, bool *changed,
                                char *error, size_t error_size)
{
    FATFS filesystem;
    next_sd_import_image = _wfsopen(image, write ? L"r+b" : L"rb", _SH_DENYWR);
    if (next_sd_import_image == NULL)
    {
        snprintf(error, error_size, "Could not open the Next folder card. Check whether another emulator is using it.");
        return false;
    }
    next_sd_import_writable = write;
    const int64_t size = _fseeki64(next_sd_import_image, 0, SEEK_END) == 0 ? _ftelli64(next_sd_import_image) : -1;
    next_sd_import_sectors = size > 0 ? (uint64_t)size / NEXT_SD_BLOCK_SIZE : 0;
    FRESULT result = size > 0 && size % NEXT_SD_BLOCK_SIZE == 0
        ? f_mount(&filesystem, "0:", 1) : FR_DISK_ERR;
    if (result == FR_OK)
        result = next_sd_import_folder(folder, "0:", write, changed, error, error_size);
    f_mount(NULL, "0:", 0);
    const int closed = fclose(next_sd_import_image);
    next_sd_import_image = NULL;
    if ((result != FR_OK || closed != 0) && error[0] == '\0')
        snprintf(error, error_size, "Could not synchronize the Next SD folder (FAT error %d).", (int)result);
    return result == FR_OK && closed == 0;
}

bool next_sd_prepare_folder(
    const char *directory, const char *boot_image, char *out_image, size_t out_size,
    char *error, size_t error_size)
{
    wchar_t host[MAX_PATH], folder[MAX_PATH], image[MAX_PATH], boot[MAX_PATH], stage[MAX_PATH];
    bool changed = false;
    error[0] = '\0';
    const int length = snprintf(out_image, out_size, "%s\\sdcard.img", directory);
    if (length < 0 || (size_t)length >= out_size ||
        !MultiByteToWideChar(CP_ACP, 0, directory, -1, host, _countof(host)) ||
        !MultiByteToWideChar(CP_ACP, 0, out_image, -1, image, _countof(image)) ||
        !MultiByteToWideChar(CP_ACP, 0, boot_image, -1, boot, _countof(boot)) ||
        swprintf(folder, _countof(folder), L"%ls\\sdcard", host) < 0)
    {
        snprintf(error, error_size, "The Next SD card folder path is invalid or too long.");
        return false;
    }
    if (!CreateDirectoryW(folder, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
    {
        snprintf(error, error_size, "Could not create the sdcard folder beside the emulator.");
        return false;
    }
    const DWORD folder_attributes = GetFileAttributesW(folder);
    if (folder_attributes == INVALID_FILE_ATTRIBUTES || !(folder_attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (folder_attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    {
        snprintf(error, error_size, "The sdcard path must be a local folder beside the emulator.");
        return false;
    }

    const DWORD image_attributes = GetFileAttributesW(image);
    const bool exists = image_attributes != INVALID_FILE_ATTRIBUTES;
    if (exists && !next_sd_sync_folder(image, folder, false, &changed, error, error_size))
        return false;
    if (exists && !changed)
        return true;

    if (!GetTempFileNameW(host, L"zsd", 0, stage))
    {
        snprintf(error, error_size, "Could not create a temporary Next SD card image.");
        return false;
    }
    bool ok = CopyFileW(exists ? image : boot, stage, FALSE) != 0;
    if (ok)
    {
        /* A read-only boot template must still produce a writable card. */
        SetFileAttributesW(stage, FILE_ATTRIBUTE_NORMAL);
        ok = next_sd_sync_folder(stage, folder, true, &changed, error, error_size);
    }
    if (ok)
        ok = MoveFileExW(stage, image, MOVEFILE_WRITE_THROUGH | (exists ? MOVEFILE_REPLACE_EXISTING : 0)) != 0;
    if (!ok)
    {
        DeleteFileW(stage);
        if (error[0] == '\0')
            snprintf(error, error_size, "Could not create or update sdcard.img. Check permissions and free disk space.");
    }
    return ok;
}
