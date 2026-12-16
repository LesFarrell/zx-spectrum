/* Included by main.c. All inspection runs on the emulation/UI thread. */
typedef struct NextInspector {
    AppState *app;
    HWND window, pages, sprite, details;
    bool hardware, frozen, sampled;
    int page, width, height;
    RECT image;
    POINT pointer;
    bool tracking, pinned;
    int pin_x, pin_y;
    uint8_t indices[128 * 256];
    uint16_t colours[256];
    uint8_t priorities[256];
    uint8_t last[256], baseline[256];
    uint64_t baseline_frame;
    bool baseline_valid;
    DWORD changed[256];
    NextMachine scratch;
    uint32_t pixels[640 * 256];
} NextInspector;

static uint32_t inspector_rgb(unsigned c)
{
    return 0xff000000u | ((((c >> 6) & 7) * 255 / 7) << 16) |
           ((((c >> 3) & 7) * 255 / 7) << 8) | ((c & 7) * 255 / 7);
}

static void inspector_graphics(NextInspector *v, const NextMachine *m, char *text, size_t cap)
{
    int page = v->page;
    int index = (int)SendMessageA(v->sprite, CB_GETCURSEL, 0, 0);
    const NextSpriteAttr *a = &m->sprites.attrs[index < 0 ? 0 : index];
    const uint8_t *r = m->nextregs;
    if (page <= 4)
    {
        const NextMachine *source = m;
        if (page)
        {
            NextMachine *s = &v->scratch;
            *s = *m;
            s->framebuffer = v->pixels;
            s->nextregs[0x68] = (r[0x68] & 0x7e) | (page == 1 ? 0 : 128);
            s->layer2_control = (m->layer2_control & ~2) | (page == 2 ? 2 : 0);
            s->nextregs[0x6b] = (r[0x6b] & 127) | (page == 3 ? 128 : 0);
            s->sprites.enabled = page == 4;
            s->nextregs[0x15] = (r[0x15] & 0x80) | (page == 4);
            next_machine_render_frame(s);
            source = s;
        }
        v->width = source->framebuffer_width;
        v->height = 256;
        if (!page)
            memcpy(v->pixels, source->framebuffer, v->width * 256 * sizeof(uint32_t));
    }
    else if (page <= 6)
    {
        bool packed = page == 6;
        v->width = 128;
        v->height = packed ? 256 : 128;
        const uint16_t *palette = m->hw_palette[(r[0x43] & 8) ? 6 : 2];
        for (int y = 0; y < v->height; ++y)
            for (int x = 0; x < 128; ++x)
            {
                int tile = y / 16 * 8 + x / 16;
                int pixel = (y % 16) * 16 + x % 16;
                int address = (tile & 63) * 256 +
                    (packed ? (tile / 64) * 128 + pixel / 2 : pixel);
                unsigned colour = m->sprites.pattern[address];
                if (packed) colour = (colour >> ((x & 1) ? 0 : 4)) & 15;
                unsigned index8 = (colour + a->palette * 16) & 255;
                v->indices[y * 128 + x] = (uint8_t)index8;
                v->pixels[y * 128 + x] = inspector_rgb(palette[index8]);
            }
    }
    else
    {
        v->width = v->height = 16;
        memcpy(v->colours, m->hw_palette[page - 7], sizeof(v->colours));
        memcpy(v->priorities, m->hw_palette_priority[page - 7], sizeof(v->priorities));
        for (int i = 0; i < 256; ++i)
            v->pixels[i] = inspector_rgb(m->hw_palette[page - 7][i]);
    }
    snprintf(text, cap,
        "%dx%d   ULA %s   Layer 2 %s (bank %u)   Tilemap %02X   Priority %02X\r\n"
        "Sprite %d   X %d  Y %d  Pattern %u  Palette %u  Visible %d  Mirror %d/%d  Rotate %d\r\n"
        "Extended %d  Attr4 %02X   Collision %d   Line overflow %d   Transparency %02X",
        v->width, v->height, (r[0x68] & 128) ? "off" : "on",
        (m->layer2_control & 2) ? "on" : "off", r[0x12], r[0x6b], r[0x15],
        index, a->x, a->y, a->pattern, a->palette, a->visible, a->x_mirror, a->y_mirror,
        a->rotate, a->extended, a->byte4, m->sprites.collided, m->sprites.overtime, r[0x4b]);
}

