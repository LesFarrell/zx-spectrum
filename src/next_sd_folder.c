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

/* OneDrive Files On-Demand marks synced files and folders as cloud reparse
   points. They stay at their normal path, so allow them while still
   rejecting junctions and symlinks that could redirect outside the folder. */
static bool next_sd_reparse_is_cloud(DWORD tag)
{
    return (tag & ~(DWORD)IO_REPARSE_TAG_CLOUD_MASK) == (DWORD)IO_REPARSE_TAG_CLOUD;
}

static bool next_sd_path_is_link(const wchar_t *path)
{
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        return false;
    wchar_t trimmed[MAX_PATH];
    const wchar_t *query = path;
    const size_t length = wcslen(path);
    if (length > 0 && (path[length - 1] == L'\\' || path[length - 1] == L'/') &&
        length < _countof(trimmed))
    {
        wcsncpy(trimmed, path, length);
        trimmed[length - 1] = L'\0';
        if (trimmed[0] != L'\0' && trimmed[wcslen(trimmed) - 1] != L':')
            query = trimmed;
    }
    WIN32_FIND_DATAW entry;
    const HANDLE find = FindFirstFileW(query, &entry);
    if (find == INVALID_HANDLE_VALUE)
        return true;
    const DWORD tag = entry.dwReserved0;
    FindClose(find);
    return !next_sd_reparse_is_cloud(tag);
}

static FRESULT next_sd_copy_host_file(const wchar_t *source, const char *target, const FILINFO *stamp)
{
    /* Copy to a staging name first and rename over the destination;
       truncating the FAT file in place would leave it corrupt if the
       host copy failed part-way. The ".nxtmp" suffix can push a target
       near the FatFs LFN limit (255) past the name limit, though, so
       such targets fall back to a direct write. */
    char stage[1024];
    const int stage_length = snprintf(stage, sizeof(stage), "%s.nxtmp", target);
    const bool staged = stage_length >= 0 && (size_t)stage_length < sizeof(stage) &&
                        (size_t)stage_length < 256u;
    const char *out_name = staged ? stage : target;
    FILE *input = _wfsopen(source, L"rb", _SH_DENYWR);
    if (input == NULL)
        return FR_DISK_ERR;
    FIL output;
    FRESULT result = f_open(&output, out_name, FA_CREATE_ALWAYS | FA_WRITE);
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
            result = f_utime(out_name, stamp);
        if (result == FR_OK && staged)
        {
            result = f_rename(stage, target);
            if (result != FR_OK)
            {
                /* FatFs rename refuses an existing destination. */
                (void)f_unlink(target);
                result = f_rename(stage, target);
            }
        }
        if (result != FR_OK && staged)
            (void)f_unlink(stage);
    }
    fclose(input);
    return result;
}

/* A NEX may be opened from Downloads or the desktop. Never mirror the
   whole parent directory to the guest. */
