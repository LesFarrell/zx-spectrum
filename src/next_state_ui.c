/* Included by main.c. Native Next states are private to the Windows user.
   DPAPI authenticates the complete image before the core sees any bytes. */
typedef struct AppStateCard {
    DWORD volume, index_high, index_low;
    FILETIME modified;
    uint64_t writes;
} AppStateCard;

typedef struct AppStateHeader {
    uint64_t format;
    AppStateCard cards[2];
} AppStateHeader;

static bool app_card_identity(const NextSdCard *card, AppStateCard *id)
{
    if (!card->image) return true;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle((HANDLE)_get_osfhandle(_fileno(card->image)), &info))
        return false;
    id->volume = info.dwVolumeSerialNumber;
    id->index_high = info.nFileIndexHigh;
    id->index_low = info.nFileIndexLow;
    id->modified = info.ftLastWriteTime;
    id->writes = card->write_generation;
    return true;
}

static bool app_state_header(const NextMachine *machine, AppStateHeader *header)
{
    memset(header, 0, sizeof(*header));
    header->format = UINT64_C(0x015458454E53585A);
    return app_card_identity(&machine->sd_card, &header->cards[0]) &&
           app_card_identity(&machine->sd_card_2, &header->cards[1]);
}

static bool app_save_next_state(AppState *app, const char *path, char *error, size_t cap)
{
    if (app->tape_recording.active || app->tape.playing || app->next_nexload.active)
    {
        snprintf(error, cap, "Stop the tape or wait for the Next loader to finish before saving.");
        return false;
    }
    const size_t size = sizeof(AppStateHeader) + next_state_size();
    AppStateHeader *header = calloc(1, size);
    DATA_BLOB plain = {(DWORD)size, (BYTE *)header}, protected_data = {0};
    const bool captured = header && app_state_header(&app->next, header) &&
        next_state_capture(&app->next, (NextState *)(header + 1)) &&
        CryptProtectData(&plain, L"ZX Spectrum Next state", NULL, NULL, NULL,
                         CRYPTPROTECT_UI_FORBIDDEN, &protected_data);
    free(header);
    if (!captured)
    {
        snprintf(error, cap, "Could not capture or protect the Next state.");
        return false;
    }
    FileWriteChunk chunks[] = {{"ZXNSTATE", 8}, {protected_data.pbData, protected_data.cbData}};
    const bool ok = file_write_atomic(path, chunks, 2, "Next state", error, cap);
    LocalFree(protected_data.pbData);
    return ok;
}