static void inspector_export(NextInspector *v)
{
    if (!v->width) return;
    char path[MAX_PATH] = "next.bmp", error[256];
    OPENFILENAMEA ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = v->window;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = "bmp";
    ofn.lpstrFilter = "Bitmap (*.bmp)\0*.bmp\0";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    bool frozen = v->frozen;
    v->frozen = true;
    if (GetSaveFileNameA(&ofn))
    {
        DWORD bytes = v->width * v->height * 4;
        BITMAPINFOHEADER info = {sizeof(info), v->width, -v->height, 1, 32, BI_RGB, bytes};
        BITMAPFILEHEADER file = {0};
        file.bfType = 0x4d42;
        file.bfOffBits = sizeof(file) + sizeof(info);
        file.bfSize = file.bfOffBits + bytes;
        FileWriteChunk chunks[] = {{&file, sizeof(file)}, {&info, sizeof(info)}, {v->pixels, bytes}};
        if (!file_write_atomic(path, chunks, 3, "Next bitmap", error, sizeof(error)))
            app_show_error(error);
    }
    v->frozen = frozen;
}

static void inspector_set_baseline(NextInspector *v, const NextMachine *m)
{
    for (int i = 0; i < 256; ++i)
        v->baseline[i] = next_machine_read_nextreg(m, (uint8_t)i);
    v->baseline_frame = m->frame_count;
    v->baseline_valid = true;
}

static void inspector_hardware(NextInspector *v, NextMachine *m, char *text, size_t cap)
{
    size_t n = 0;
#define REPORT(...) do { if (n < cap) n += snprintf(text + n, cap - n, __VA_ARGS__); } while (0)
    REPORT("Frame %llu   T-state %u   CPU x%u   Raster %u x %u\r\n\r\n",
           (unsigned long long)m->frame_count, m->frame_tstate, m->cpu_speed_multiplier,
           m->raster_dots, m->raster_lines);
    if (v->page == 0)
    {
        const z80_t *c = &m->cpu;
        REPORT("PC %04X  SP %04X  AF %04X  BC %04X  DE %04X  HL %04X  IX %04X  IY %04X\r\n",
               c->pc, c->sp, c->af, c->bc, c->de, c->hl, c->ix, c->iy);
        REPORT("IM %d  IFF %d/%d  Line IRQ %d  CTC pending %02X  UART pending %02X\r\n\r\n",
               c->im, c->iff1, c->iff2, m->line_int_pending, m->ctc_pending, m->uart_int_pending);
        REPORT("MMU    CPU range    8K page (before overlays)\r\n");
        for (int i = 0; i < 8; ++i)
            REPORT(" $%02X   %04X-%04X    %02X\r\n", 80+i, i*8192, i*8192+8191, m->mmu[i]);
        REPORT("\r\nSD select %02X   Slot 1 %s   Slot 2 %s\r\n", m->sd_chip_select,
               m->sd_card.image ? "mounted" : "empty", m->sd_card_2.image ? "mounted" : "empty");
        REPORT("SD writes   %llu / %llu\r\n", (unsigned long long)m->sd_card.write_generation,
               (unsigned long long)m->sd_card_2.write_generation);
    }
    else if (v->page == 1)
    {
        DWORD now = GetTickCount();
        REPORT("NextReg values    * changed within one second\r\n\r\n    ");
        for (int i = 0; i < 16; ++i) REPORT("  %X ", i);
        for (int i = 0; i < 256; ++i)
        {
            uint8_t value = next_machine_read_nextreg(m, (uint8_t)i);
            if (!(i % 16)) REPORT("\r\n%02X  ", i);
            if (v->sampled && value != v->last[i]) v->changed[i] = now;
            v->last[i] = value;
            REPORT("%c%02X ", v->changed[i] && now - v->changed[i] < 1000 ? '*' : ' ', value);
        }
        v->sampled = true;
    }
    else if (v->page == 4)
    {
        REPORT("NextReg differences from frame %llu\r\n\r\n",
               (unsigned long long)v->baseline_frame);
        int count = 0;
        for (int i = 0; i < 256; ++i)
        {
            uint8_t value = next_machine_read_nextreg(m, (uint8_t)i);
            if (value != v->baseline[i])
            {
                REPORT("$%02X   %02X -> %02X    Changed bits %02X\r\n",
                       i, v->baseline[i], value, value ^ v->baseline[i]);
                ++count;
            }
        }
        if (!count) REPORT("No differences.");
    }
    else if (v->page == 2)
    {
        const NextDma *d = &m->dma;
        const NextCopper *c = &m->copper_state;
        REPORT("DMA  %s  %s   Mode %u   Remaining %u   Counter %u\r\n",
               d->z80_mode ? "Z80" : "Next", d->a_to_b ? "A -> B" : "B -> A",
               d->mode, d->remaining, d->counter);
        REPORT("A %06X (%s)   B %06X (%s)   Length %u   Wedged %d\r\n\r\n",
               d->cur_a, d->a_is_io ? "IO" : "RAM", d->cur_b, d->b_is_io ? "IO" : "RAM",
               d->block_len, d->wedged);
        REPORT("Copper   Mode %u   PC %03X   Write %03X   Stopped %d\r\n\r\n",
               c->mode, c->pc, c->write_ptr, c->stopped);
        for (int i = -4; i < 12; ++i)
        {
            int pc = (c->pc + i + NEXT_COPPER_MAX_INSTRUCTIONS) % NEXT_COPPER_MAX_INSTRUCTIONS;
            unsigned word = c->program[pc];
            REPORT("%c %03X  %04X   ", i ? ' ' : '>', pc, word);
            if (word & 0x8000) REPORT("WAIT  Y %u  X %u\r\n", word & 511, (word >> 9) & 63);
            else if (word) REPORT("MOVE  $%02X, $%02X\r\n", word >> 8, word & 255);
            else REPORT("NOP\r\n");
        }
    }
    else
    {
        NextUartInfo u = {0};
        next_wifi_inspect(m->wifi, &u);
        for (int i = 0; i < 3; ++i)
        {
            REPORT("AY %d   ", i);
            for (int j = 0; j < 16; ++j) REPORT("%02X ", m->ay[i].reg[j]);
            REPORT("\r\n");
        }
        REPORT("DAC    %02X %02X %02X %02X\r\n\r\n", m->dac[0], m->dac[1], m->dac[2], m->dac[3]);
        for (int i = 0; i < 4; ++i)
            REPORT("CTC %d  Control %02X   Count %3u   Constant %3u   Running %d\r\n",
                   i, m->ctc[i].control, m->ctc[i].count, m->ctc[i].constant, m->ctc[i].running);
        for (int i = 0; i < 2; ++i)
            REPORT("\r\n%s   Divisor %u   Frame %02X   RX %u   TX %u\r\n",
                   i ? "Pi " : "ESP", u.config.divisor[i], u.config.frame[i], u.rx[i], u.tx[i]);
        REPORT("\r\nESP network %d   Reset %d   Bootloader %d\r\nPi routed %d   Listening %d   Connected %d\r\n",
               u.network, u.esp_reset, u.bootloader, u.routed, u.listening, u.connected);
        REPORT("Pi GPIO inputs %08X   Driven %08X\r\n", m->pi_gpio_inputs, m->pi_gpio_driven);
    }
#undef REPORT
}