static bool next_sd_game_asset(const WIN32_FIND_DATAW *entry, bool nested)
{
    static const wchar_t *const folders[] = {
        L"assets", L"gfx", L"music", L"audio", L"data", L"levels", L"common",
        L"bin", L"pal", L"spr", L"txt", L"maps", L"sound", L"sfx", L"res"
    };
    static const wchar_t *const extensions[] = {
        L".bin", L".dat", L".scr", L".nxi", L".nxa", L".nxp", L".spr", L".pal",
        L".map", L".til", L".pcm", L".pt3", L".afb", L".raw", L".idx", L".prg",
        L".mag", L".sav", L".npl", L".ntf", L".wpl", L".rgb"
    };
    const wchar_t *name = entry->cFileName;
    if (entry->dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
        return false;
    if (entry->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
    {
        for (size_t i = 0; i < _countof(folders); ++i)
            if (_wcsicmp(name, folders[i]) == 0)
                return true;
        return nested || (_wcsnicmp(name, L"level", 5) == 0 &&
                          name[5] && wcsspn(name + 5, L"0123456789") == wcslen(name + 5));
    }
    const wchar_t *ext = wcsrchr(name, L'.');
    if (!ext)
        return false;
    for (size_t i = 0; i < _countof(extensions); ++i)
        if (_wcsicmp(ext, extensions[i]) == 0)
            return true;
    return nested && _wcsicmp(ext, L".txt") == 0;
}

static FRESULT next_sd_import_folder(const wchar_t *folder, const char *destination,
                                    bool game_only, bool nested,
                                    bool write, bool *changed, char *error, size_t error_size)
{
    wchar_t search[MAX_PATH];
    WIN32_FIND_DATAW entry;
    const int search_len = swprintf(search, _countof(search), L"%ls\\*", folder);
    if (search_len < 0 || (size_t)search_len >= _countof(search))
        return FR_INVALID_NAME;
    HANDLE find = FindFirstFileW(search, &entry);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? FR_OK : FR_DISK_ERR;
    FRESULT result = FR_OK;
    do
    {
        if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0 ||
            ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
             !next_sd_reparse_is_cloud(entry.dwReserved0)))
            continue;

        if (game_only && !next_sd_game_asset(&entry, nested))
            continue;
        wchar_t source[MAX_PATH];
        char target[MAX_PATH * 4];
        char name[MAX_PATH * 4];
        const int source_len = swprintf(source, _countof(source), L"%ls\\%ls", folder, entry.cFileName);
        if (source_len < 0 || (size_t)source_len >= _countof(source) ||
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
                result = next_sd_import_folder(source, target, game_only, true,
                                               write, changed, error, error_size);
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
                                const wchar_t *program, const char *destination,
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
    if (result == FR_OK && program)
    {
        result = f_mkdir(destination);
        if (result == FR_EXIST)
            result = FR_OK;
    }
    if (result == FR_OK)
        result = next_sd_import_folder(folder, destination, program != NULL, false,
                                       write, changed, error, error_size);
    if (result == FR_OK && program)
    {
        char target[48];
        FILINFO stamp = {0};
        WIN32_FILE_ATTRIBUTE_DATA info;
        FILETIME local;
        snprintf(target, sizeof(target), "%s/game.nex", destination);
        if (!GetFileAttributesExW(program, GetFileExInfoStandard, &info) ||
            !FileTimeToLocalFileTime(&info.ftLastWriteTime, &local) ||
            !FileTimeToDosDateTime(&local, &stamp.fdate, &stamp.ftime))
            result = FR_DISK_ERR;
        else
            result = next_sd_copy_host_file(program, target, &stamp);
    }
    f_mount(NULL, "0:", 0);
    const int closed = fclose(next_sd_import_image);
    next_sd_import_image = NULL;
    if ((result != FR_OK || closed != 0) && error[0] == '\0')
        snprintf(error, error_size, "Could not synchronize the Next SD folder (FAT error %d).", (int)result);
    return result == FR_OK && closed == 0;
}

bool next_sd_stage_nex(const char *image, const char *program,
                       char *guest_path, size_t capacity, char *error, size_t error_size)
{
    wchar_t image_w[MAX_PATH], path[MAX_PATH], absolute[MAX_PATH];
    wchar_t *name = NULL;
    bool changed = false;
    if (!MultiByteToWideChar(CP_ACP, 0, image, -1, image_w, MAX_PATH) ||
        !MultiByteToWideChar(CP_ACP, 0, program, -1, path, MAX_PATH))
        goto invalid;
    const DWORD length = GetFullPathNameW(path, MAX_PATH, absolute, &name);
    if (!length || length >= MAX_PATH || !name || name <= absolute ||
        GetFileAttributesW(absolute) == INVALID_FILE_ATTRIBUTES)
        goto invalid;

    /* Keep commands short and keyboard-safe, with a stable save directory
       for each host path, including games with identical filenames. */
    uint32_t id = 2166136261u;
    for (DWORD i = 0; i < length; ++i)
        id = (id ^ (uint32_t)towlower(absolute[i])) * 16777619u;
    char destination[24];
    snprintf(destination, sizeof(destination), "0:/n%08x", id);
    if (snprintf(guest_path, capacity, "%s/game.nex", destination + 2) >= (int)capacity)
        goto invalid;
    wmemcpy(path, absolute, (size_t)(name - absolute));
    path[name - absolute - 1] = 0;
    return next_sd_sync_folder(image_w, path, true, &changed, absolute, destination, error, error_size);

invalid:
    snprintf(error, error_size, "Invalid or missing Next program path.");
    return false;
}

/* ----- Export: files the guest created/updated on the card go back to the
   host folder, so the folder stays a faithful mirror of the card. A card
   file is exported when it is newer than its folder counterpart, or when
   the folder has no counterpart and the file's DOS timestamp is not older
   than the card image itself (files that shipped in the boot template keep
   their old timestamps and are not dumped into the folder). Folder files
   are never deleted; the newer timestamp wins in either direction. ----- */

static uint32_t next_sd_dos_stamp(WORD date, WORD time)
{
    return ((uint32_t)date << 16) | time;
}

static bool next_sd_filetime_to_dos_stamp(const FILETIME *file_time, uint32_t *stamp)
{
    FILETIME local;
    FILINFO dos = {0};
    if (!FileTimeToLocalFileTime(file_time, &local) ||
        !FileTimeToDosDateTime(&local, &dos.fdate, &dos.ftime))
        return false;
    *stamp = next_sd_dos_stamp(dos.fdate, dos.ftime);
    return true;
}

/* DOS stamp of the image file's creation time; files already on the boot
   template predate it. Returns 0 when unavailable (export everything). */
static uint32_t next_sd_image_birth_stamp(const wchar_t *image)
{
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    uint32_t stamp = 0;
    if (GetFileAttributesExW(image, GetFileExInfoStandard, &attributes))
        (void)next_sd_filetime_to_dos_stamp(&attributes.ftCreationTime, &stamp);
    return stamp;
}

/* Host stamp for a path; *missing is set when there is no such host path. */
static bool next_sd_host_stamp(const wchar_t *path, uint32_t *stamp, bool *missing, bool *is_dir)
{
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    *missing = false;
    *is_dir = false;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &attributes))
    {
        *missing = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
        return *missing;
    }
    *is_dir = (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return next_sd_filetime_to_dos_stamp(&attributes.ftLastWriteTime, stamp);
}

/* A FAT entry name must be a single safe path component before it is
   joined onto the host folder: no separators, drive colons, control
   characters, or dot-only components (including trailing-dot/space
   variants that Windows would normalise away). */
static bool next_sd_entry_name_is_safe(const char *name)
{
    const size_t length = strlen(name);
    if (length == 0)
        return false;
    /* Reject trailing dots/spaces outright: Windows normalises them away,
       so "foo." would alias "foo" inside the export folder. */
    if (name[length - 1] == ' ' || name[length - 1] == '.')
        return false;
    /* Reserved DOS device names (with any extension) cannot be
       created as files on the host. */
    {
        size_t base_length = 0;
        static const char *const reserved[] = {
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
        while (base_length < length && name[base_length] != '.')
            ++base_length;
        for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); ++i)
        {
            if (strlen(reserved[i]) == base_length &&
                _strnicmp(name, reserved[i], base_length) == 0)
            {
                return false;
            }
        }
    }
    for (size_t i = 0; i < length; ++i)
    {
        const unsigned char ch = (unsigned char)name[i];
        if (ch < 0x20 || ch == '/' || ch == '\\' || ch == ':')
            return false;
    }
    return true;
}