static bool app_apply_next_state(HWND hwnd, AppState *app, const AppStateHeader *header,
                                 char *error, size_t cap)
{
    const NextState *state = (const NextState *)(header + 1);
    if (header->format != UINT64_C(0x015458454E53585A))
    {
        snprintf(error, cap, "Unsupported Next state version.");
        return false;
    }
    if (app->tape_recording.active)
    {
        snprintf(error, cap, "Finish cassette recording before restoring a state.");
        return false;
    }
    if (app->machine_kind != APP_MACHINE_NEXT && (!app->next.initialized ||
        (next_state_has_sd(state) && !app->next.sd_card.image)) &&
        !app_prepare_next(app, next_state_has_sd(state), error, cap))
        return false;
    AppStateHeader current;
    if (!app_state_header(&app->next, &current))
    {
        snprintf(error, cap, "Cannot identify mounted SD cards.");
        return false;
    }
    bool changed = false;
    for (unsigned i = 0; i < 2; ++i)
    {
        const AppStateCard *a = &header->cards[i], *b = &current.cards[i];
        if (a->volume != b->volume || a->index_high != b->index_high || a->index_low != b->index_low)
        {
            snprintf(error, cap, "SD slot %u differs from the saved state. Mount the original image first.", i + 1);
            return false;
        }
        changed |= CompareFileTime(&a->modified, &b->modified) != 0 || a->writes != b->writes;
    }
    if (changed && MessageBoxA(hwnd,
            "SD contents may have changed. Restoring memory will not undo SD writes. Continue?",
            "Restore Next state", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
    {
        snprintf(error, cap, "Restore cancelled. The current machine is unchanged.");
        return false;
    }
    if (!next_state_restore(&app->next, state))
    {
        snprintf(error, cap, "This state is incompatible with the current emulator or SD configuration.");
        return false;
    }
    app_activate_next(hwnd, app);
    app_debug_machine_changed(app);
    app->emulation_accumulator_ms = 0;
    QueryPerformanceCounter(&app->last_tick);
    return true;
}

static AppStateHeader *app_read_next_state(const char *path, char *error, size_t cap)
{
    const size_t expected = sizeof(AppStateHeader) + next_state_size();
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        snprintf(error, cap, "No Next state found at %s", path);
        return NULL;
    }
    char magic[8];
    DATA_BLOB input = {0}, output = {0};
    const long length = _filelength(_fileno(file));
    bool ok = length > 8 && (size_t)length <= expected + 65536 &&
              fread(magic, 1, 8, file) == 8 && !memcmp(magic, "ZXNSTATE", 8);
    if (ok)
    {
        input.cbData = (DWORD)(length - 8);
        input.pbData = malloc(input.cbData);
        ok = input.pbData && fread(input.pbData, 1, input.cbData, file) == input.cbData;
    }
    fclose(file);
    if (ok)
        ok = CryptUnprotectData(&input, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &output) &&
             output.cbData == expected;
    free(input.pbData);
    AppStateHeader *header = (AppStateHeader *)output.pbData;
    if (ok && header->format == UINT64_C(0x015458454E53585A)) return header;
    snprintf(error, cap, "Invalid Next state or a different Windows profile or emulator version.");
    LocalFree(output.pbData);
    return NULL;
}

static bool app_load_next_state(HWND hwnd, AppState *app, const char *path, char *error, size_t cap)
{
    AppStateHeader *header = app_read_next_state(path, error, cap);
    if (!header) return false;
    bool ok = app_apply_next_state(hwnd, app, header, error, cap);
    LocalFree(header);
    return ok;
}

static bool app_slot_path(unsigned slot, char *path, size_t cap)
{
    char directory[MAX_PATH], name[48];
    if (slot == 10) strcpy_s(name, sizeof(name), "zxspecemu-next-exit.nstate");
    else snprintf(name, sizeof(name), "zxspecemu-next-%02u.nstate", slot + 1);
    return app_settings_path(directory, sizeof(directory)) && app_parent_dir(directory) &&
           app_join_path(path, cap, directory, name);
}

static void app_slot_previews(AppState *app, HMENU menu)
{
    if (GetMenuItemID(menu, 0) != APP_MENU_SLOT) return;
    for (unsigned i = 0; i < 10; ++i)
    {
        char path[MAX_PATH], label[96], error[256];
        WIN32_FILE_ATTRIBUTE_DATA attr;
        SYSTEMTIME time;
        FILETIME local;
        HBITMAP bitmap = NULL;
        snprintf(label, sizeof(label), "Slot %u  (empty)", i + 1);
        if (app_slot_path(i, path, sizeof(path)) &&
            GetFileAttributesExA(path, GetFileExInfoStandard, &attr))
        {
            AppStateHeader *header = app_read_next_state(path, error, sizeof(error));
            snprintf(label, sizeof(label), "Slot %u  (unavailable)", i + 1);
            if (header)
            {
                BITMAPINFO info = {0};
                info.bmiHeader = (BITMAPINFOHEADER){sizeof(BITMAPINFOHEADER), 50, -40, 1, 32, BI_RGB};
                void *pixels = NULL;
                bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
                if (bitmap && !next_state_thumbnail((NextState *)(header + 1), pixels))
                {
                    DeleteObject(bitmap);
                    bitmap = NULL;
                }
                if (FileTimeToLocalFileTime(&attr.ftLastWriteTime, &local) &&
                    FileTimeToSystemTime(&local, &time))
                    snprintf(label, sizeof(label), "Slot %u  %04u-%02u-%02u  %02u:%02u",
                             i+1, time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute);
                LocalFree(header);
            }
        }
        MENUITEMINFOA item = {0};
        item.cbSize = sizeof(item);
        item.fMask = MIIM_BITMAP | MIIM_STRING;
        item.hbmpItem = bitmap;
        item.dwTypeData = label;
        if (SetMenuItemInfoA(menu, i, TRUE, &item))
        {
            if (app->slot_images[i]) DeleteObject(app->slot_images[i]);
            app->slot_images[i] = bitmap;
        }
        else if (bitmap) DeleteObject(bitmap);
    }
}

static void app_quick_state(HWND hwnd, AppState *app, bool save, unsigned slot)
{
    if (slot != 10 && app->machine_kind != APP_MACHINE_NEXT) return;
    char path[MAX_PATH], name[80], error[512];
    if (!app_slot_path(slot, path, sizeof(path)))
    {
        app_show_error("Cannot locate the Next save slot.");
        return;
    }
    if (!(save ? app_save_next_state(app, path, error, sizeof(error))
               : app_load_next_state(hwnd, app, path, error, sizeof(error))))
        app_show_error(error);
    else
    {
        if (slot == 10)
            snprintf(name, sizeof(name), "ZX Spectrum Emulator (Next) - Exit state restored");
        else
            snprintf(name, sizeof(name), "ZX Spectrum Emulator (Next) - %s slot %u",
                     save ? "Saved" : "Loaded", slot + 1);
        SetWindowTextA(hwnd, name);
    }
}