static void inspector_refresh(NextInspector *v)
{
    char text[12288] = "Select Spectrum Next to inspect this machine.";
    NextMachine *m = &v->app->next;
    if (v->app->machine_kind != APP_MACHINE_NEXT)
    {
        v->width = 0;
        v->baseline_valid = false;
        v->sampled = false;
    }
    else if (v->hardware)
    {
        if (!v->baseline_valid) inspector_set_baseline(v, m);
        inspector_hardware(v, m, text, sizeof(text));
    }
    else inspector_graphics(v, m, text, sizeof(text));
    int line = (int)SendMessageA(v->details, EM_GETFIRSTVISIBLELINE, 0, 0);
    SetWindowTextA(v->details, text);
    SendMessageA(v->details, EM_LINESCROLL, 0, line);
    if (!v->hardware) InvalidateRect(v->window, NULL, FALSE);
}

static void inspector_pixel(NextInspector *v)
{
    char title[160] = "Next Graphics Inspector";
    RECT r = v->image;
    if (v->pinned && (v->pin_x >= v->width || v->pin_y >= v->height)) v->pinned = false;
    if (v->width && (v->pinned || (v->tracking && PtInRect(&r, v->pointer))))
    {
        int x = v->pinned ? v->pin_x : (v->pointer.x - r.left) * v->width / (r.right - r.left);
        int y = v->pinned ? v->pin_y : (v->pointer.y - r.top) * v->height / (r.bottom - r.top);
        int pos = y * v->width + x;
        unsigned rgb = v->pixels[pos] & 0xffffff;
        if (v->page >= 7)
            snprintf(title, sizeof(title), "Palette %d   Index $%02X   RGB333 $%03X   #%06X   Priority %u",
                     v->page - 7, pos, v->colours[pos], rgb, v->priorities[pos]);
        else if (v->page >= 5)
            snprintf(title, sizeof(title), "Pattern %d   X %d  Y %d   Palette index $%02X   #%06X",
                     (y / 16) * 8 + x / 16, x % 16, y % 16, v->indices[pos], rgb);
        else
            snprintf(title, sizeof(title), "Next Graphics Inspector   X %d  Y %d   #%06X", x, y, rgb);
    }
    if (v->pinned) strcat_s(title, sizeof(title), "   [pinned]");
    char previous[160];
    GetWindowTextA(v->window, previous, sizeof(previous));
    if (strcmp(previous, title)) SetWindowTextA(v->window, title);
}