static FRESULT next_sd_export_file(const char *fat_path, const wchar_t *host_path,
                                   WORD date, WORD time, char *error, size_t error_size)
{
    FIL input;
    const FRESULT opened = f_open(&input, fat_path, FA_READ);
    if (opened != FR_OK)
        return opened;
    wchar_t stage[MAX_PATH];
    HANDLE output = INVALID_HANDLE_VALUE;
    /* Unique stage name opened CREATE_NEW so a planted symlink at a
       predictable path cannot redirect the export. */
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
        if (swprintf(stage, _countof(stage), L"%ls.%lu.%llu.%u.next-tmp", host_path,
                     (unsigned long)GetCurrentProcessId(),
                     (unsigned long long)GetTickCount64(), attempt) < 0)
        {
            f_close(&input);
            return FR_INVALID_NAME;
        }
        output = CreateFileW(stage, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, NULL);
        if (output != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS)
            break;
    }
    if (output == INVALID_HANDLE_VALUE)
    {
        f_close(&input);
        return FR_DISK_ERR;
    }
    FRESULT result = FR_OK;
    uint8_t buffer[8192];
    for (;;)
    {
        UINT read = 0;
        result = f_read(&input, buffer, sizeof(buffer), &read);
        if (result != FR_OK || read == 0)
            break;
        DWORD written = 0;
        if (!WriteFile(output, buffer, read, &written, NULL) || written != read)
        {
            result = FR_DISK_ERR;
            break;
        }
    }
    if (f_close(&input) != FR_OK && result == FR_OK)
        result = FR_DISK_ERR;
    if (CloseHandle(output) == 0 && result == FR_OK)
        result = FR_DISK_ERR;
    if (result == FR_OK &&
        !MoveFileExW(stage, host_path, MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
        result = FR_DISK_ERR;
    if (result != FR_OK)
    {
        DeleteFileW(stage);
        if (error[0] == '\0')
            snprintf(error, error_size, "Could not export '%s' from the Next SD card to the folder (FAT error %d).",
                     fat_path, (int)result);
        return result;
    }
    /* Give the folder copy the card timestamp so the next sync sees the
       two sides as equal instead of exporting/importing it again. */
    FILETIME local;
    if (DosDateTimeToFileTime(date, time, &local))
    {
        FILETIME system_time;
        if (LocalFileTimeToFileTime(&local, &system_time))
        {
            HANDLE file = CreateFileW(host_path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, NULL);
            if (file != INVALID_HANDLE_VALUE)
            {
                SetFileTime(file, NULL, NULL, &system_time);
                CloseHandle(file);
            }
        }
    }
    return FR_OK;
}

static FRESULT next_sd_export_tree(const char *fat_directory, const wchar_t *host_directory,
                                   uint32_t birth_stamp, char *error, size_t error_size)
{
    DIR directory;
    FILINFO entry;
    FRESULT result = f_opendir(&directory, fat_directory);
    if (result != FR_OK)
        return result;
    for (;;)
    {
        result = f_readdir(&directory, &entry);
        if (result != FR_OK || entry.fname[0] == '\0')
            break;
        char fat_path[MAX_PATH * 4];
        wchar_t host_path[MAX_PATH];
        wchar_t host_name[MAX_PATH];
        if (strcmp(entry.fname, ".") != 0 && strcmp(entry.fname, "..") != 0 &&
            (entry.fattrib & 0x08) == 0) /* not a volume label */
        {
            if (!next_sd_entry_name_is_safe(entry.fname))
            {
                result = FR_INVALID_NAME;
                break;
            }
            const int fat_length = snprintf(fat_path, sizeof(fat_path), "%s/%s", fat_directory, entry.fname);
            if (fat_length < 0 || (size_t)fat_length >= sizeof(fat_path) ||
                !MultiByteToWideChar(CP_UTF8, 0, entry.fname, -1,
                                     host_name, _countof(host_name)))
            {
                result = FR_INVALID_NAME;
                break;
            }
            /* host_path must be built after host_name is converted, or it
               joins the directory with stale stack contents. */
            const int host_path_len = swprintf(host_path, _countof(host_path), L"%ls\\%ls", host_directory, host_name);
            if (host_path_len < 0 || (size_t)host_path_len >= _countof(host_path))
            {
                result = FR_INVALID_NAME;
                break;
            }
            {
                /* Defence in depth: the joined path must stay inside
                   the export directory. */
                const size_t directory_length = wcslen(host_directory);
                const bool trailing_separator =
                    directory_length > 0 && host_directory[directory_length - 1] == L'\\';
                const size_t prefix_length = trailing_separator ?
                                             directory_length : directory_length + 1;
                if (wcslen(host_path) <= prefix_length ||
                    _wcsnicmp(host_path, host_directory,
                              trailing_separator ? directory_length : directory_length) != 0 ||
                    (!trailing_separator && host_path[directory_length] != L'\\'))
                {
                    result = FR_INVALID_NAME;
                    break;
                }
            }
            if ((entry.fattrib & AM_DIR) != 0)
            {
                if (next_sd_path_is_link(host_path))
                {
                    /* A junction planted inside the sdcard folder must
                       not redirect the export outside it (the textual
                       prefix check above cannot see through links). */
                    result = FR_INVALID_NAME;
                }
                else
                {
                    uint32_t stamp = 0;
                    bool missing = false, is_dir = false;
                    const bool known = next_sd_host_stamp(host_path, &stamp, &missing, &is_dir);
                    if (known && !missing && !is_dir)
                        continue; /* Import reports the file/dir conflict. */
                    if (missing && !CreateDirectoryW(host_path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
                    {
                        result = FR_DISK_ERR;
                    }
                    else
                    {
                        result = next_sd_export_tree(fat_path, host_path, birth_stamp, error, error_size);
                    }
                }
            }
            else
            {
                if (next_sd_path_is_link(host_path))
                {
                    /* A file link planted at the export destination must
                       not redirect the write outside the sdcard folder,
                       same threat model as the junction check above. */
                    result = FR_INVALID_NAME;
                }
                else
                {
                    uint32_t host_stamp = 0;
                    bool missing = false, is_dir = false;
                    const uint32_t card_stamp = next_sd_dos_stamp(entry.fdate, entry.ftime);
                    const bool known = next_sd_host_stamp(host_path, &host_stamp, &missing, &is_dir);
                    if (is_dir)
                        continue; /* Import reports the dir/file conflict. */
                    if (known && !missing && card_stamp <= host_stamp)
                        continue;
                    if (missing && card_stamp < birth_stamp)
                        continue; /* Shipped with the boot template, not guest-made. */
                    result = next_sd_export_file(fat_path, host_path, entry.fdate, entry.ftime,
                                                 error, error_size);
                }
            }
            if (result != FR_OK)
                break;
        }
    }
    f_closedir(&directory);
    return result;
}

static bool next_sd_export_image(const wchar_t *image, const wchar_t *folder,
                                 uint32_t birth_override,
                                 char *error, size_t error_size)
{
    FATFS filesystem;
    next_sd_import_image = _wfsopen(image, L"rb", _SH_DENYWR);
    if (next_sd_import_image == NULL)
    {
        snprintf(error, error_size, "Could not open the Next folder card to export files to the sdcard folder.");
        return false;
    }
    next_sd_import_writable = false;
    const int64_t size = _fseeki64(next_sd_import_image, 0, SEEK_END) == 0 ? _ftelli64(next_sd_import_image) : -1;
    next_sd_import_sectors = size > 0 ? (uint64_t)size / NEXT_SD_BLOCK_SIZE : 0;
    FRESULT result = size > 0 && size % NEXT_SD_BLOCK_SIZE == 0
        ? f_mount(&filesystem, "0:", 1) : FR_DISK_ERR;
    if (result == FR_OK)
        result = next_sd_export_tree("0:", folder,
            birth_override != 0 ? birth_override : next_sd_image_birth_stamp(image),
            error, error_size);
    f_mount(NULL, "0:", 0);
    const int closed = fclose(next_sd_import_image);
    next_sd_import_image = NULL;
    if ((result != FR_OK || closed != 0) && error[0] == '\0')
        snprintf(error, error_size, "Could not export the Next SD card to the sdcard folder (FAT error %d).", (int)result);
    return result == FR_OK && closed == 0;
}

bool next_sd_export_folder(
    const char *folder, const char *image,
    char *error, size_t error_size)
{
    wchar_t folder_w[MAX_PATH], image_w[MAX_PATH];
    error[0] = '\0';
    if (!MultiByteToWideChar(CP_ACP, 0, folder, -1, folder_w, _countof(folder_w)) ||
        !MultiByteToWideChar(CP_ACP, 0, image, -1, image_w, _countof(image_w)))
    {
        snprintf(error, error_size, "The Next SD card path is invalid or too long.");
        return false;
    }
    return next_sd_export_image(image_w, folder_w, 0, error, error_size);
}

bool next_sd_prepare_folder(
    const char *folder_path, const char *image_path, const char *boot_image,
    char *error, size_t error_size)
{
    wchar_t folder[MAX_PATH], image[MAX_PATH], boot[MAX_PATH], stage[MAX_PATH];
    wchar_t legacy[MAX_PATH], image_dir[MAX_PATH];
    bool changed = false;
    uint32_t birth_override = 0;
    error[0] = '\0';
    if (!MultiByteToWideChar(CP_ACP, 0, folder_path, -1, folder, _countof(folder)) ||
        !MultiByteToWideChar(CP_ACP, 0, image_path, -1, image, _countof(image)) ||
        !MultiByteToWideChar(CP_ACP, 0, boot_image, -1, boot, _countof(boot)))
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
        next_sd_path_is_link(folder))
    {
        snprintf(error, error_size, "The sdcard path must be a folder beside the emulator, not a link.");
        return false;
    }

    /* Migrate a legacy <folder-parent>\sdcard.img working image. A rename
       keeps the file identity that saved states refer to; a copy (other
       volume) loses it, and the legacy creation stamp is kept so the
       first export still recognises template files. */
    bool exists = GetFileAttributesW(image) != INVALID_FILE_ATTRIBUTES;
    if (!exists)
    {
        wchar_t *slash = wcsrchr(folder, L'\\');
        if (slash != NULL && slash != folder)
        {
            *slash = L'\0';
            if (swprintf(legacy, _countof(legacy), L"%ls\\sdcard.img", folder) >= 0 &&
                wcscmp(legacy, image) != 0 &&
                GetFileAttributesW(legacy) != INVALID_FILE_ATTRIBUTES)
            {
                const uint32_t legacy_birth = next_sd_image_birth_stamp(legacy);
                if (MoveFileExW(legacy, image, 0))
                {
                    exists = true;
                }
                else if (CopyFileW(legacy, image, TRUE))
                {
                    DeleteFileW(legacy);
                    birth_override = legacy_birth;
                    exists = true;
                }
            }
            *slash = L'\\';
        }
    }
    if (exists && !next_sd_export_image(image, folder, birth_override, error, error_size))
        return false;
    if (exists && !next_sd_sync_folder(image, folder, false, &changed, NULL, "0:", error, error_size))
        return false;
    if (exists && !changed)
        return true;

    wcsncpy(image_dir, image, _countof(image_dir) - 1);
    image_dir[_countof(image_dir) - 1] = L'\0';
    wchar_t *image_slash = wcsrchr(image_dir, L'\\');
    if (image_slash != NULL)
        *image_slash = L'\0';
    if (!GetTempFileNameW(image_slash != NULL ? image_dir : L".", L"zsd", 0, stage))
    {
        snprintf(error, error_size, "Could not create a temporary Next SD card image.");
        return false;
    }
    bool ok = CopyFileW(exists ? image : boot, stage, FALSE) != 0;
    if (ok)
    {
        /* A read-only boot template must still produce a writable card. */
        SetFileAttributesW(stage, FILE_ATTRIBUTE_NORMAL);
        ok = next_sd_sync_folder(stage, folder, true, &changed, NULL, "0:", error, error_size);
    }
    if (ok)
        ok = MoveFileExW(stage, image, MOVEFILE_WRITE_THROUGH | (exists ? MOVEFILE_REPLACE_EXISTING : 0)) != 0;
    if (!ok)
    {
        DeleteFileW(stage);
        if (error[0] == '\0')
            snprintf(error, error_size, "Could not create or update the Next SD card image. Check permissions and free disk space.");
    }
    return ok;
}