static void inspector_paint(NextInspector *v)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(v->window, &ps);
    RECT rect;
    GetClientRect(v->window, &rect);
    int w = rect.right - 16, h = rect.bottom - 118;
    if (v->width && w > 0 && h > 0)
    {
        BITMAPINFO info = {0};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = v->width;
        info.bmiHeader.biHeight = -v->height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        if (w * v->height > h * v->width) w = h * v->width / v->height;
        else h = w * v->height / v->width;
        int left = (rect.right-w)/2, top = 42+(rect.bottom-118-h)/2;
        SetRect(&v->image, left, top, left+w, top+h);
        StretchDIBits(dc, left, top, w, h,
                      0, 0, v->width, v->height, v->pixels, &info, DIB_RGB_COLORS, SRCCOPY);
        ExcludeClipRect(dc, left, top, left + w, top + h);
    }
    FillRect(dc, &rect, GetSysColorBrush(COLOR_BTNFACE));
    EndPaint(v->window, &ps);
    if (!v->hardware) inspector_pixel(v);
}

static HWND inspector_control(HWND parent, const char *type, const char *title, DWORD style,
                              int x, int w, int h, int id)
{
    HWND child = CreateWindowExA(0, type, title, WS_VISIBLE | WS_CHILD | WS_TABSTOP | style,
        x, 8, w, h, parent, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
    SendMessageA(child, WM_SETFONT, (WPARAM)GetStockObject(id == 5 ? ANSI_FIXED_FONT : DEFAULT_GUI_FONT), 0);
    return child;
}

static LRESULT CALLBACK inspector_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    NextInspector *v = (NextInspector *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
    if (msg == WM_CREATE)
    {
        static const char *graphics[] = {"Live frame", "ULA / LoRes", "Layer 2", "Tilemap", "Sprites",
            "Patterns (8 bpp)", "Patterns (4 bpp)", "ULA palette", "Layer 2 palette",
            "Sprite palette", "Tile palette", "ULA palette 2", "Layer 2 palette 2",
            "Sprite palette 2", "Tile palette 2"};
        static const char *hardware[] = {"CPU, MMU and SD", "Next registers", "DMA and Copper",
                                        "Sound, CTC and UARTs", "NextReg differences"};
        v = ((CREATESTRUCTA *)lp)->lpCreateParams;
        v->window = hwnd;
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)v);
        DWORD combo = CBS_DROPDOWNLIST | WS_VSCROLL;
        v->pages = inspector_control(hwnd, "COMBOBOX", "", combo, 8, 180, 360, 1);
        size_t count = v->hardware ? ARRAYSIZE(hardware) : ARRAYSIZE(graphics);
        for (size_t i = 0; i < count; ++i)
            SendMessageA(v->pages, CB_ADDSTRING, 0, (LPARAM)(v->hardware ? hardware[i] : graphics[i]));
        SendMessageA(v->pages, CB_SETCURSEL, 0, 0);
        inspector_control(hwnd, "BUTTON", "Freeze", BS_AUTOCHECKBOX | BS_PUSHLIKE, 196, 75, 24, 2);
        if (!v->hardware)
        {
            v->sprite = inspector_control(hwnd, "COMBOBOX", "", combo, 280, 110, 340, 3);
            for (int i = 0; i < 128; ++i)
            {
                char name[32];
                snprintf(name, sizeof(name), "Sprite %d", i);
                SendMessageA(v->sprite, CB_ADDSTRING, 0, (LPARAM)name);
            }
            SendMessageA(v->sprite, CB_SETCURSEL, 0, 0);
            inspector_control(hwnd, "BUTTON", "Export BMP...", 0, 398, 105, 24, 4);
        }
        else
            inspector_control(hwnd, "BUTTON", "Set register baseline", 0, 280, 156, 24, 6);
        v->details = inspector_control(hwnd, "EDIT", "", ES_MULTILINE | ES_READONLY |
            WS_VSCROLL | WS_HSCROLL, 8, 500, 60, 5);
        inspector_refresh(v);
        SetTimer(hwnd, 1, 200, NULL);
        return 0;
    }
    if (!v) return DefWindowProcA(hwnd, msg, wp, lp);
    switch (msg)
    {
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize = (POINT){540, 300};
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)
        {
            int y = v->hardware ? 42 : HIWORD(lp) - 72;
            MoveWindow(v->details, 8, y, LOWORD(lp)-16, HIWORD(lp)-y-6, TRUE);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == 6 && HIWORD(wp) == BN_CLICKED && v->hardware &&
            !v->frozen && v->app->machine_kind == APP_MACHINE_NEXT)
        {
            inspector_set_baseline(v, &v->app->next);
            inspector_refresh(v);
        }
        else if (LOWORD(wp) == 4 && HIWORD(wp) == BN_CLICKED) inspector_export(v);
        else if (LOWORD(wp) == 2 && HIWORD(wp) == BN_CLICKED)
        {
            v->frozen = IsDlgButtonChecked(hwnd, 2) == BST_CHECKED;
            EnableWindow(v->pages, !v->frozen);
            if (v->hardware) EnableWindow(GetDlgItem(hwnd, 6), !v->frozen);
            if (v->sprite) EnableWindow(v->sprite, !v->frozen);
            if (!v->frozen) inspector_refresh(v);
        }
        else if ((LOWORD(wp) == 1 || LOWORD(wp) == 3) && HIWORD(wp) == CBN_SELCHANGE)
        {
            v->page = (int)SendMessageA(v->pages, CB_GETCURSEL, 0, 0);
            if (v->page < 0) v->page = 0;
            v->sampled = false;
            v->pinned = false;
            inspector_refresh(v);
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (!v->hardware && v->width)
        {
            POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
            RECT r = v->image;
            if (PtInRect(&r, p))
            {
                int x = (p.x - r.left) * v->width / (r.right - r.left);
                int y = (p.y - r.top) * v->height / (r.bottom - r.top);
                v->pinned = !v->pinned || x != v->pin_x || y != v->pin_y;
                v->pin_x = x;
                v->pin_y = y;
                inspector_pixel(v);
            }
        }
        return 0;
    case WM_MOUSEMOVE:
        if (!v->hardware)
        {
            if (!v->tracking)
            {
                TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, hwnd, 0};
                v->tracking = TrackMouseEvent(&track) != FALSE;
            }
            v->pointer = (POINT){(short)LOWORD(lp), (short)HIWORD(lp)};
            inspector_pixel(v);
        }
        return 0;
    case WM_MOUSELEAVE:
        v->tracking = false;
        if (!v->hardware) inspector_pixel(v);
        return 0;
    case WM_TIMER:
        if (!v->frozen && !IsIconic(hwnd)) inspector_refresh(v);
        return 0;
    case WM_PAINT:
        inspector_paint(v);
        return 0;
    case WM_NCDESTROY:
        v->app->inspectors[v->hardware] = NULL;
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, 0);
        free(v);
        break;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void app_open_inspector(AppState *app, bool hardware)
{
    if (app->machine_kind != APP_MACHINE_NEXT) return;
    HWND window = app->inspectors[hardware];
    if (!window)
    {
        WNDCLASSA wc = {0};
        wc.hInstance = GetModuleHandle(NULL);
        wc.lpfnWndProc = inspector_proc;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = "ZXNextInspector";
        RegisterClassA(&wc);
        NextInspector *v = calloc(1, sizeof(*v));
        if (!v) return;
        v->app = app;
        v->hardware = hardware;
        window = CreateWindowExA(hardware ? 0 : WS_EX_COMPOSITED, wc.lpszClassName,
            hardware ? "Next Hardware Inspector" : "Next Graphics Inspector",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
            780, 600, app->main_hwnd, NULL, wc.hInstance, v);
        if (!window)
        {
            free(v);
            app_show_error("Could not open Next inspector.");
            return;
        }
        app->inspectors[hardware] = window;
    }
    ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
}
