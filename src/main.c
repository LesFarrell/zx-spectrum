#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <io.h>
#pragma comment(lib, "crypt32.lib")
#include <commdlg.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <xinput.h>

#include <stdbool.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <limits.h>
#include <errno.h>

#include "spectrum.h"
#include "next_machine.h"
#include "next_sd_folder.h"
#include "file_util.h"
#include "tape.h"
#include "disk.h"
#include "microdrive.h"
#include "zip.h"
#include <Scintilla.h>

typedef struct KeyMap
{
    UINT vk;
    int code;
} KeyMap;

typedef struct AppState AppState;
typedef struct RomSet RomSet;
typedef struct RomSelection RomSelection;
typedef struct AssemblerBinaryOutput AssemblerBinaryOutput;

/* Shared because both the debugger and assembler host Scintilla controls. */
static HMODULE app_scintilla_module;

enum
{
    ZX_KEY_CAPS_SHIFT = 1,
    ZX_KEY_SYMBOL_SHIFT = 2,
    APP_AUTOTYPE_CAPACITY = 4096,
    APP_AUTOTYPE_HOLD_FRAMES = 10,
    APP_AUTOTYPE_COOLDOWN_FRAMES = 6,
    APP_AUTOTYPE_BOOT_DELAY_FRAMES = 150,
    APP_AUDIO_SAMPLE_RATE = 44100,
    APP_AUDIO_CALLBACK_SAMPLES = 128,
    APP_AUDIO_BUFFER_SAMPLES = 1024,
    APP_AUDIO_BUFFER_COUNT = 4,
    APP_AUDIO_RING_SAMPLES = 16384,
    APP_TAPE_WARP_MAX_FRAMES = 256,
    APP_TAPE_WARP_BUDGET_MS = 30,
    /* Host time one timing slice may spend emulating before the UI gets a
       turn. */
    APP_FRAME_SLICE_BUDGET_MS = 40,
    APP_TAPE_LOADER_ACTIVE_READS = 32,
    APP_TAPE_LOADER_IDLE_FRAMES = 250,
    APP_RECENT_MEDIA_COUNT = 8,
    APP_REWIND_CAPTURE_FRAMES = 25,
    APP_REWIND_MAX_FRAMES = 100,
    APP_REWIND_SLOT_COUNT = APP_REWIND_MAX_FRAMES / APP_REWIND_CAPTURE_FRAMES + 1,
    APP_MEDIA_FILE_MAX_SIZE = 128 * 1024 * 1024,
    APP_MENU_FILE_OPEN_SNAPSHOT = 1001,
    APP_MENU_FILE_RESET = 1002,
    APP_MENU_FILE_EXIT = 1003,
    APP_MENU_FILE_PLAY_TAPE = 1004,
    APP_MENU_FILE_STOP_TAPE = 1005,
    APP_MENU_FILE_AUTOLOAD_TAPES = 1006,
    APP_MENU_FILE_SAVE_SCREEN = 1007,
    APP_MENU_FILE_FAST_TAPE_LOADING = 1008,
    APP_MENU_FILE_SAVE_SNAPSHOT = 1009,
    APP_MENU_FILE_SAVE_PROGRAM_TAPE = 1012,
    APP_MENU_FILE_SAVE_RAM_TAPE = 1013,
    APP_MENU_DISK_EJECT = 1010,
    APP_MENU_DISK_SAVE = 1011,
    APP_MENU_DISK2_OPEN = 1014,
    APP_MENU_DISK2_EJECT = 1015,
    APP_MENU_DISK2_SAVE = 1016,
    APP_MENU_NEXT_SD_OPEN = 1017,
    APP_MENU_DISK_NEW = 1018,
    APP_MENU_TAPE_RECORD = 1019,
    APP_MENU_IF1_SERIAL_INPUT = 1020,
    APP_MENU_IF1_SERIAL_OUTPUT = 1021,
    APP_MENU_IF1_SERIAL_CLEAR = 1022,
    APP_MENU_DISK_OPEN = 1024,
    APP_MENU_TAPE_OPEN = 1025,
    APP_MENU_NEXT_SD2_OPEN = 1026,
    APP_MENU_NEXT_SD2_EJECT = 1027,
    APP_MENU_DISK_MGT_PLUSD = 1028,
    APP_MENU_DISK_MGT_DISCIPLE = 1029,
    APP_MENU_IF1_BAUD_BASE = 1030,
    APP_MENU_SOUND_MUTE = 1101,
    APP_MENU_SOUND_FULLER_AY = 1102,
    APP_MENU_SOUND_SPECDRUM = 1103,
    APP_MENU_SOUND_COVOX = 1104,
    APP_MENU_SOUND_USPEECH = 1105,
    APP_MENU_TOOLS_ASSEMBLER = 1301,
    APP_MENU_TOOLS_DEBUGGER = 1302,
    APP_MENU_TOOLS_POKE = 1303,
    APP_MENU_HELP_CONTENTS = 1304,
    APP_MENU_GRAPHICS = 1305,
    APP_MENU_HARDWARE = 1306,
    APP_MENU_QUICK_SAVE = 1307,
    APP_MENU_QUICK_LOAD = 1308,
    APP_MENU_SLOT = 1310,
    APP_MENU_NEXT_AUTOSAVE = 1320,
    APP_MENU_NEXT_RESUME = 1321,
    APP_MENU_MACHINE_48K = 1201,
    APP_MENU_MACHINE_128K = 1202,
    APP_MENU_MACHINE_PLUS3 = 1203,
    APP_MENU_MACHINE_PLUS2 = 1204,
    APP_MENU_MACHINE_PLUS2A = 1205,
    APP_MENU_MACHINE_NEXT = 1206,
    APP_MENU_MACHINE_PENTAGON = 1207,
    APP_MENU_MACHINE_PAUSE = 1210,
    APP_MENU_MACHINE_SPEED_1X = 1211,
    APP_MENU_MACHINE_SPEED_2X = 1213,
    APP_MENU_MACHINE_SPEED_4X = 1214,
    APP_MENU_MACHINE_SPEED_8X = 1215,
    APP_MENU_MACHINE_MULTIFACE = 1216,
    APP_MENU_MACHINE_MULTIFACE_NMI = 1217,
    APP_MENU_MACHINE_HOST_NETWORKING = 1218,
    APP_MENU_MACHINE_REWIND = 1219,
    APP_MENU_MACHINE_NEXT_NMI = 1220,
    APP_MENU_MACHINE_NEXT_DRIVE = 1221,
    APP_MENU_MACHINE_NEXT_PI_UART = 1222,
    APP_MENU_MACHINE_CUSTOM_ROM = 1223,
    APP_MENU_VIEW_FULLSCREEN = 1250,
    APP_MENU_VIEW_INTEGER_SCALING = 1251,
    APP_MENU_VIEW_SCANLINES = 1252,
    APP_MENU_MICRODRIVE_INSERT_BASE = 1400,
    APP_MENU_MICRODRIVE_EJECT_BASE = 1420,
    APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE = 1440,
    APP_MENU_MICRODRIVE_NEW_BASE = 1460,
    APP_MENU_MICRODRIVE_SAVE_BASE = 1480,
    APP_MENU_INPUT_JOYSTICK_NONE = 1500,
    APP_MENU_INPUT_JOYSTICK_CURSOR = 1501,
    APP_MENU_INPUT_JOYSTICK_WASD = 1502,
    APP_MENU_INPUT_JOYSTICK_QAOP = 1503,
    APP_MENU_INPUT_PROTOCOL_KEMPSTON = 1504,
    APP_MENU_INPUT_PROTOCOL_SINCLAIR_1 = 1505,
    APP_MENU_INPUT_PROTOCOL_SINCLAIR_2 = 1506,
    APP_MENU_INPUT_PROTOCOL_CURSOR = 1507,
    APP_MENU_INPUT_KEMPSTON_MOUSE = 1508,
    APP_MENU_INPUT_PROTOCOL_FULLER = 1509,
    APP_MENU_INPUT_AMX_MOUSE = 1510,
    APP_MENU_RECENT_MEDIA_BASE = 1520,
    APP_MENU_RECENT_MEDIA_CLEAR = 1530,
    APP_CTRL_DEBUG_TEXT = 2001,
    APP_CTRL_DEBUG_PAUSE = 2002,
    APP_CTRL_DEBUG_STEP = 2003,
    APP_CTRL_DEBUG_STEP_OVER = 2004,
    APP_CTRL_DEBUG_REFRESH = 2005,
    APP_CTRL_DEBUG_ADDRESS = 2006,
    APP_CTRL_DEBUG_GO = 2007,
    APP_CTRL_DEBUG_SYNC = 2008,
    APP_CTRL_DEBUG_BREAKPOINT_TOGGLE = 2009,
    APP_CTRL_DEBUG_RUN_AT = 2010,
    APP_CTRL_DEBUG_RUN_TO = 2011,
    APP_CTRL_DEBUG_WATCHPOINT_TOGGLE = 2012,
    APP_CTRL_DEBUG_REMOVE_SELECTED = 2013,
    APP_CTRL_DEBUG_POINTS_LIST = 2014,
    APP_CTRL_DEBUG_VIEW_PC = 2015,
    APP_CTRL_DEBUG_VIEW_SP = 2016,
    APP_CTRL_DEBUG_PAGE_UP = 2017,
    APP_CTRL_DEBUG_PAGE_DOWN = 2018,
    APP_CTRL_DEBUG_REGISTERS = 2019,
    APP_CTRL_DEBUG_MEMORY = 2020,
    APP_CTRL_DEBUG_DISASSEMBLY_GROUP = 2021,
    APP_CTRL_DEBUG_REGISTERS_GROUP = 2022,
    APP_CTRL_DEBUG_MEMORY_GROUP = 2023,
    APP_CTRL_DEBUG_POINTS_GROUP = 2024,
    APP_CTRL_DEBUG_STACK = 2025,
    APP_CTRL_DEBUG_STACK_GROUP = 2026,
    APP_CTRL_DEBUG_STEP_OUT = 2040,
    APP_CTRL_DEBUG_COMMAND = 2041,
    APP_CTRL_DEBUG_COMMAND_RUN = 2042,
    APP_CTRL_DEBUG_PREV_BP = 2043,
    APP_CTRL_DEBUG_NEXT_BP = 2044,
    APP_CTRL_DEBUG_RUN_CURSOR = 2045,
    APP_CTRL_DEBUG_OPT_STEP_OVER_LOOPS = 2046,
    APP_CTRL_DEBUG_OPT_STEP_OUT_RETURN = 2047,
    APP_CTRL_DEBUG_OPT_INVALID_CONDITION = 2048,
    APP_CTRL_DEBUG_FLAGS = 2050,
    APP_CTRL_DEBUG_FLAG_FIRST = 2051,
    APP_CTRL_ASM_SOURCE = 2102,
    APP_CTRL_ASM_APPLY = 2103,
    APP_CTRL_ASM_STATUS = 2104,
    APP_CTRL_ASM_HELP = 2105,
    APP_CTRL_ASM_LOAD = 2106,
    APP_CTRL_ASM_SAVE = 2107,
    APP_CTRL_POKE_ADDRESS = 2110,
    APP_CTRL_POKE_VALUES = 2111,
    APP_CTRL_POKE_APPLY = 2112,
    APP_CTRL_POKE_STATUS = 2113,
    APP_CTRL_POKE_ADDRESS_LABEL = 2114,
    APP_CTRL_POKE_VALUES_LABEL = 2115,
    APP_MENU_ASM_FILE_NEW = 2200,
    APP_MENU_ASM_FILE_LOAD = 2201,
    APP_MENU_ASM_FILE_RELOAD = 2202,
    APP_MENU_ASM_FILE_SAVE = 2203,
    APP_MENU_ASM_FILE_SAVE_AS = 2204,
    APP_MENU_ASM_FILE_EXPORT_TAP = 2205,
    APP_MENU_ASM_EDIT_UNDO = 2210,
    APP_MENU_ASM_EDIT_CUT = 2211,
    APP_MENU_ASM_EDIT_COPY = 2212,
    APP_MENU_ASM_EDIT_PASTE = 2213,
    APP_MENU_ASM_EDIT_DELETE = 2214,
    APP_MENU_ASM_EDIT_SELECT_ALL = 2215,
    APP_MENU_ASM_EDIT_FONT = 2216,
    APP_MENU_ASM_EDIT_FORMAT = 2217,
    APP_MENU_ASM_EDIT_UPPERCASE = 2218,
    APP_MENU_ASM_EDIT_FIND = 2219,
    APP_MENU_ASM_EDIT_REPLACE = 2220,
    APP_MENU_ASM_BUILD_ASSEMBLE = 2221,
    APP_MENU_ASM_BUILD_ASSEMBLE_RUN = 2222,
    APP_MENU_ASM_BUILD_ASSEMBLE_DEBUG = 2223,
    APP_MENU_ASM_HELP_SHOW = 2231,
    APP_MENU_DEBUG_HELP_SHOW = 2241,
    APP_TIMER_MODAL_LOOP = 3001,
    APP_TIMER_ASM_FILE_WATCH = 3002,
    APP_DIALOG_DEBUGGER = 4001,
    APP_DIALOG_ASSEMBLER = 4002,
    APP_DIALOG_POKE = 4003,
    APP_MSG_TAPE_LOAD_COMPLETE = WM_APP + 1,
    APP_MSG_SNAPSHOT_LOAD_COMPLETE = WM_APP + 2,
    APP_MSG_TZX_SELECT_REQUEST = WM_APP + 3
};

typedef enum AppMachineKind
{
    APP_MACHINE_CLASSIC = 0,
    APP_MACHINE_NEXT
} AppMachineKind;

typedef struct AudioBuffer
{
    WAVEHDR header;
    int16_t samples[APP_AUDIO_BUFFER_SAMPLES * 2];
} AudioBuffer;

typedef struct AudioState
{
    HWAVEOUT device;
    AudioBuffer buffers[APP_AUDIO_BUFFER_COUNT];
    /* Interleaved stereo; ring positions and counts are in frames. */
    int16_t ring[APP_AUDIO_RING_SAMPLES * 2];
    size_t ring_read;
    size_t ring_write;
    size_t ring_count;
    float decimation_fraction;
    float decimation_left;
    float decimation_right;
    int decimation_count;
    float drift_drop_accum;
    ULONGLONG next_open_retry_tick;
    bool enabled;
    bool muted;
} AudioState;

typedef DWORD(WINAPI *AppXInputGetStateFn)(DWORD user_index, XINPUT_STATE *state);

typedef struct AutoTypeState
{
    char buffer[APP_AUTOTYPE_CAPACITY];
    size_t length;
    size_t position;
    int cooldown_frames;
    int hold_frames;
    int active_key_code;
} AutoTypeState;

typedef struct NextNexLoadState
{
    char commands[2][MAX_PATH + 32];
    uint8_t *snx_data;
    size_t snx_size;
    int command_count;
    int command_index;
    size_t position;
    int active_key_code;
    int stage;
    int wait_frames;
    int key_retries;
    size_t echo_length_before;
    bool active;
} NextNexLoadState;

typedef struct AppTapeLoadJob
{
    HWND hwnd;
    char path[ZIP_ENTRY_NAME_CAPACITY];
    char source_path[MAX_PATH];
    uint8_t *data;
    size_t data_size;
    uint32_t tick_hz;
    TapePlayer tape;
    char error[256];
    bool assume_128k;
    bool ok;
} AppTapeLoadJob;

typedef struct AppTzxSelectRequest
{
    const char *const *descriptions;
    size_t count;
    int selection;
} AppTzxSelectRequest;

typedef enum AppSnapshotFormat
{
    APP_SNAPSHOT_FORMAT_Z80,
    APP_SNAPSHOT_FORMAT_SNA,
    APP_SNAPSHOT_FORMAT_SZX
} AppSnapshotFormat;

typedef struct AppSnapshotLoadJob
{
    HWND hwnd;
    char path[ZIP_ENTRY_NAME_CAPACITY];
    char source_path[MAX_PATH];
    uint8_t *data;
    size_t size;
    SpectrumModel model;
    char error[256];
    AppSnapshotFormat format;
    bool ok;
} AppSnapshotLoadJob;

struct RomSet
{
    char rom_a[MAX_PATH];
    char rom_b[MAX_PATH];
    bool has_rom_a;
    bool has_rom_b;
};

typedef struct ControllerState
{
    HMODULE xinput_module;
    AppXInputGetStateFn xinput_get_state;
    DWORD active_user_index;
    uint8_t joystick_mask;
    uint16_t next_joystick_mask[2];
    uint8_t keyboard_joystick_mask;
    bool available;
    bool connected;
} ControllerState;

typedef enum KeyboardJoystickPreset
{
    APP_KEYBOARD_JOYSTICK_NONE = 0,
    APP_KEYBOARD_JOYSTICK_CURSOR,
    APP_KEYBOARD_JOYSTICK_WASD,
    APP_KEYBOARD_JOYSTICK_QAOP
} KeyboardJoystickPreset;

typedef struct RewindState
{
    zx_t *snapshots;
    NextState *next_states[APP_REWIND_SLOT_COUNT];
    uint64_t writes[2];
    bool is_next;
    uint32_t versions[APP_REWIND_SLOT_COUNT];
    SpectrumModel models[APP_REWIND_SLOT_COUNT];
    size_t next;
    size_t count;
    unsigned frames_until_capture;
} RewindState;

typedef struct VideoBackbuffer
{
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous_bitmap;
    int width;
    int height;
} VideoBackbuffer;

typedef enum AppDebugPointKind
{
    APP_DEBUG_POINT_EXEC = 0,
    APP_DEBUG_POINT_READ,
    APP_DEBUG_POINT_WRITE,
    APP_DEBUG_POINT_IN,
    APP_DEBUG_POINT_OUT
} AppDebugPointKind;

/* One debugger breakpoint: execution, memory read/write or port in/out over
   an inclusive address range, with optional data match, condition and hit
   count. */
typedef struct AppDebugPoint
{
    AppDebugPointKind kind;
    bool enabled;
    uint16_t start;
    uint16_t end;
    int value;
    uint32_t hit_target;
    uint32_t hits;
    char condition[96];
} AppDebugPoint;

enum { APP_DEBUG_DISASSEMBLY_LINE_COUNT = 64 };

typedef struct DebugState
{
    HWND debugger_hwnd;
    HWND debugger_panel;
    HWND debugger_tooltip;
    HWND debugger_text;
    HWND debugger_registers_text;
    HWND debugger_memory_text;
    HWND debugger_stack_text;
    HWND debugger_pause_button;
    HWND debugger_step_button;
    HWND debugger_step_over_button;
    HWND debugger_refresh_button;
    HWND debugger_address_edit;
    HWND debugger_go_button;
    HWND debugger_sync_checkbox;
    HWND debugger_breakpoint_toggle_button;
    HWND debugger_run_at_button;
    HWND debugger_run_to_button;
    HWND debugger_watchpoint_toggle_button;
    HWND debugger_remove_selected_button;
    HWND debugger_view_pc_button;
    HWND debugger_view_sp_button;
    HWND debugger_page_up_button;
    HWND debugger_page_down_button;
    HWND debugger_points_list;
    HWND debugger_step_out_button;
    HWND debugger_command_edit;
    HWND debugger_command_button;
    HBRUSH debugger_background_brush;
    HBRUSH debugger_surface_brush;
    HBRUSH debugger_input_brush;
    HACCEL debugger_accel;
    WNDPROC debugger_address_edit_wndproc;
    WNDPROC debugger_points_list_wndproc;
    WNDPROC debugger_command_edit_wndproc;
    HWND assembler_hwnd;
    HWND assembler_panel;
    HWND assembler_source;
    HWND assembler_status;
    HWND poke_hwnd;
    HWND poke_panel;
    HWND poke_address_edit;
    HWND poke_values_edit;
    HWND poke_apply_button;
    HWND poke_status;
    HBRUSH poke_background_brush;
    HBRUSH poke_input_brush;
    HBRUSH assembler_source_brush;
    HFONT assembler_font;
    WNDPROC assembler_source_wndproc;
    HWND assembler_find_dialog;
    FINDREPLACEA assembler_find_replace;
    char assembler_find_text[256];
    char assembler_replace_text[256];
    bool assembler_find_dialog_is_replace;
    bool assembler_dirty;
    bool assembler_ignore_change;
    bool assembler_suppress_next_char;
    bool assembler_has_file_write_time;
    bool assembler_file_change_prompt_active;
    size_t assembler_error_line;
    FILETIME assembler_file_write_time;
    char assembler_current_path[MAX_PATH];
    bool paused;
    bool stepping;
    bool stop_requested;
    bool point_hit;
    bool access_pending;
    bool debugger_boundary_checked;
    ULONGLONG debugger_last_refresh_ms;
    bool step_out_active;
    bool debugger_view_sync_pc;
    bool debugger_view_initialized;
    bool debugger_run_to_active;
    bool debugger_run_to_hit;
    bool debugger_skip_breakpoint_once;
    bool debugger_step_left_boundary;
    uint16_t debugger_view_address;
    uint16_t debugger_line_addresses[APP_DEBUG_DISASSEMBLY_LINE_COUNT];
    size_t debugger_line_count;
    uint16_t debugger_run_to_address;
    uint16_t debugger_skip_breakpoint_address;
    uint16_t step_out_sp;
    uint16_t step_out_return_address;
    bool step_out_return_valid;
    bool step_over_loops;
    bool step_out_to_return;
    bool break_on_invalid_condition;
    uint16_t instruction_pc;
    AppDebugPoint *points;
    size_t point_count;
    size_t point_capacity;
    char hit_text[160];
    char pending_text[128];
} DebugState;

typedef struct AssemblerLabel
{
    char name[64];
    uint16_t address;
} AssemblerLabel;

typedef struct AssemblerConstant
{
    char name[64];
    int value;
} AssemblerConstant;

typedef struct AssemblerValue
{
    int value;
    bool resolved;
    bool numeric_literal;
} AssemblerValue;

typedef struct AssemblerWrite
{
    uint16_t address;
    uint8_t value;
} AssemblerWrite;

typedef struct AssemblerContext
{
    uint16_t start_address;
    uint16_t address;
    bool address_exhausted;
    size_t total_written;
    int pass;
    bool write_to_machine;
    AssemblerWrite *writes;
    size_t write_count;
    size_t write_capacity;
    AssemblerBinaryOutput *output;
    AssemblerLabel labels[512];
    size_t label_count;
    AssemblerConstant constants[512];
    size_t constant_count;
} AssemblerContext;

/* Stores the selected machine type and the resolved ROM paths after command
   line parsing and fallback autodetection have been applied. */
struct RomSelection
{
    SpectrumModel model;
    RomSet rom_48k;
    RomSet rom_128k;
    RomSet rom_pentagon;
    RomSet rom_plus2;
    RomSet rom_plus2a;
    RomSet rom_plus3;
    char interface1_rom[MAX_PATH];
    bool has_interface1_rom;
    char multiface1_rom[MAX_PATH];
    char multiface128_rom[MAX_PATH];
    char multiface3_rom[MAX_PATH];
    char plusd_rom[MAX_PATH];
    char disciple_rom[MAX_PATH];
    /* MGT interface chosen on the command line: -1 = none (use the saved
       menu choice), 0 = +D, 1 = DISCiPLE. */
    int mgt_interface;
    bool has_multiface1_rom;
    bool has_multiface128_rom;
    bool has_multiface3_rom;
    bool has_plusd_rom;
    bool has_disciple_rom;
    char beta_rom[MAX_PATH];
    bool has_beta_rom;
    char didaktik_rom[MAX_PATH];
    bool has_didaktik_rom;
    char opus_rom[MAX_PATH];
    bool has_opus_rom;
    char uspeech_rom[MAX_PATH];
    bool has_uspeech_rom;
};

typedef struct AppTapeRecording
{
    uint8_t *pulses;
    size_t count;
    size_t capacity;
    uint64_t tick;
    uint32_t clock_hz;
    AppMachineKind machine;
    bool initial_level;
    bool active;
    bool failed;
} AppTapeRecording;

typedef struct AppIf1Serial
{
    FILE *input;
    FILE *output;
    uint32_t baud;
    uint32_t receive_start;
    uint32_t transmit_sample;
    unsigned transmit_bit;
    uint8_t receive_byte;
    uint8_t transmit_byte;
    bool receiving;
    bool transmitting;
    bool line;
} AppIf1Serial;

struct AppState
{
    Spectrum spec;
    NextMachine next;
    AppMachineKind machine_kind;
    RomSelection roms;
    BITMAPINFO bitmap_info;
    VideoBackbuffer video_backbuffer;
    HWND main_hwnd;
    HMENU main_menu;
    LARGE_INTEGER perf_freq;
    LARGE_INTEGER last_tick;
    double emulation_accumulator_ms;
    AudioState audio;
    ControllerState controller;
    AutoTypeState auto_type;
    NextNexLoadState next_nexload;
    AppTapeRecording tape_recording;
    AppIf1Serial if1_serial;
    bool next_sd_override;
    bool next_sd_folder_backed;
    char next_sd_folder[MAX_PATH];
    char next_sd_image[MAX_PATH];
    TapePlayer tape;
    DskImage disk;
    DskImage disk2;
    MicrodriveBank microdrives;
    RewindState rewind;
    unsigned quick_slot;
    bool next_autosave;
    HBITMAP slot_images[10];
    HWND inspectors[2];
    DebugState debug;
    WINDOWPLACEMENT window_placement;
    LONG windowed_style;
    int active_key_codes[256];
    char recent_media[APP_RECENT_MEDIA_COUNT][MAX_PATH];
    size_t recent_media_count;
    uint32_t tape_input_reads_this_frame;
    uint32_t tape_loader_idle_frames;
    bool tape_autoload_enabled;
    bool tape_autoplay_pending;
    bool fast_tape_loading_enabled;
    bool tape_warp_active;
    bool tape_input_seen;
    bool tape_auto_stop_armed;
    bool tape_load_in_progress;
    bool snapshot_load_in_progress;
    /* Set in WM_DESTROY: load workers get -1 from tape selection instead
       of a popup raised re-entrantly during window teardown. */
    bool load_shutting_down;
    KeyboardJoystickPreset keyboard_joystick_preset;
    zx_joystick_type_t joystick_type;
    bool kempston_mouse_enabled;
    bool amx_mouse_enabled;
    bool fuller_audio_enabled;
    bool specdrum_enabled;
    bool covox_enabled;
    bool uspeech_enabled;
    bool multiface_enabled;
    /* Selected MGT disk interface for MGT/IMG images: false = +D,
       true = DISCiPLE. Falls back to whichever ROM is present. */
    bool disciple_interface;
    bool host_networking_enabled;
    uint8_t mouse_x;
    uint8_t mouse_y;
    uint8_t mouse_buttons;
    int next_mouse_wheel_delta;
    POINT mouse_last_position;
    bool mouse_tracking;
    unsigned speed_multiplier;
    /* Smoothed emulated-to-real time ratio actually achieved. */
    double achieved_speed;
    bool fullscreen;
    bool integer_scaling;
    bool crt_scanlines;
    bool running;
    bool modal_loop_timer_active;
    HWND modal_loop_timer_hwnd;
    uint32_t *crt_framebuffer;
};

static DskImage *app_disk_for_drive(AppState *app, uint8_t drive)
{
    drive &= (uint8_t)~DSK_WRITE_DELETED;
    if (app == NULL || drive > 1)
    {
        return NULL;
    }
    return drive == 1 ? &app->disk2 : &app->disk;
}

static bool app_disk_ready(void *user_data, uint8_t drive)
{
    DskImage *disk = app_disk_for_drive((AppState *)user_data, drive);
    return disk != NULL && dsk_drive_ready(disk, 0);
}

static bool app_disk_read(void *user_data, uint8_t drive, uint8_t c, uint8_t h,
    uint8_t r, uint8_t n, uint8_t *buffer, uint32_t buffer_size,
    uint32_t *data_size, uint8_t *st1, uint8_t *st2)
{
    DskImage *disk = app_disk_for_drive((AppState *)user_data, drive);
    return disk != NULL && dsk_read_sector(disk, 0, c, h, r, n, buffer,
        buffer_size, data_size, st1, st2);
}

static bool app_disk_write(void *user_data, uint8_t drive, uint8_t c, uint8_t h,
    uint8_t r, uint8_t n, const uint8_t *buffer, uint32_t data_size)
{
    DskImage *disk = app_disk_for_drive((AppState *)user_data, drive);
    return disk != NULL && dsk_write_sector(disk, drive & DSK_WRITE_DELETED, c, h, r, n, buffer, data_size);
}

static void app_show_error(const char *message);

static uint32_t app_if1_serial_bit_ticks(const AppState *app)
{
    const uint32_t baud = app->if1_serial.baud != 0 ? app->if1_serial.baud : 9600;
    return ((uint32_t)app->spec.machine.freq_hz + baud / 2) / baud;
}

static void app_if1_serial_service(AppState *app, uint32_t ticks)
{
    AppIf1Serial *serial = &app->if1_serial;
    if (!serial->transmitting || serial->output == NULL)
        return;
    const uint32_t bit_ticks = app_if1_serial_bit_ticks(app);
    while (serial->transmitting && (int32_t)(ticks - serial->transmit_sample) >= 0)
    {
        if (serial->transmit_bit == 8)
        {
            if (!serial->line)
                fputc(serial->transmit_byte, serial->output);
            serial->transmitting = false;
        }
        else
        {
            if (!serial->line)
                serial->transmit_byte |= (uint8_t)(1u << serial->transmit_bit);
            ++serial->transmit_bit;
            serial->transmit_sample += bit_ticks;
        }
    }
}

static uint8_t app_if1_serial_read(void *user_data, uint8_t control,
                                   bool data_port, uint32_t ticks)
{
    AppState *app = user_data;
    AppIf1Serial *serial = &app->if1_serial;
    if (!data_port)
        return serial->output != NULL ? 8 : 0;
    if (serial->input == NULL || (control & 0x10) == 0)
        return 0;
    const uint32_t bit_ticks = app_if1_serial_bit_ticks(app);
    uint32_t bit = serial->receiving ? (ticks - serial->receive_start) / bit_ticks : 10;
    if (bit >= 10)
    {
        const int byte = fgetc(serial->input);
        serial->receiving = byte != EOF;
        if (!serial->receiving)
            return 0;
        serial->receive_byte = (uint8_t)byte;
        serial->receive_start = ticks;
        bit = 0;
    }
    return bit == 0 || (bit < 9 && (serial->receive_byte & (1u << (bit - 1))) == 0)
        ? 0x80 : 0;
}

static void app_if1_serial_write(void *user_data, uint8_t control,
                                 uint8_t value, uint32_t ticks)
{
    AppState *app = user_data;
    AppIf1Serial *serial = &app->if1_serial;
    if ((control & 1) == 0 || serial->output == NULL)
        return;
    app_if1_serial_service(app, ticks);
    const bool line = (value & 1) != 0;
    if (!serial->transmitting && !serial->line && line && (control & 0x10) == 0)
    {
        const uint32_t bit_ticks = app_if1_serial_bit_ticks(app);
        serial->transmit_sample = ticks + bit_ticks + bit_ticks / 2;
        serial->transmit_bit = 0;
        serial->transmit_byte = 0;
        serial->transmitting = true;
    }
    serial->line = line;
}

static void app_if1_serial_open(HWND hwnd, AppState *app, bool output)
{
    OPENFILENAMEA ofn = {0};
    char path[MAX_PATH] = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = "Binary Files (*.bin)\0*.bin\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = "bin";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                (output ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(output ? GetSaveFileNameA(&ofn) : GetOpenFileNameA(&ofn)))
        return;
    FILE *file = fopen(path, output ? "wb" : "rb");
    if (file == NULL)
    {
        app_show_error("Could not open the Interface 1 serial file.");
        return;
    }
    FILE **stream = output ? &app->if1_serial.output : &app->if1_serial.input;
    if (*stream != NULL)
        fclose(*stream);
    *stream = file;
    app->if1_serial.receiving = false;
    app->if1_serial.transmitting = false;
    app->if1_serial.line = false;
}

static bool app_disk_format_track(void *user_data, uint8_t drive, uint8_t cylinder,
    uint8_t head, const uint8_t *ids, uint8_t count, uint8_t fill)
{
    return dsk_format_track(app_disk_for_drive(user_data, drive), cylinder, head, ids, count, fill);
}

static bool app_disk_write_track(void *user_data, uint8_t drive, uint8_t cylinder,
    uint8_t head, const Wd1772TrackSector *sectors, unsigned count)
{
    return dsk_write_track(app_disk_for_drive(user_data, drive), cylinder, head, sectors, count);
}

static bool app_disk_sector_id(void *user_data, uint8_t drive, uint8_t c, uint8_t h,
    uint8_t index, uint8_t *out_c, uint8_t *out_h, uint8_t *out_r,
    uint8_t *out_n, uint8_t *st1, uint8_t *st2)
{
    DskImage *disk = app_disk_for_drive((AppState *)user_data, drive);
    return disk != NULL && dsk_get_sector_id(disk, 0, c, h, index, out_c, out_h,
        out_r, out_n, st1, st2);
}

typedef struct AssemblerSourceLocation
{
    char path[MAX_PATH];
    size_t line_number;
} AssemblerSourceLocation;

typedef struct AssemblerPreparedSource
{
    char *text;
    size_t text_length;
    size_t text_capacity;
    AssemblerSourceLocation *locations;
    size_t line_count;
    size_t line_capacity;
} AssemblerPreparedSource;

struct AssemblerBinaryOutput
{
    uint8_t *bytes;
    size_t length;
    size_t capacity;
    uint16_t start_address;
    bool has_start_address;
};

static const KeyMap SPECIAL_KEY_MAP[] = {
    {VK_SHIFT, ZX_KEY_CAPS_SHIFT},
    {VK_CONTROL, ZX_KEY_SYMBOL_SHIFT},
    {VK_RETURN, 0x0D},
    {VK_BACK, 0x0C},
    {VK_LEFT, 0x08},
    {VK_RIGHT, 0x09},
    {VK_DOWN, 0x0A},
    {VK_UP, 0x0B},
};

static void app_show_error(const char *message);
static bool app_start_autotype(AppState *app, const WCHAR *text);
static bool app_tape_input_callback(void *user_data, uint64_t tick_count);
static bool app_tape_fast_load_trap(void *user_data, void *machine);
static DWORD WINAPI app_tape_load_worker(void *param);
static int app_tzx_select_callback(
    void *user_data,
    const char *const *descriptions,
    size_t count);
static DWORD WINAPI app_snapshot_load_worker(void *param);
static bool app_parent_dir(char *path);
static bool app_file_exists(const char *path);
static bool app_join_path(char *out, size_t out_size, const char *left, const char *right);
static bool app_get_module_file_name(char *out, size_t out_size);

static void app_open_help(HWND hwnd, const char *topic)
{
    char directory[MAX_PATH];
    char help_dir[MAX_PATH];
    char manual[MAX_PATH];
    if (!app_get_module_file_name(directory, sizeof(directory)) ||
        !app_parent_dir(directory) ||
        !app_join_path(help_dir, sizeof(help_dir), directory, "help") ||
        !app_join_path(manual, sizeof(manual), help_dir, topic) ||
        GetFileAttributesA(manual) == INVALID_FILE_ATTRIBUTES)
    {
        app_show_error("Place the help folder beside zx-spectrum.exe and try again.");
        return;
    }
    if ((INT_PTR)ShellExecuteA(hwnd, "open", manual, NULL, help_dir, SW_SHOWNORMAL) <= 32)
        app_show_error("Windows could not open the ZX Spectrum help page in your default browser.");
}
static bool app_read_file_all(
    const char *path,
    uint8_t **buffer,
    size_t *size,
    char *error_buffer,
    size_t error_buffer_size,
    const char *kind);
static RomSet *app_rom_set_for_model(RomSelection *selection, SpectrumModel model);
static const RomSet *app_rom_set_for_model_const(const RomSelection *selection, SpectrumModel model);
static bool app_rom_set_is_available(const RomSet *set);
static bool app_find_rom(char *out_path, size_t out_size, const char *filename);
static bool app_validate_rom_path(
    const char *path,
    char *error_buffer,
    size_t error_buffer_size);
static void app_rom_set_set_paths(RomSet *set, const char *rom_a, const char *rom_b);
static bool app_load_model_roms(
    AppState *app,
    SpectrumModel model,
    const RomSet *set,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_parse_number(const char *text, int *value);
static uint32_t app_machine_frame_tstates(const Spectrum *spec);
static double app_machine_frame_duration_ms(const Spectrum *spec);
static void app_tick_emulator(AppState *app);
static bool app_load_tape_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_load_tape_data(
    HWND hwnd,
    AppState *app,
    uint8_t *data,
    size_t data_size,
    const char *entry_name,
    const char *source_path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_load_disk_file(HWND hwnd, AppState *app, const char *path, char *error_buffer, size_t error_buffer_size);
static bool app_load_disk_data(
    HWND hwnd,
    AppState *app,
    const uint8_t *data,
    size_t data_size,
    const char *display_path,
    const char *recent_path,
    bool source_read_only,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_load_microdrive_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    int requested_drive,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_apply_loaded_tape(
    HWND hwnd,
    AppState *app,
    TapePlayer *loaded_tape,
    const char *media_name,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_load_snapshot_file(HWND hwnd, AppState *app, const char *path, char *error_buffer, size_t error_buffer_size);
static bool app_load_snapshot_data(
    HWND hwnd,
    AppState *app,
    uint8_t *data,
    size_t data_size,
    const char *entry_name,
    const char *source_path,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_load_media_path(
    HWND hwnd,
    AppState *app,
    const char *path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_apply_loaded_snapshot(HWND hwnd, AppState *app, AppSnapshotLoadJob *job, char *error_buffer, size_t error_buffer_size);
static void app_play_tape(AppState *app);
static void app_tape_begin_autoload(AppState *app);
static void app_stop_tape(AppState *app);
static void app_start_tape_playback(AppState *app);
static bool app_update_tape_loader_activity(AppState *app);
static void app_sync_tape_stop_mode(AppState *app);
static void app_set_modal_loop_timer(AppState *app, HWND hwnd, bool enabled);
static void app_controller_init(AppState *app);
static void app_controller_shutdown(AppState *app);
static void app_controller_poll(AppState *app);
static void app_audio_flush(AppState *app);
static bool app_audio_init(AppState *app);
static void app_release_all_keys(AppState *app);
static bool app_debug_has_breakpoint(const AppState *app, uint16_t address);
static void app_debug_refresh_points_list(AppState *app);
static void app_debug_free_storage(AppState *app);
static void app_debug_load_points(AppState *app);
static bool app_debug_is_step_over_candidate(const AppState *app, uint16_t address);
static void app_debug_pause(AppState *app);
static void app_debug_resume(AppState *app);
static void app_debug_step_over_instruction(AppState *app);
static void app_debug_navigate_view(AppState *app, int delta);
static void app_debug_view_pc(AppState *app);
static void app_debug_view_sp(AppState *app);
static void app_debug_run_to_address(AppState *app, uint16_t address);
static void app_debug_run_frame(AppState *app, bool render_frame);
static void app_debug_run_from_address(AppState *app, uint16_t address);
static HMENU app_create_debugger_menu(void);
static HMENU app_create_assembler_menu(void);
static void app_save_model(SpectrumModel model);
static void app_save_machine_is_next(bool next);
static void app_switch_model(HWND hwnd, AppState *app, SpectrumModel model);
static void app_save_tape_autoload(bool enabled);
static void app_save_fast_tape_loading(bool enabled);
static void app_save_sound_muted(bool muted);
static void app_save_keyboard_joystick(KeyboardJoystickPreset preset);
static void app_save_joystick_type(zx_joystick_type_t type);
static void app_save_kempston_mouse_enabled(bool enabled);
static bool app_load_saved_toggle(const char *key, bool *enabled);
static void app_save_toggle(const char *key, bool enabled);
static void app_save_speed_multiplier(unsigned multiplier);
static void app_update_model_menu(HWND hwnd, SpectrumModel model);
static bool app_prepare_next(AppState *app, bool require_boot_media, char *error_buffer, size_t error_buffer_size);
static void app_activate_next(HWND hwnd, AppState *app);
static bool app_switch_next(HWND hwnd, AppState *app, char *error_buffer, size_t error_buffer_size);
static void app_update_sound_menu(HWND hwnd, const AppState *app);
static void app_update_disk_menu(HWND hwnd, bool inserted, bool writable);
static void app_update_microdrive_menu(HWND hwnd, const AppState *app);
static void app_update_runtime_menu(HWND hwnd, const AppState *app);
static void app_update_input_menu(HWND hwnd, const AppState *app);
static void app_update_recent_menu(HWND hwnd, const AppState *app);
static void app_add_recent_media(AppState *app, const char *path);
static void app_save_recent_media(const AppState *app);
static void app_rewind_clear(AppState *app);
static bool app_rewind_init(AppState *app);
static void app_rewind_discard(AppState *app);
static void app_rewind_capture(AppState *app);
static bool app_rewind_restore_oldest(AppState *app);
static void app_set_fullscreen(HWND hwnd, AppState *app, bool enabled);
static void app_apply_joystick_mask(AppState *app);
static bool app_video_backbuffer_ensure(
    AppState *app,
    HDC reference_dc,
    int width,
    int height);
static void app_video_backbuffer_discard(AppState *app);
static void app_audio_callback(const float *samples, int num_samples, void *user_data);
static void app_audio_callback_stereo(const float *samples, int num_frames, void *user_data);
static void app_debug_refresh_window(AppState *app);
static void app_assembler_refresh_window(AppState *app);
static void app_poke_refresh_window(AppState *app);
static void app_debug_machine_changed(AppState *app);
static bool app_register_tool_window_classes(HINSTANCE instance);
static void app_open_debugger_window(AppState *app);
static void app_open_assembler_window(AppState *app);
static void app_open_poke_window(AppState *app);
static void app_poke_set_status(AppState *app, const char *text);
static void app_poke_layout_controls(AppState *app, HWND hwnd);
static void app_poke_apply_values(HWND hwnd, AppState *app);
static void app_assembler_set_status(AppState *app, const char *text);
static void app_assembler_update_title(AppState *app);
static void app_assembler_set_current_path(AppState *app, const char *path);
static bool app_assembler_get_file_write_time(const char *path, FILETIME *out_write_time);
static void app_assembler_sync_file_tracking(AppState *app, const char *path);
static bool app_assembler_load_last_path(char *out_path, size_t out_size);
static void app_assembler_save_last_path(const char *path);
static bool app_assembler_load_saved_font(LOGFONTA *font);
static void app_assembler_save_font(const LOGFONTA *font);
static HFONT app_create_assembler_font_from_logfont(const LOGFONTA *font);
static void app_assembler_apply_font(AppState *app, const LOGFONTA *font);
static void app_assembler_choose_font(HWND hwnd, AppState *app);
static bool app_assembler_load_source_path(const char *path, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_confirm_replace_source(
    HWND hwnd,
    AppState *app,
    const char *prompt,
    const char *cancel_status,
    char *status_buffer,
    size_t status_buffer_size);
static bool app_assembler_load_source(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_reload_source(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_write_source_to_path(AppState *app, const char *path, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_save_source(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_save_source_as(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_export_tap(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static bool app_assembler_new_source(HWND hwnd, AppState *app, char *status_buffer, size_t status_buffer_size);
static void app_assembler_apply_source(HWND hwnd, AppState *app, UINT command);
static bool app_assembler_confirm_close(HWND hwnd, AppState *app);
static void app_assembler_poll_external_change(HWND hwnd, AppState *app);
static void app_assembler_free_prepared_source(AssemblerPreparedSource *prepared);
static bool app_assembler_extract_path_operand(
    const char *directive_name,
    const char *operand,
    char *out_path,
    size_t out_size,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_assembler_resolve_source_path(
    const char *including_path,
    const char *operand,
    const char *directive_name,
    char *out_path,
    size_t out_size,
    char *error_buffer,
    size_t error_buffer_size);
static bool app_assembler_prepare_source(
    AppState *app,
    const char *source,
    AssemblerPreparedSource *prepared,
    char *status_buffer,
    size_t status_buffer_size);
static bool app_assemble_source(
    AppState *app,
    uint16_t start_address,
    const AssemblerPreparedSource *source,
    bool write_to_machine,
    AssemblerBinaryOutput *output,
    char *status_buffer,
    size_t status_buffer_size);
static void app_assembler_free_binary_output(AssemblerBinaryOutput *output);
static bool app_assembler_write_tap_file(
    const char *path,
    uint16_t load_address,
    const uint8_t *data,
    size_t length,
    char *error_buffer,
    size_t error_buffer_size);
static void app_assembler_format_location_error(
    const AssemblerSourceLocation *location,
    size_t fallback_line,
    const char *message,
    char *out_error,
    size_t out_error_size);
static bool app_assembler_find_source_org(const char *source, uint16_t *out_address);
static bool app_parse_value(const AssemblerContext *ctx, const char *text, AssemblerValue *out_value);
static bool app_assembler_handle_edit_command(AppState *app, UINT command_id);
static bool app_assembler_format_source_text(const char *source, char **formatted_output);
static void app_assembler_format_source(HWND hwnd, AppState *app);
static bool app_assembler_uppercase_source_text(const char *source, char **uppercase_output);
static void app_assembler_uppercase_source(HWND hwnd, AppState *app);
static void app_assembler_clear_error_marker(AppState *app);
static void app_assembler_focus_line(AppState *app, size_t line_number);
static void app_assembler_sync_error_from_status(AppState *app, const char *status_text);
static void app_assembler_update_line_numbers(AppState *app);
static LRESULT app_assembler_handle_find_message(AppState *app, FINDREPLACEA *find_replace);
static LRESULT CALLBACK app_debugger_address_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static LRESULT CALLBACK app_debugger_points_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static LRESULT CALLBACK app_poke_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static INT_PTR CALLBACK app_poke_dlgproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static LRESULT CALLBACK app_assembler_source_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static LRESULT CALLBACK app_debugger_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static INT_PTR CALLBACK app_debugger_dlgproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static INT_PTR CALLBACK app_assembler_dlgproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static LRESULT CALLBACK app_assembler_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static HICON app_get_window_icon(bool small);
static void app_apply_window_icons(HWND hwnd);
static bool app_settings_path(char *out_path, size_t out_size);

#define APP_ICON_RESOURCE_ID 1

/* Creates the application's menu bar so snapshot loading and other emulator
   actions are available from the standard Windows chrome. */
static HMENU app_create_menu(void)
{
    HMENU menu_bar = CreateMenu();
    HMENU file_menu = CreatePopupMenu();
    HMENU tape_menu = CreatePopupMenu();
    HMENU disk_menu = CreatePopupMenu();
    HMENU microdrive_menu = CreatePopupMenu();
    HMENU machine_menu = CreatePopupMenu();
    HMENU speed_menu = CreatePopupMenu();
    HMENU view_menu = CreatePopupMenu();
    HMENU input_menu = CreatePopupMenu();
    HMENU joystick_menu = CreatePopupMenu();
    HMENU joystick_interface_menu = CreatePopupMenu();
    HMENU recent_menu = CreatePopupMenu();
    HMENU sound_menu = CreatePopupMenu();
    HMENU tools_menu = CreatePopupMenu();
    HMENU help_menu = CreatePopupMenu();

    if (menu_bar == NULL || file_menu == NULL || tape_menu == NULL ||
        disk_menu == NULL || microdrive_menu == NULL || machine_menu == NULL ||
        speed_menu == NULL || view_menu == NULL || input_menu == NULL || joystick_menu == NULL ||
        joystick_interface_menu == NULL ||
        recent_menu == NULL || sound_menu == NULL || tools_menu == NULL || help_menu == NULL)
    {
        if (help_menu != NULL)
        {
            DestroyMenu(help_menu);
        }
        if (tools_menu != NULL)
        {
            DestroyMenu(tools_menu);
        }
        if (sound_menu != NULL)
        {
            DestroyMenu(sound_menu);
        }
        if (machine_menu != NULL)
        {
            DestroyMenu(machine_menu);
        }
        if (speed_menu != NULL)
        {
            DestroyMenu(speed_menu);
        }
        if (view_menu != NULL)
        {
            DestroyMenu(view_menu);
        }
        if (input_menu != NULL)
        {
            DestroyMenu(input_menu);
        }
        if (joystick_menu != NULL)
        {
            DestroyMenu(joystick_menu);
        }
        if (joystick_interface_menu != NULL)
        {
            DestroyMenu(joystick_interface_menu);
        }
        if (recent_menu != NULL)
        {
            DestroyMenu(recent_menu);
        }
        if (microdrive_menu != NULL)
        {
            DestroyMenu(microdrive_menu);
        }
        if (disk_menu != NULL)
        {
            DestroyMenu(disk_menu);
        }
        if (tape_menu != NULL)
        {
            DestroyMenu(tape_menu);
        }
        if (file_menu != NULL)
        {
            DestroyMenu(file_menu);
        }
        if (menu_bar != NULL)
        {
            DestroyMenu(menu_bar);
        }
        return NULL;
    }

    AppendMenuA(file_menu, MF_STRING, APP_MENU_FILE_OPEN_SNAPSHOT, "&Open Media or Snapshot...\tCtrl+O");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_FILE_SAVE_SNAPSHOT, "&Save Snapshot...\tCtrl+S");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_QUICK_SAVE, "Next Quick Save\tF7");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_QUICK_LOAD, "Next Quick Load\tF8");
    HMENU slots = CreatePopupMenu();
    for (unsigned i = 0; i < 10; ++i)
    {
        char label[24];
        snprintf(label, sizeof(label), "Slot %u", i + 1);
        AppendMenuA(slots, MF_STRING, APP_MENU_SLOT + i, label);
    }
    AppendMenuA(file_menu, MF_POPUP, (UINT_PTR)slots, "Next Save Slot");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_NEXT_AUTOSAVE, "Save Next State on Exit");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_NEXT_RESUME, "Restore Next Exit State");
    AppendMenuA(file_menu, MF_STRING, APP_MENU_FILE_SAVE_SCREEN, "Save Sc&reen...");
    for (int recent = 0; recent < APP_RECENT_MEDIA_COUNT; ++recent)
    {
        AppendMenuA(
            recent_menu,
            MF_STRING | MF_GRAYED,
            APP_MENU_RECENT_MEDIA_BASE + recent,
            "(empty)");
    }
    AppendMenuA(recent_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(recent_menu, MF_STRING, APP_MENU_RECENT_MEDIA_CLEAR, "&Clear Recent Media");
    AppendMenuA(file_menu, MF_POPUP, (UINT_PTR)recent_menu, "Recent &Media");
    AppendMenuA(file_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(file_menu, MF_STRING, APP_MENU_FILE_EXIT, "E&xit\tAlt+F4");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_TAPE_OPEN, "&Open Tape...");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_PLAY_TAPE, "&Play Tape\tF3");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_STOP_TAPE, "S&top Tape\tF4");
    AppendMenuA(tape_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_TAPE_RECORD, "&Record Cassette Output...");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_SAVE_PROGRAM_TAPE, "Save BASIC Pro&gram to Tape...");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_SAVE_RAM_TAPE, "Save RA&M to Tape...");
    AppendMenuA(tape_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_AUTOLOAD_TAPES, "&Auto-load Tapes On Open");
    AppendMenuA(tape_menu, MF_STRING, APP_MENU_FILE_FAST_TAPE_LOADING, "Use &Fast Tape Loading");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK_OPEN, "Open Drive &1...");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK_SAVE, "&Save Drive 1");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK_EJECT, "&Eject Drive 1");
    AppendMenuA(disk_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK2_OPEN, "Open Drive &2...");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK2_SAVE, "Save Drive 2");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK2_EJECT, "Eject Drive 2");
    AppendMenuA(disk_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_DISK_NEW, "&Create Blank +3 Disk...");
    {
        HMENU mgt_menu = CreatePopupMenu();
        if (mgt_menu != NULL)
        {
            AppendMenuA(mgt_menu, MF_STRING, APP_MENU_DISK_MGT_PLUSD, "&+D");
            AppendMenuA(mgt_menu, MF_STRING, APP_MENU_DISK_MGT_DISCIPLE, "&DISCiPLE");
            AppendMenuA(disk_menu, MF_POPUP, (UINT_PTR)mgt_menu, "&MGT Interface");
        }
    }
    AppendMenuA(disk_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_NEXT_SD_OPEN, "Open Next SD Card Image...");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_NEXT_SD2_OPEN, "Open Next Second SD Card Image...");
    AppendMenuA(disk_menu, MF_STRING, APP_MENU_NEXT_SD2_EJECT, "Eject Next Second SD Card");
    HMENU serial_menu = CreatePopupMenu();
    if (serial_menu != NULL)
    {
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_SERIAL_INPUT, "Open Serial Input File...");
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_SERIAL_OUTPUT, "Capture Serial Output...");
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_SERIAL_CLEAR, "Disconnect Serial Files");
        AppendMenuA(serial_menu, MF_SEPARATOR, 0, NULL);
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_BAUD_BASE, "1200 baud");
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_BAUD_BASE + 1, "2400 baud");
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_BAUD_BASE + 2, "4800 baud");
        AppendMenuA(serial_menu, MF_STRING | MF_CHECKED, APP_MENU_IF1_BAUD_BASE + 3, "9600 baud");
        AppendMenuA(serial_menu, MF_STRING, APP_MENU_IF1_BAUD_BASE + 4, "19200 baud");
        AppendMenuA(microdrive_menu, MF_POPUP, (UINT_PTR)serial_menu, "Interface 1 &Serial");
        AppendMenuA(microdrive_menu, MF_SEPARATOR, 0, NULL);
    }
    for (int drive = 0; drive < MICRODRIVE_COUNT; ++drive)
    {
        HMENU drive_menu = CreatePopupMenu();
        char label[32];
        if (drive_menu == NULL)
        {
            continue;
        }
        AppendMenuA(
            drive_menu,
            MF_STRING,
            APP_MENU_MICRODRIVE_NEW_BASE + drive,
            "&New Empty Cartridge...");
        AppendMenuA(
            drive_menu,
            MF_STRING,
            APP_MENU_MICRODRIVE_INSERT_BASE + drive,
            "&Insert Cartridge...");
        AppendMenuA(drive_menu, MF_SEPARATOR, 0, NULL);
        AppendMenuA(
            drive_menu,
            MF_STRING,
            APP_MENU_MICRODRIVE_EJECT_BASE + drive,
            "&Eject Cartridge");
        AppendMenuA(
            drive_menu,
            MF_STRING,
            APP_MENU_MICRODRIVE_SAVE_BASE + drive,
            "&Save Cartridge");
        AppendMenuA(
            drive_menu,
            MF_STRING,
            APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE + drive,
            "&Write Protected");
        snprintf(label, sizeof(label), "Drive &%d", drive + 1);
        AppendMenuA(microdrive_menu, MF_POPUP, (UINT_PTR)drive_menu, label);
    }
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_48K, "&48K\tCtrl+1");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_128K, "&128K\tCtrl+2");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_PLUS2, "+&2\tCtrl+4");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_PLUS2A, "+2&A\tCtrl+5");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_PLUS3, "+&3\tCtrl+3");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_NEXT, "ZX Spectrum &Next\tCtrl+6");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_PENTAGON, "Pe&ntagon 128K\tCtrl+7");
    AppendMenuA(machine_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_PAUSE, "&Pause\tF2");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_FILE_RESET, "&Reset\tCtrl+R");
    AppendMenuA(speed_menu, MF_STRING, APP_MENU_MACHINE_SPEED_1X, "&1x (Normal)");
    AppendMenuA(speed_menu, MF_STRING, APP_MENU_MACHINE_SPEED_2X, "&2x");
    AppendMenuA(speed_menu, MF_STRING, APP_MENU_MACHINE_SPEED_4X, "&4x");
    AppendMenuA(speed_menu, MF_STRING, APP_MENU_MACHINE_SPEED_8X, "&8x");
    AppendMenuA(machine_menu, MF_POPUP, (UINT_PTR)speed_menu, "&Speed (F6 cycles)");
    AppendMenuA(machine_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_MULTIFACE, "Enable &Multiface");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_MULTIFACE_NMI, "Multiface &NMI\tAlt+F5");
    AppendMenuA(machine_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_NEXT_NMI, "Next NMI (M1 Button)");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_NEXT_DRIVE, "Next Drive (divMMC NMI)");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_NEXT_PI_UART, "Next Pi Accelerator UART");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_HOST_NETWORKING,
                "Next Host &Networking");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_REWIND, "&Rewind 2 Seconds\tBackspace");
    AppendMenuA(machine_menu, MF_STRING, APP_MENU_MACHINE_CUSTOM_ROM, "Load Custom &ROM...");
    AppendMenuA(view_menu, MF_STRING, APP_MENU_VIEW_FULLSCREEN, "&Fullscreen\tF11");
    AppendMenuA(view_menu, MF_STRING, APP_MENU_VIEW_INTEGER_SCALING, "&Integer Scaling");
    AppendMenuA(view_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(view_menu, MF_STRING, APP_MENU_VIEW_SCANLINES, "&Scanlines");
    AppendMenuA(joystick_menu, MF_STRING, APP_MENU_INPUT_JOYSTICK_NONE, "&None");
    AppendMenuA(joystick_menu, MF_STRING, APP_MENU_INPUT_JOYSTICK_CURSOR, "&Cursor Keys + Space");
    AppendMenuA(joystick_menu, MF_STRING, APP_MENU_INPUT_JOYSTICK_WASD, "&WASD + Space");
    AppendMenuA(joystick_menu, MF_STRING, APP_MENU_INPUT_JOYSTICK_QAOP, "&QAOP + M");
    AppendMenuA(input_menu, MF_POPUP, (UINT_PTR)joystick_menu, "&Keyboard Joystick");
    AppendMenuA(joystick_interface_menu, MF_STRING, APP_MENU_INPUT_PROTOCOL_KEMPSTON, "&Kempston");
    AppendMenuA(joystick_interface_menu, MF_STRING, APP_MENU_INPUT_PROTOCOL_SINCLAIR_1, "Sinclair &1");
    AppendMenuA(joystick_interface_menu, MF_STRING, APP_MENU_INPUT_PROTOCOL_SINCLAIR_2, "Sinclair &2");
    AppendMenuA(joystick_interface_menu, MF_STRING, APP_MENU_INPUT_PROTOCOL_CURSOR, "&Cursor/Protek/AGF");
    AppendMenuA(joystick_interface_menu, MF_STRING, APP_MENU_INPUT_PROTOCOL_FULLER, "&Fuller");
    AppendMenuA(input_menu, MF_POPUP, (UINT_PTR)joystick_interface_menu, "Joystick &Interface");
    AppendMenuA(input_menu, MF_STRING, APP_MENU_INPUT_KEMPSTON_MOUSE, "Kempston &Mouse");
    AppendMenuA(input_menu, MF_STRING, APP_MENU_INPUT_AMX_MOUSE, "&AMX Mouse");
    AppendMenuA(sound_menu, MF_STRING, APP_MENU_SOUND_MUTE, "&Mute Sound\tCtrl+M");
    AppendMenuA(sound_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(sound_menu, MF_STRING, APP_MENU_SOUND_FULLER_AY, "Fuller &AY (48K)");
    AppendMenuA(sound_menu, MF_STRING, APP_MENU_SOUND_SPECDRUM, "&SpecDrum DAC");
    AppendMenuA(sound_menu, MF_STRING, APP_MENU_SOUND_COVOX, "&Covox DAC");
    AppendMenuA(sound_menu, MF_STRING, APP_MENU_SOUND_USPEECH, "Currah &uSpeech");
    AppendMenuA(tools_menu, MF_STRING, APP_MENU_TOOLS_ASSEMBLER, "&Assembler...\tCtrl+Shift+A");
    AppendMenuA(tools_menu, MF_STRING, APP_MENU_TOOLS_DEBUGGER, "&Debugger...\tCtrl+Shift+D");
    AppendMenuA(tools_menu, MF_STRING, APP_MENU_GRAPHICS, "Next &Graphics Inspector\tCtrl+Shift+G");
    AppendMenuA(tools_menu, MF_STRING, APP_MENU_HARDWARE, "Next &Hardware Inspector\tCtrl+Shift+H");
    AppendMenuA(tools_menu, MF_STRING, APP_MENU_TOOLS_POKE, "&Poke...\tCtrl+Shift+P");
    AppendMenuA(help_menu, MF_STRING, APP_MENU_HELP_CONTENTS, "Help &Contents\tF1");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)file_menu, "&File");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)tape_menu, "&Tape");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)disk_menu, "&Disk");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)microdrive_menu, "Mi&crodrive");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)machine_menu, "&Machine");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)view_menu, "&View");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)input_menu, "&Input");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)sound_menu, "&Sound");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)tools_menu, "Too&ls");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)help_menu, "&Help");
    return menu_bar;
}

static bool app_disk_controller_available(const Spectrum *spec, DskInterface controller)
{
    switch (controller)
    {
    case DSK_INTERFACE_MGT: return spec->machine.plusd_rom != NULL || spec->machine.disciple_rom != NULL;
    case DSK_INTERFACE_BETA: return spec->machine.beta_rom != NULL;
    case DSK_INTERFACE_DIDAKTIK: return spec->machine.didaktik_rom != NULL;
    case DSK_INTERFACE_OPUS: return spec->machine.opus_rom != NULL;
    case DSK_INTERFACE_PLUS3: return spec->model == SPECTRUM_MODEL_PLUS3;
    }
    return false;
}

/* Keep expansion ROMs with overlapping ports or address ranges from
   answering cycles intended for the selected drive. A reset follows.
   The MGT entry selects +D or DISCiPLE per the menu choice, falling back
   to whichever ROM is actually loaded. */
static void app_select_disk_controller(zx_t *machine, DskInterface controller, bool disciple_interface,
                                       bool interface1_rom_loaded)
{
    const bool disciple = disciple_interface && machine->disciple_rom != NULL;
    machine->disciple_enabled = controller == DSK_INTERFACE_MGT && disciple;
    machine->plusd_enabled = controller == DSK_INTERFACE_MGT && !disciple &&
        machine->plusd_rom != NULL;
    machine->beta_enabled = controller == DSK_INTERFACE_BETA && machine->beta_rom != NULL;
    machine->didaktik_enabled = controller == DSK_INTERFACE_DIDAKTIK && machine->didaktik_rom != NULL;
    machine->opus_enabled = controller == DSK_INTERFACE_OPUS && machine->opus_rom != NULL;
    /* A real +D cannot coexist with Interface 1 (no pass-through), and
       GDOS emulates Interface 1 services itself on DISCiPLE. Keep the
       shadow ROMs from fighting over RST 08 while an MGT disk is in. */
    machine->interface1_enabled = interface1_rom_loaded &&
        machine->type != ZX_TYPE_PLUS2A && machine->type != ZX_TYPE_PLUS3 &&
        controller != DSK_INTERFACE_MGT;
}

/* Applies the MGT menu choice to the live machine without disturbing the
   other disk controllers or resetting a running program. The chosen
   interface stays inactive while another controller's disk is inserted. */
static void app_apply_mgt_interface(AppState *app)
{
    zx_t *machine = &app->spec.machine;
    const bool mgt_active = !app->disk.inserted ||
        app->disk.controller == DSK_INTERFACE_MGT;
    machine->disciple_enabled = mgt_active && app->disciple_interface &&
        machine->disciple_rom != NULL;
    machine->plusd_enabled = mgt_active && !machine->disciple_enabled &&
        machine->plusd_rom != NULL;
    machine->interface1_enabled = app->spec.interface1_rom_loaded &&
        machine->type != ZX_TYPE_PLUS2A && machine->type != ZX_TYPE_PLUS3 &&
        !(app->disk.inserted && app->disk.controller == DSK_INTERFACE_MGT);
}

static bool app_load_disk2_file(AppState *app, const char *path,
    char *error_buffer, size_t error_buffer_size)
{
    DskImage loaded;
    dsk_init(&loaded);
    if (!dsk_load_file(&loaded, path, error_buffer, error_buffer_size)) return false;
    if (!app_disk_controller_available(&app->spec, loaded.controller) ||
        (app->disk.inserted && app->disk.controller != loaded.controller))
    {
        snprintf(error_buffer, error_buffer_size,
                 "Open this disk type in drive 1 first to select its controller.");
        dsk_discard(&loaded);
        return false;
    }
    dsk_discard(&app->disk2);
    app->disk2 = loaded;
    dsk_init(&loaded);
    spectrum_notify_disk_changed(&app->spec);
    return true;
}

static bool app_confirm_discard_disk2_changes(HWND hwnd, AppState *app)
{
    char message[512];
    char error_buffer[256];
    int result;
    if (app == NULL || !app->disk2.inserted || !app->disk2.dirty)
        return true;
    snprintf(message, sizeof(message),
        "Drive 2 has changed.\n\nSave it to\n%s\nbefore replacing it?",
        app->disk2.path);
    result = MessageBoxA(hwnd, message, "Unsaved Drive 2 Changes",
        MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
    if (result == IDCANCEL)
        return false;
    if (result == IDYES && !dsk_save_file(&app->disk2, error_buffer, sizeof(error_buffer)))
    {
        app_show_error(error_buffer);
        return false;
    }
    return true;
}

/* Fullscreen detaches the menu bar from the window, so fall back to the
   application's own handle to keep check marks and lists current there. */
static HMENU app_window_menu(HWND hwnd)
{
    HMENU menu = GetMenu(hwnd);
    if (menu == NULL)
    {
        const AppState *app = (const AppState *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
        if (app != NULL)
            menu = app->main_menu;
    }
    return menu;
}

/* Commands that act on the classic Spectrum only. They are greyed while the
   Next is active and their hotkeys are ignored. */
static const UINT app_classic_only_commands[] = {
    APP_MENU_FILE_SAVE_SCREEN,
    APP_MENU_FILE_SAVE_PROGRAM_TAPE,
    APP_MENU_FILE_SAVE_RAM_TAPE,
    APP_MENU_FILE_AUTOLOAD_TAPES,
    APP_MENU_FILE_FAST_TAPE_LOADING,
    APP_MENU_DISK_SAVE,
    APP_MENU_DISK_EJECT,
    APP_MENU_DISK_OPEN,
    APP_MENU_DISK_NEW,
    APP_MENU_DISK2_OPEN,
    APP_MENU_DISK2_SAVE,
    APP_MENU_DISK2_EJECT,
    APP_MENU_DISK_MGT_PLUSD,
    APP_MENU_DISK_MGT_DISCIPLE,
    APP_MENU_MACHINE_MULTIFACE,
    APP_MENU_MACHINE_MULTIFACE_NMI,
    APP_MENU_MACHINE_CUSTOM_ROM,
    APP_MENU_TOOLS_POKE};

static bool app_command_is_classic_only(UINT command)
{
    for (size_t i = 0; i < sizeof(app_classic_only_commands) / sizeof(app_classic_only_commands[0]); ++i)
    {
        if (app_classic_only_commands[i] == command)
            return true;
    }
    return false;
}

/* Keeps the Sound menu check mark synchronized with the current mute state. */
static void app_update_sound_menu(HWND hwnd, const AppState *app)
{
    HMENU menu = app_window_menu(hwnd);
    if (menu == NULL || app == NULL)
    {
        return;
    }
    CheckMenuItem(
        menu,
        APP_MENU_SOUND_MUTE,
        MF_BYCOMMAND | (app->audio.muted ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_SOUND_FULLER_AY, MF_BYCOMMAND | (app->fuller_audio_enabled ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_SOUND_SPECDRUM, MF_BYCOMMAND | (app->specdrum_enabled ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_SOUND_COVOX, MF_BYCOMMAND | (app->covox_enabled ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_SOUND_USPEECH, MF_BYCOMMAND | (app->uspeech_enabled ? MF_CHECKED : MF_UNCHECKED));
}

static void app_update_disk_menu(HWND hwnd, bool inserted, bool writable)
{
    HMENU menu = app_window_menu(hwnd);
    if (menu == NULL)
    {
        return;
    }
    EnableMenuItem(
        menu,
        APP_MENU_DISK_EJECT,
        MF_BYCOMMAND | (inserted ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(
        menu,
        APP_MENU_DISK_SAVE,
        MF_BYCOMMAND | (inserted && writable ? MF_ENABLED : MF_GRAYED));
}

static void app_update_disk2_menu(HWND hwnd, const DskImage *disk)
{
    HMENU menu = app_window_menu(hwnd);
    const bool inserted = disk != NULL && disk->inserted;
    const bool writable = inserted && !disk->source_read_only;
    if (menu == NULL) return;
    EnableMenuItem(menu, APP_MENU_DISK2_SAVE,
        MF_BYCOMMAND | (writable ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_DISK2_EJECT,
        MF_BYCOMMAND | (inserted ? MF_ENABLED : MF_GRAYED));
}

static void app_update_microdrive_menu(HWND hwnd, const AppState *app)
{
    HMENU menu = app_window_menu(hwnd);
    const bool classic = app != NULL && app->machine_kind == APP_MACHINE_CLASSIC;
    const bool available =
        classic &&
        app->roms.has_interface1_rom &&
        app->spec.model != SPECTRUM_MODEL_PLUS2A &&
        app->spec.model != SPECTRUM_MODEL_PLUS3;

    if (menu == NULL || app == NULL)
    {
        return;
    }
    /* Interface 1 serial operates the classic machine only. */
    EnableMenuItem(menu, APP_MENU_IF1_SERIAL_INPUT,
        MF_BYCOMMAND | (classic ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_IF1_SERIAL_OUTPUT,
        MF_BYCOMMAND | (classic ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_IF1_SERIAL_CLEAR,
        MF_BYCOMMAND | (classic ? MF_ENABLED : MF_GRAYED));
    for (UINT baud = 0; baud < 5; ++baud)
    {
        EnableMenuItem(menu, APP_MENU_IF1_BAUD_BASE + baud,
            MF_BYCOMMAND | (classic ? MF_ENABLED : MF_GRAYED));
    }
    for (int drive = 0; drive < MICRODRIVE_COUNT; ++drive)
    {
        const MicrodriveCartridge *cartridge = &app->microdrives.drives[drive];
        EnableMenuItem(
            menu,
            APP_MENU_MICRODRIVE_NEW_BASE + drive,
            MF_BYCOMMAND | (available ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(
            menu,
            APP_MENU_MICRODRIVE_INSERT_BASE + drive,
            MF_BYCOMMAND | (available ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(
            menu,
            APP_MENU_MICRODRIVE_EJECT_BASE + drive,
            MF_BYCOMMAND | (cartridge->inserted ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(
            menu,
            APP_MENU_MICRODRIVE_SAVE_BASE + drive,
            MF_BYCOMMAND |
                (cartridge->inserted && !cartridge->source_read_only
                     ? MF_ENABLED
                     : MF_GRAYED));
        EnableMenuItem(
            menu,
            APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE + drive,
            MF_BYCOMMAND |
                (cartridge->inserted && !cartridge->source_read_only
                     ? MF_ENABLED
                     : MF_GRAYED));
        CheckMenuItem(
            menu,
            APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE + drive,
            MF_BYCOMMAND |
                (cartridge->inserted && cartridge->write_protected
                     ? MF_CHECKED
                     : MF_UNCHECKED));
    }
}

static const char *app_model_name(SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PLUS3:
        return "+3";
    case SPECTRUM_MODEL_PLUS2A:
        return "+2A";
    case SPECTRUM_MODEL_PLUS2:
        return "+2";
    case SPECTRUM_MODEL_PENTAGON:
        return "Pentagon 128K";
    case SPECTRUM_MODEL_128K:
        return "128K";
    case SPECTRUM_MODEL_48K:
    default:
        return "48K";
    }
}

static UINT app_model_menu_id(SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PLUS3:
        return APP_MENU_MACHINE_PLUS3;
    case SPECTRUM_MODEL_PLUS2A:
        return APP_MENU_MACHINE_PLUS2A;
    case SPECTRUM_MODEL_PLUS2:
        return APP_MENU_MACHINE_PLUS2;
    case SPECTRUM_MODEL_PENTAGON:
        return APP_MENU_MACHINE_PENTAGON;
    case SPECTRUM_MODEL_128K:
        return APP_MENU_MACHINE_128K;
    case SPECTRUM_MODEL_48K:
    default:
        return APP_MENU_MACHINE_48K;
    }
}

static const char *app_model_settings_value(SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PLUS3:
        return "plus3";
    case SPECTRUM_MODEL_PLUS2A:
        return "plus2a";
    case SPECTRUM_MODEL_PLUS2:
        return "plus2";
    case SPECTRUM_MODEL_PENTAGON:
        return "pentagon";
    case SPECTRUM_MODEL_128K:
        return "128";
    case SPECTRUM_MODEL_48K:
    default:
        return "48";
    }
}

static const char *app_tape_autoload_settings_value(bool enabled)
{
    return enabled ? "1" : "0";
}

static void app_update_runtime_menu(HWND hwnd, const AppState *app)
{
    static const UINT speed_commands[] = {
        APP_MENU_MACHINE_SPEED_1X,
        APP_MENU_MACHINE_SPEED_2X,
        APP_MENU_MACHINE_SPEED_4X,
        APP_MENU_MACHINE_SPEED_8X};
    static const unsigned speed_multipliers[] = {1, 2, 4, 8};
    HMENU menu = app_window_menu(hwnd);
    if (menu == NULL || app == NULL)
    {
        return;
    }
    for (size_t i = 0; i < sizeof(speed_commands) / sizeof(speed_commands[0]); ++i)
    {
        char label[64];
        const unsigned multiplier = speed_multipliers[i];
        const unsigned next_speed_shift = app->next.nextregs[0x07] & 3u;
        const double base_hz = app->machine_kind == APP_MACHINE_NEXT
                                   ? (double)next_machine_base_clock_hz(&app->next) *
                                         (double)(1u << next_speed_shift)
                                   : (double)app->spec.machine.freq_hz;
        const double mhz = (base_hz * (double)multiplier) / 1000000.0;
        if (multiplier == 1)
        {
            snprintf(label, sizeof(label), "&1x (Normal, %.2f MHz)", mhz);
        }
        else
        {
            snprintf(label, sizeof(label), "&%ux (%.2f MHz)", multiplier, mhz);
        }
        ModifyMenuA(
            menu,
            speed_commands[i],
            MF_BYCOMMAND | MF_STRING,
            speed_commands[i],
            label);
    }
    CheckMenuItem(
        menu,
        APP_MENU_MACHINE_PAUSE,
        MF_BYCOMMAND | (app->debug.paused ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_MACHINE_SPEED_1X, MF_BYCOMMAND | (app->speed_multiplier == 1 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_MACHINE_SPEED_2X, MF_BYCOMMAND | (app->speed_multiplier == 2 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_MACHINE_SPEED_4X, MF_BYCOMMAND | (app->speed_multiplier == 4 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_MACHINE_SPEED_8X, MF_BYCOMMAND | (app->speed_multiplier == 8 ? MF_CHECKED : MF_UNCHECKED));
    const UINT next_flags = MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(menu, APP_MENU_QUICK_SAVE, next_flags);
    EnableMenuItem(menu, APP_MENU_QUICK_LOAD, next_flags);
    CheckMenuItem(menu, APP_MENU_NEXT_AUTOSAVE, MF_BYCOMMAND | (app->next_autosave ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(menu, APP_MENU_GRAPHICS, next_flags);
    EnableMenuItem(menu, APP_MENU_HARDWARE, next_flags);
    CheckMenuRadioItem(menu, APP_MENU_SLOT, APP_MENU_SLOT + 9, APP_MENU_SLOT + app->quick_slot, MF_BYCOMMAND);
    ModifyMenuA(menu, APP_MENU_MACHINE_REWIND, MF_BYCOMMAND | MF_STRING, APP_MENU_MACHINE_REWIND,
                app->machine_kind == APP_MACHINE_NEXT ? "&Rewind 2 Seconds\tCtrl+Backspace" : "&Rewind 2 Seconds\tBackspace");
    ModifyMenuA(menu, APP_MENU_FILE_SAVE_SNAPSHOT, MF_BYCOMMAND | MF_STRING, APP_MENU_FILE_SAVE_SNAPSHOT,
                app->machine_kind == APP_MACHINE_NEXT ? "&Save Next State...\tCtrl+S" : "&Save Snapshot...\tCtrl+S");
    EnableMenuItem(
        menu,
        APP_MENU_MACHINE_REWIND,
        MF_BYCOMMAND | (app->rewind.count > 0
                            ? MF_ENABLED
                            : MF_GRAYED));
    CheckMenuItem(menu, APP_MENU_MACHINE_MULTIFACE, MF_BYCOMMAND | (app->multiface_enabled ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(menu, APP_MENU_MACHINE_MULTIFACE, MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_CLASSIC && (app->spec.multiface_rom_loaded || app->spec.machine.multiface_16k_ram_mode) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_MACHINE_MULTIFACE_NMI, MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_CLASSIC && app->multiface_enabled && (app->spec.multiface_rom_loaded || app->spec.machine.multiface_16k_ram_mode) ? MF_ENABLED : MF_GRAYED));
    {
        const bool classic = app->machine_kind == APP_MACHINE_CLASSIC;
        const bool disciple = app->disciple_interface && app->spec.disciple_rom_loaded;
        CheckMenuRadioItem(
            menu,
            APP_MENU_DISK_MGT_PLUSD,
            APP_MENU_DISK_MGT_DISCIPLE,
            disciple ? APP_MENU_DISK_MGT_DISCIPLE : APP_MENU_DISK_MGT_PLUSD,
            MF_BYCOMMAND);
        EnableMenuItem(menu, APP_MENU_DISK_MGT_PLUSD,
            MF_BYCOMMAND | (classic && app->spec.plusd_rom_loaded ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu, APP_MENU_DISK_MGT_DISCIPLE,
            MF_BYCOMMAND | (classic && app->spec.disciple_rom_loaded ? MF_ENABLED : MF_GRAYED));
    }
    CheckMenuItem(
        menu,
        APP_MENU_MACHINE_HOST_NETWORKING,
        MF_BYCOMMAND | (app->host_networking_enabled ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(menu, APP_MENU_MACHINE_NEXT_NMI,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_MACHINE_NEXT_DRIVE,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_MACHINE_NEXT_PI_UART,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    CheckMenuItem(menu, APP_MENU_MACHINE_NEXT_PI_UART,
        MF_BYCOMMAND | (next_wifi_pi_listening(app->next.wifi) ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(menu, APP_MENU_NEXT_SD_OPEN,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_NEXT_SD2_OPEN,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, APP_MENU_NEXT_SD2_EJECT,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT &&
                        app->next.sd_card_2.image != NULL ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(
        menu,
        APP_MENU_MACHINE_HOST_NETWORKING,
        MF_BYCOMMAND | (app->machine_kind == APP_MACHINE_NEXT ? MF_ENABLED : MF_GRAYED));
    CheckMenuItem(
        menu,
        APP_MENU_VIEW_FULLSCREEN,
        MF_BYCOMMAND | (app->fullscreen ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(
        menu,
        APP_MENU_VIEW_INTEGER_SCALING,
        MF_BYCOMMAND | (app->integer_scaling ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, APP_MENU_VIEW_SCANLINES, MF_BYCOMMAND | (app->crt_scanlines ? MF_CHECKED : MF_UNCHECKED));
}

static void app_update_input_menu(HWND hwnd, const AppState *app)
{
    HMENU menu = app_window_menu(hwnd);
    UINT selected;
    UINT protocol_selected = APP_MENU_INPUT_PROTOCOL_KEMPSTON;
    if (menu == NULL || app == NULL)
    {
        return;
    }
    selected = APP_MENU_INPUT_JOYSTICK_NONE + (UINT)app->keyboard_joystick_preset;
    CheckMenuRadioItem(
        menu,
        APP_MENU_INPUT_JOYSTICK_NONE,
        APP_MENU_INPUT_JOYSTICK_QAOP,
        selected,
        MF_BYCOMMAND);
    switch (app->joystick_type)
    {
    case ZX_JOYSTICKTYPE_SINCLAIR_1:
        protocol_selected = APP_MENU_INPUT_PROTOCOL_SINCLAIR_1;
        break;
    case ZX_JOYSTICKTYPE_SINCLAIR_2:
        protocol_selected = APP_MENU_INPUT_PROTOCOL_SINCLAIR_2;
        break;
    case ZX_JOYSTICKTYPE_CURSOR:
        protocol_selected = APP_MENU_INPUT_PROTOCOL_CURSOR;
        break;
    case ZX_JOYSTICKTYPE_FULLER:
        protocol_selected = APP_MENU_INPUT_PROTOCOL_FULLER;
        break;
    case ZX_JOYSTICKTYPE_KEMPSTON:
    default:
        break;
    }
    CheckMenuRadioItem(
        menu,
        APP_MENU_INPUT_PROTOCOL_KEMPSTON,
        APP_MENU_INPUT_PROTOCOL_FULLER,
        protocol_selected,
        MF_BYCOMMAND);
    CheckMenuItem(
        menu,
        APP_MENU_INPUT_KEMPSTON_MOUSE,
        MF_BYCOMMAND |
            (app->kempston_mouse_enabled ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(
        menu,
        APP_MENU_INPUT_AMX_MOUSE,
        MF_BYCOMMAND |
            (app->amx_mouse_enabled ? MF_CHECKED : MF_UNCHECKED));
}

static void app_update_recent_menu(HWND hwnd, const AppState *app)
{
    HMENU menu = app_window_menu(hwnd);
    if (menu == NULL || app == NULL)
    {
        return;
    }
    for (int i = 0; i < APP_RECENT_MEDIA_COUNT; ++i)
    {
        char label[MAX_PATH + 16];
        if ((size_t)i < app->recent_media_count)
        {
            /* Escape '&' so paths cannot create accidental mnemonics. */
            char escaped[MAX_PATH * 2];
            size_t used = 0;
            for (const char *p = app->recent_media[i]; *p != '\0' && used + 2 < sizeof(escaped); ++p)
            {
                if (*p == '&')
                    escaped[used++] = '&';
                escaped[used++] = *p;
            }
            escaped[used] = '\0';
            snprintf(label, sizeof(label), "&%d %s", i + 1, escaped);
            ModifyMenuA(
                menu,
                APP_MENU_RECENT_MEDIA_BASE + i,
                MF_BYCOMMAND | MF_STRING,
                APP_MENU_RECENT_MEDIA_BASE + i,
                label);
        }
        else
        {
            ModifyMenuA(
                menu,
                APP_MENU_RECENT_MEDIA_BASE + i,
                MF_BYCOMMAND | MF_STRING | MF_GRAYED,
                APP_MENU_RECENT_MEDIA_BASE + i,
                "(empty)");
        }
    }
    EnableMenuItem(
        menu,
        APP_MENU_RECENT_MEDIA_CLEAR,
        MF_BYCOMMAND | (app->recent_media_count > 0 ? MF_ENABLED : MF_GRAYED));
}

static void app_add_recent_media(AppState *app, const char *path)
{
    char absolute_path[MAX_PATH];
    const char *stored_path = path;
    DWORD length;
    size_t existing = APP_RECENT_MEDIA_COUNT;

    if (app == NULL || path == NULL || path[0] == '\0')
    {
        return;
    }
    if (app->recent_media_count > APP_RECENT_MEDIA_COUNT)
    {
        app->recent_media_count = APP_RECENT_MEDIA_COUNT;
    }
    length = GetFullPathNameA(path, MAX_PATH, absolute_path, NULL);
    if (length > 0 && length < MAX_PATH)
    {
        stored_path = absolute_path;
    }
    for (size_t i = 0; i < app->recent_media_count; ++i)
    {
        if (_stricmp(app->recent_media[i], stored_path) == 0)
        {
            existing = i;
            break;
        }
    }
    if (existing < app->recent_media_count)
    {
        for (size_t i = existing; i > 0; --i)
        {
            snprintf(app->recent_media[i], MAX_PATH, "%s", app->recent_media[i - 1]);
        }
    }
    else
    {
        size_t limit = app->recent_media_count < APP_RECENT_MEDIA_COUNT
                           ? app->recent_media_count
                           : APP_RECENT_MEDIA_COUNT - 1;
        for (size_t i = limit; i > 0; --i)
        {
            snprintf(app->recent_media[i], MAX_PATH, "%s", app->recent_media[i - 1]);
        }
        if (app->recent_media_count < APP_RECENT_MEDIA_COUNT)
        {
            app->recent_media_count++;
        }
    }
    snprintf(app->recent_media[0], MAX_PATH, "%s", stored_path);
    app_save_recent_media(app);
    if (app->main_hwnd != NULL)
    {
        app_update_recent_menu(app->main_hwnd, app);
    }
}

static bool app_rewind_init(AppState *app)
{
    const size_t allocation_size = APP_REWIND_SLOT_COUNT * sizeof(zx_t);
    app->rewind.snapshots = (zx_t *)_aligned_malloc(allocation_size, _Alignof(zx_t));
    if (app->rewind.snapshots != NULL)
    {
        memset(app->rewind.snapshots, 0, allocation_size);
    }
    app_rewind_clear(app);
    return app->rewind.snapshots != NULL;
}

static void app_rewind_clear(AppState *app)
{
    if (app == NULL)
    {
        return;
    }
    app->rewind.next = 0;
    app->rewind.count = 0;
    app->rewind.frames_until_capture = 1;
    if (app->main_hwnd != NULL)
    {
        app_update_runtime_menu(app->main_hwnd, app);
    }
}

static void app_rewind_discard(AppState *app)
{
    if (app == NULL)
    {
        return;
    }
    for (size_t i = 0; i < APP_REWIND_SLOT_COUNT; ++i)
    {
        free(app->rewind.next_states[i]);
        app->rewind.next_states[i] = NULL;
    }
    _aligned_free(app->rewind.snapshots);
    app->rewind.snapshots = NULL;
    app_rewind_clear(app);
}

/* Records one checkpoint every 25 emulated frames (about 500 ms). The slot
   count includes both endpoints of the 100-frame (about two-second) window. */
static void app_rewind_capture(AppState *app)
{
    size_t slot;
    if (app == NULL || app->rewind.snapshots == NULL || app->debug.paused)
    {
        return;
    }
    const bool next = app->machine_kind == APP_MACHINE_NEXT;
    if (app->rewind.is_next != next)
        app_rewind_clear(app);
    app->rewind.is_next = next;
    if (next)
    {
        if (app->next_nexload.active || app->tape.playing || app->tape_recording.active)
        {
            if (app->rewind.count) app_rewind_clear(app);
            return;
        }
        if (app->rewind.writes[0] != app->next.sd_card.write_generation ||
            app->rewind.writes[1] != app->next.sd_card_2.write_generation)
            app_rewind_clear(app);
        app->rewind.writes[0] = app->next.sd_card.write_generation;
        app->rewind.writes[1] = app->next.sd_card_2.write_generation;
    }
    if (app->rewind.frames_until_capture > 1)
    {
        app->rewind.frames_until_capture--;
        /* Once emulation advances beyond the full window, exclude the oldest
           endpoint until the next capture overwrites it. */
        if (app->rewind.count == APP_REWIND_SLOT_COUNT)
        {
            app->rewind.count--;
        }
        return;
    }
    slot = app->rewind.next;
    if (next)
    {
        if (!app->rewind.next_states[slot])
            app->rewind.next_states[slot] = malloc(next_state_size());
        if (!next_state_capture(&app->next, app->rewind.next_states[slot]))
            return;
    }
    else if (!spectrum_save_runtime_state(
            &app->spec,
            &app->rewind.snapshots[slot],
            &app->rewind.versions[slot]))
    {
        return;
    }
    app->rewind.models[slot] = app->spec.model;
    app->rewind.next = (slot + 1u) % APP_REWIND_SLOT_COUNT;
    if (app->rewind.count < APP_REWIND_SLOT_COUNT)
    {
        app->rewind.count++;
    }
    app->rewind.frames_until_capture = APP_REWIND_CAPTURE_FRAMES;
    if (app->main_hwnd != NULL)
    {
        app_update_runtime_menu(app->main_hwnd, app);
    }
}

/* Restores the oldest retained snapshot, which is at most 100 emulated frames
   (about two seconds) old, then discards the abandoned timeline. */
static bool app_rewind_restore_oldest(AppState *app)
{
    size_t slot;
    if (app == NULL || app->rewind.snapshots == NULL ||
        app->rewind.count == 0)
    {
        return false;
    }
    slot = (app->rewind.next + APP_REWIND_SLOT_COUNT - app->rewind.count) %
           APP_REWIND_SLOT_COUNT;
    if (app->rewind.is_next != (app->machine_kind == APP_MACHINE_NEXT))
        return false;
    if (app->rewind.is_next)
    {
        if (app->tape.playing || app->tape_recording.active || app->next_nexload.active ||
            app->rewind.writes[0] != app->next.sd_card.write_generation ||
            app->rewind.writes[1] != app->next.sd_card_2.write_generation ||
            !next_state_restore(&app->next, app->rewind.next_states[slot]))
        {
            app_rewind_clear(app);
            return false;
        }
        app->emulation_accumulator_ms = 0;
        QueryPerformanceCounter(&app->last_tick);
    }
    else if (!spectrum_load_runtime_state(
            &app->spec,
            app->rewind.models[slot],
            &app->rewind.snapshots[slot],
            app->rewind.versions[slot]))
    {
        app_rewind_clear(app);
        return false;
    }
    app->rewind.next = (slot + 1u) % APP_REWIND_SLOT_COUNT;
    app->rewind.count = 1;
    app->rewind.frames_until_capture = APP_REWIND_CAPTURE_FRAMES;
    app_audio_flush(app);
    app_release_all_keys(app);
    app_debug_machine_changed(app);
    app_update_runtime_menu(app->main_hwnd, app);
    InvalidateRect(app->main_hwnd, NULL, FALSE);
    return true;
}

static void app_set_fullscreen(HWND hwnd, AppState *app, bool enabled)
{
    if (app == NULL || app->fullscreen == enabled)
    {
        return;
    }
    if (enabled)
    {
        MONITORINFO monitor_info;
        app->window_placement.length = sizeof(app->window_placement);
        GetWindowPlacement(hwnd, &app->window_placement);
        app->windowed_style = GetWindowLongA(hwnd, GWL_STYLE);
        ZeroMemory(&monitor_info, sizeof(monitor_info));
        monitor_info.cbSize = sizeof(monitor_info);
        GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor_info);
        SetMenu(hwnd, NULL);
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(
            hwnd,
            HWND_TOP,
            monitor_info.rcMonitor.left,
            monitor_info.rcMonitor.top,
            monitor_info.rcMonitor.right - monitor_info.rcMonitor.left,
            monitor_info.rcMonitor.bottom - monitor_info.rcMonitor.top,
            SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    else
    {
        SetWindowLongA(hwnd, GWL_STYLE, app->windowed_style);
        SetMenu(hwnd, app->main_menu);
        SetWindowPlacement(hwnd, &app->window_placement);
        SetWindowPos(
            hwnd,
            NULL,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    app->fullscreen = enabled;
    app_update_runtime_menu(hwnd, app);
    InvalidateRect(hwnd, NULL, FALSE);
}

/* Keeps a client-sized device bitmap selected into a memory DC so a fully
   scaled frame, including its black bars, can be presented in one operation. */
static bool app_video_backbuffer_ensure(
    AppState *app,
    HDC reference_dc,
    int width,
    int height)
{
    VideoBackbuffer *backbuffer;
    HBITMAP bitmap;
    HGDIOBJ previous;

    if (app == NULL || reference_dc == NULL || width <= 0 || height <= 0)
    {
        return false;
    }
    backbuffer = &app->video_backbuffer;
    if (backbuffer->dc != NULL && backbuffer->bitmap != NULL &&
        backbuffer->width == width && backbuffer->height == height)
    {
        return true;
    }
    if (backbuffer->bitmap != NULL)
    {
        if (backbuffer->dc != NULL && backbuffer->previous_bitmap != NULL)
            SelectObject(backbuffer->dc, backbuffer->previous_bitmap);
        DeleteObject(backbuffer->bitmap);
        backbuffer->bitmap = NULL;
        backbuffer->previous_bitmap = NULL;
    }
    if (backbuffer->dc == NULL)
    {
        backbuffer->dc = CreateCompatibleDC(reference_dc);
        if (backbuffer->dc == NULL)
        {
            return false;
        }
    }
    bitmap = CreateCompatibleBitmap(reference_dc, width, height);
    if (bitmap == NULL)
    {
        return false;
    }
    previous = SelectObject(backbuffer->dc, bitmap);
    if (previous == NULL || previous == HGDI_ERROR)
    {
        DeleteObject(bitmap);
        return false;
    }
    backbuffer->bitmap = bitmap;
    backbuffer->previous_bitmap = previous;
    backbuffer->width = width;
    backbuffer->height = height;
    SetStretchBltMode(backbuffer->dc, COLORONCOLOR);
    return true;
}

static void app_video_backbuffer_discard(AppState *app)
{
    VideoBackbuffer *backbuffer;
    if (app == NULL)
    {
        return;
    }
    backbuffer = &app->video_backbuffer;
    if (backbuffer->bitmap != NULL)
    {
        SelectObject(backbuffer->dc, backbuffer->previous_bitmap);
        DeleteObject(backbuffer->bitmap);
    }
    if (backbuffer->dc != NULL)
    {
        DeleteDC(backbuffer->dc);
    }
    ZeroMemory(backbuffer, sizeof(*backbuffer));
}

static void app_apply_joystick_mask(AppState *app)
{
    const uint8_t mask = (uint8_t)(app->controller.joystick_mask |
                                   app->controller.keyboard_joystick_mask);
    spectrum_set_joystick_mask(
        &app->spec,
        mask);
    next_machine_set_joystick_mask(&app->next, 0, app->controller.next_joystick_mask[0] |
                                                  app->controller.keyboard_joystick_mask);
    next_machine_set_joystick_mask(&app->next, 1, app->controller.next_joystick_mask[1]);
}

static uint8_t app_keyboard_joystick_bit(
    KeyboardJoystickPreset preset,
    UINT vk)
{
    if (preset == APP_KEYBOARD_JOYSTICK_CURSOR)
    {
        if (vk == VK_LEFT)
            return ZX_JOYSTICK_LEFT;
        if (vk == VK_RIGHT)
            return ZX_JOYSTICK_RIGHT;
        if (vk == VK_DOWN)
            return ZX_JOYSTICK_DOWN;
        if (vk == VK_UP)
            return ZX_JOYSTICK_UP;
        if (vk == VK_SPACE)
            return ZX_JOYSTICK_BTN;
    }
    else if (preset == APP_KEYBOARD_JOYSTICK_WASD)
    {
        if (vk == 'A')
            return ZX_JOYSTICK_LEFT;
        if (vk == 'D')
            return ZX_JOYSTICK_RIGHT;
        if (vk == 'S')
            return ZX_JOYSTICK_DOWN;
        if (vk == 'W')
            return ZX_JOYSTICK_UP;
        if (vk == VK_SPACE)
            return ZX_JOYSTICK_BTN;
    }
    else if (preset == APP_KEYBOARD_JOYSTICK_QAOP)
    {
        if (vk == 'O')
            return ZX_JOYSTICK_LEFT;
        if (vk == 'P')
            return ZX_JOYSTICK_RIGHT;
        if (vk == 'A')
            return ZX_JOYSTICK_DOWN;
        if (vk == 'Q')
            return ZX_JOYSTICK_UP;
        if (vk == 'M')
            return ZX_JOYSTICK_BTN;
    }
    return 0;
}

static bool app_draw_flat_button(const DRAWITEMSTRUCT *draw)
{
    char text[256];
    RECT rect;
    COLORREF background_color = GetSysColor(COLOR_WINDOW);
    COLORREF border_color = GetSysColor(COLOR_BTNSHADOW);
    COLORREF text_color = GetSysColor(COLOR_BTNTEXT);
    HBRUSH background_brush;
    HBRUSH border_brush;
    HFONT font;
    HGDIOBJ old_font = NULL;

    if (draw == NULL || draw->CtlType != ODT_BUTTON || draw->hwndItem == NULL)
    {
        return false;
    }

    if ((draw->itemState & ODS_DISABLED) != 0)
    {
        background_color = GetSysColor(COLOR_BTNFACE);
        border_color = GetSysColor(COLOR_3DLIGHT);
        text_color = GetSysColor(COLOR_GRAYTEXT);
    }
    else if ((draw->itemState & ODS_SELECTED) != 0)
    {
        background_color = GetSysColor(COLOR_3DLIGHT);
        border_color = GetSysColor(COLOR_HIGHLIGHT);
    }
    else if ((draw->itemState & ODS_FOCUS) != 0)
    {
        border_color = GetSysColor(COLOR_HIGHLIGHT);
    }

    background_brush = CreateSolidBrush(background_color);
    border_brush = CreateSolidBrush(border_color);
    if (background_brush == NULL || border_brush == NULL)
    {
        if (background_brush != NULL)
        {
            DeleteObject(background_brush);
        }
        if (border_brush != NULL)
        {
            DeleteObject(border_brush);
        }
        return false;
    }

    rect = draw->rcItem;
    FillRect(draw->hDC, &rect, background_brush);
    FrameRect(draw->hDC, &rect, border_brush);
    SetBkMode(draw->hDC, TRANSPARENT);
    SetTextColor(draw->hDC, text_color);
    font = (HFONT)SendMessageA(draw->hwndItem, WM_GETFONT, 0, 0);
    if (font != NULL)
    {
        old_font = SelectObject(draw->hDC, font);
    }
    GetWindowTextA(draw->hwndItem, text, (int)sizeof(text));
    DrawTextA(draw->hDC, text, -1, &rect, DT_CENTER | DT_END_ELLIPSIS | DT_SINGLELINE | DT_VCENTER);
    if (old_font != NULL)
    {
        SelectObject(draw->hDC, old_font);
    }
    DeleteObject(border_brush);
    DeleteObject(background_brush);
    return true;
}

static void app_draw_flat_edit_border(HWND control)
{
    RECT rect;
    HDC hdc;
    HBRUSH border_brush;
    COLORREF border_color;

    if (control == NULL)
    {
        return;
    }

    if (!IsWindowEnabled(control))
    {
        border_color = GetSysColor(COLOR_3DLIGHT);
    }
    else if (GetFocus() == control)
    {
        border_color = GetSysColor(COLOR_HIGHLIGHT);
    }
    else
    {
        border_color = GetSysColor(COLOR_BTNSHADOW);
    }

    hdc = GetDC(control);
    if (hdc == NULL)
    {
        return;
    }
    border_brush = CreateSolidBrush(border_color);
    if (border_brush != NULL)
    {
        GetClientRect(control, &rect);
        FrameRect(hdc, &rect, border_brush);
        DeleteObject(border_brush);
    }
    ReleaseDC(control, hdc);
}

static void app_fill_flat_edit_background(HWND control, HDC hdc)
{
    RECT rect;
    HBRUSH background_brush;

    if (control == NULL || hdc == NULL)
    {
        return;
    }
    background_brush = GetSysColorBrush(IsWindowEnabled(control) ? COLOR_WINDOW : COLOR_BTNFACE);
    GetClientRect(control, &rect);
    FillRect(hdc, &rect, background_brush);
}

static void app_fill_flat_edit_padding(HWND control)
{
    RECT client_rect;
    RECT format_rect;
    RECT padding_rect;
    HBRUSH background_brush;
    HDC hdc;

    if (control == NULL)
    {
        return;
    }
    GetClientRect(control, &client_rect);
    SendMessageA(control, EM_GETRECT, 0, (LPARAM)&format_rect);
    format_rect.left = max(format_rect.left, client_rect.left);
    format_rect.top = max(format_rect.top, client_rect.top);
    format_rect.right = min(format_rect.right, client_rect.right);
    format_rect.bottom = min(format_rect.bottom, client_rect.bottom);
    if (format_rect.left > format_rect.right || format_rect.top > format_rect.bottom)
    {
        return;
    }

    hdc = GetDC(control);
    if (hdc == NULL)
    {
        return;
    }
    background_brush = GetSysColorBrush(IsWindowEnabled(control) ? COLOR_WINDOW : COLOR_BTNFACE);

    SetRect(&padding_rect, client_rect.left, client_rect.top, client_rect.right, format_rect.top);
    FillRect(hdc, &padding_rect, background_brush);
    SetRect(&padding_rect, client_rect.left, format_rect.bottom, client_rect.right, client_rect.bottom);
    FillRect(hdc, &padding_rect, background_brush);
    SetRect(&padding_rect, client_rect.left, format_rect.top, format_rect.left, format_rect.bottom);
    FillRect(hdc, &padding_rect, background_brush);
    SetRect(&padding_rect, format_rect.right, format_rect.top, client_rect.right, format_rect.bottom);
    FillRect(hdc, &padding_rect, background_brush);
    ReleaseDC(control, hdc);
}

static LRESULT CALLBACK app_flat_edit_subclass_proc(
    HWND hwnd,
    UINT msg,
    WPARAM wparam,
    LPARAM lparam,
    UINT_PTR subclass_id,
    DWORD_PTR reference_data)
{
    LRESULT result;
    (void)reference_data;

    if (msg == WM_NCDESTROY)
    {
        RemoveWindowSubclass(hwnd, app_flat_edit_subclass_proc, subclass_id);
        return DefSubclassProc(hwnd, msg, wparam, lparam);
    }

    if (msg == WM_ERASEBKGND)
    {
        app_fill_flat_edit_background(hwnd, (HDC)wparam);
        return 1;
    }

    if (msg == WM_PAINT)
    {
        HDC hdc = GetDC(hwnd);
        if (hdc != NULL)
        {
            app_fill_flat_edit_background(hwnd, hdc);
            ReleaseDC(hwnd, hdc);
        }
    }

    result = DefSubclassProc(hwnd, msg, wparam, lparam);
    if (msg == WM_PAINT)
    {
        app_fill_flat_edit_padding(hwnd);
        app_draw_flat_edit_border(hwnd);
    }
    else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE)
    {
        RedrawWindow(hwnd, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_UPDATENOW);
    }
    return result;
}

static void app_make_control_flat(HWND control)
{
    char class_name[64];
    LONG_PTR style;
    LONG_PTR extended_style;

    if (control == NULL)
    {
        return;
    }

    style = GetWindowLongPtrA(control, GWL_STYLE);
    if (GetClassNameA(control, class_name, (int)sizeof(class_name)) > 0)
    {
        if (_stricmp(class_name, "Button") == 0)
        {
            LONG_PTR button_type = style & BS_TYPEMASK;
            if (button_type == BS_PUSHBUTTON || button_type == BS_DEFPUSHBUTTON)
            {
                style = (style & ~BS_TYPEMASK) | BS_OWNERDRAW | BS_FLAT;
            }
            else
            {
                style |= BS_FLAT;
            }
        }
        else if (_stricmp(class_name, "Edit") == 0 &&
                 SetWindowSubclass(control, app_flat_edit_subclass_proc, 1, 0))
        {
            style &= ~WS_BORDER;
            SendMessageA(
                control,
                EM_SETMARGINS,
                EC_LEFTMARGIN | EC_RIGHTMARGIN,
                MAKELPARAM(4, 4));
        }
        else if (_stricmp(class_name, STATUSCLASSNAMEA) == 0)
        {
            style |= CCS_NODIVIDER;
            style &= ~SBARS_SIZEGRIP;
        }
        SetWindowLongPtrA(control, GWL_STYLE, style);
    }

    extended_style = GetWindowLongPtrA(control, GWL_EXSTYLE);
    extended_style &= ~(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE);
    SetWindowLongPtrA(control, GWL_EXSTYLE, extended_style);
    SetWindowPos(
        control,
        NULL,
        0,
        0,
        0,
        0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    RedrawWindow(
        control,
        NULL,
        NULL,
        RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

static BOOL CALLBACK app_make_child_control_flat(HWND control, LPARAM unused)
{
    (void)unused;
    app_make_control_flat(control);
    return TRUE;
}

static void app_apply_flat_control_style(HWND parent)
{
    EnumChildWindows(parent, app_make_child_control_flat, 0);
}

/* Keep the UI modules in separate files while preserving the existing single
   translation unit and static helper visibility. */
#include "debugger.c"
#include "assembler_ui.c"
#include "assembler_core.c"
#include "poke.c"
#include "crt.c"

static int16_t app_audio_to_pcm(float sample)
{
    if (sample < -1.0f)
    {
        sample = -1.0f;
    }
    else if (sample > 1.0f)
    {
        sample = 1.0f;
    }
    return (int16_t)(sample * 32767.0f);
}

/* Appends stereo frames to the frontend ring buffer. Mono sources are
   duplicated to both channels. When playback falls far behind, the oldest
   frames are discarded. */
static void app_audio_push_frames(AppState *app, const float *samples, int num_frames, int channels,
                                  float stride)
{
    AudioState *audio = &app->audio;

    if (!audio->enabled || audio->muted)
    {
        return;
    }
    if (stride < 1.0f)
    {
        stride = 1.0f;
    }

    /* Fractional decimation: emit one frame per `stride` input frames
       on average, preserving the achieved-speed ratio (an integer
       stride starves or floods the ring whenever the host runs at a
       non-integer multiple of real time). Emitted frames are the
       average of the frames consumed since the previous emission
       (a boxcar anti-alias filter) rather than a point sample, so
       AY noise and DAC steps do not alias at 2x-8x speed. */
    const float step = 1.0f / stride;
    float phase = audio->decimation_fraction;
    float sum_left = audio->decimation_left;
    float sum_right = audio->decimation_right;
    int sum_count = audio->decimation_count;
    for (int i = 0; i < num_frames; ++i)
    {
        sum_left += samples[i * channels];
        sum_right += samples[i * channels + channels - 1];
        sum_count++;
        phase += step;
        if (phase < 1.0f)
        {
            continue;
        }
        phase -= 1.0f;
        const float left = sum_left / (float)sum_count;
        const float right = sum_right / (float)sum_count;
        sum_left = 0.0f;
        sum_right = 0.0f;
        sum_count = 0;

        if (audio->ring_count == APP_AUDIO_RING_SAMPLES)
        {
            audio->ring_read = (audio->ring_read + 1) % APP_AUDIO_RING_SAMPLES;
            audio->ring_count--;
        }
        audio->ring[audio->ring_write * 2] = app_audio_to_pcm(left);
        audio->ring[audio->ring_write * 2 + 1] = app_audio_to_pcm(right);
        audio->ring_write = (audio->ring_write + 1) % APP_AUDIO_RING_SAMPLES;
        audio->ring_count++;
    }
    audio->decimation_fraction = phase;
    audio->decimation_left = sum_left;
    audio->decimation_right = sum_right;
    audio->decimation_count = sum_count;
}

/* Faster emulation produces proportionally more frames. Decimating the
   stream keeps waveOut fed at real time while naturally raising pitch. */
static void app_audio_receive(AppState *app, const float *samples, int num_frames, int channels)
{
    float multiplier = 1.0f;

    if (app == NULL || app->tape_warp_active)
    {
        return;
    }
    /* Decimate by the speed actually reached, not the one requested, so a
       machine that cannot run at the selected speed still fills the stream. */
    if (app->speed_multiplier > 1)
    {
        multiplier = (float)app->achieved_speed;
        if (multiplier < 1.0f)
            multiplier = 1.0f;
        if (multiplier > (float)app->speed_multiplier)
            multiplier = (float)app->speed_multiplier;
    }
    app_audio_push_frames(app, samples, num_frames, channels, multiplier);
}

/* Receives mono samples from the classic Spectrum core. */
static void app_audio_callback(const float *samples, int num_samples, void *user_data)
{
    app_audio_receive((AppState *)user_data, samples, num_samples, 1);
}

/* Receives interleaved left/right frames from the Next core. */
static void app_audio_callback_stereo(const float *samples, int num_frames, void *user_data)
{
    app_audio_receive((AppState *)user_data, samples, num_frames, 2);
}

/* Submits free waveOut buffers once the ring holds a full buffer of audio.
   Partly filled buffers are only sent when the device would otherwise run
   dry, so normal frame-to-frame jitter never inserts silence mid-stream.
   If the ring builds up beyond a few buffers (host and sound-card clocks
   drift apart), frames are dropped at a rate proportional to the excess
   so latency recovers gradually instead of in periodic 1-in-64 steps. */
static void app_audio_service(AppState *app)
{
    AudioState *audio = &app->audio;
    size_t queued = 0;

    if (!audio->enabled)
    {
        /* Retry opening the device periodically (it may have been busy
           or absent at startup, e.g. exclusive-mode or VM audio). */
        const ULONGLONG now = GetTickCount64();
        if (now >= audio->next_open_retry_tick)
        {
            audio->next_open_retry_tick = now + 2000;
            (void)app_audio_init(app);
        }
        return;
    }

    for (size_t i = 0; i < APP_AUDIO_BUFFER_COUNT; ++i)
    {
        if ((audio->buffers[i].header.dwFlags & WHDR_INQUEUE) != 0)
        {
            ++queued;
        }
    }

    for (size_t i = 0; i < APP_AUDIO_BUFFER_COUNT; ++i)
    {
        AudioBuffer *buffer = &audio->buffers[i];
        const bool excess = audio->ring_count > (size_t)APP_AUDIO_BUFFER_SAMPLES * 3;

        if ((buffer->header.dwFlags & WHDR_INQUEUE) != 0)
        {
            continue;
        }
        if (audio->ring_count < APP_AUDIO_BUFFER_SAMPLES && queued > 0)
        {
            break;
        }

        for (size_t frame = 0; frame < APP_AUDIO_BUFFER_SAMPLES; ++frame)
        {
            if (excess && audio->ring_count > 1)
            {
                audio->drift_drop_accum +=
                    (float)(audio->ring_count - (size_t)APP_AUDIO_BUFFER_SAMPLES * 3) /
                    1048576.0f;
                while (audio->drift_drop_accum >= 1.0f && audio->ring_count > 1)
                {
                    audio->drift_drop_accum -= 1.0f;
                    audio->ring_read = (audio->ring_read + 1) % APP_AUDIO_RING_SAMPLES;
                    audio->ring_count--;
                }
            }
            if (audio->ring_count > 0)
            {
                buffer->samples[frame * 2] = audio->ring[audio->ring_read * 2];
                buffer->samples[frame * 2 + 1] = audio->ring[audio->ring_read * 2 + 1];
                audio->ring_read = (audio->ring_read + 1) % APP_AUDIO_RING_SAMPLES;
                audio->ring_count--;
            }
            else
            {
                buffer->samples[frame * 2] = 0;
                buffer->samples[frame * 2 + 1] = 0;
            }
        }

        buffer->header.lpData = (LPSTR)buffer->samples;
        buffer->header.dwBufferLength = (DWORD)sizeof(buffer->samples);
        buffer->header.dwBytesRecorded = 0;
        buffer->header.dwUser = 0;
        buffer->header.dwFlags &= ~WHDR_DONE;
        buffer->header.dwLoops = 0;
        if (waveOutWrite(audio->device, &buffer->header, sizeof(buffer->header)) != MMSYSERR_NOERROR)
        {
            /* Device went away or wedged: reset it so the buffers are
               released and submission can resume on the next service. */
            waveOutReset(audio->device);
            break;
        }
        ++queued;
    }
}

/* Drops any queued frontend audio so resets, model switches, and snapshot
   loads restart sound output from the new machine state immediately. */
static void app_audio_flush(AppState *app)
{
    AudioState *audio = &app->audio;

    audio->ring_read = 0;
    audio->ring_write = 0;
    audio->ring_count = 0;
    audio->decimation_fraction = 0.0f;
    audio->decimation_left = 0.0f;
    audio->decimation_right = 0.0f;
    audio->decimation_count = 0;
    audio->drift_drop_accum = 0.0f;
    if (audio->device != NULL)
    {
        waveOutReset(audio->device);
    }
}

/* Opens a 16-bit stereo PCM waveOut device for emulator audio and
   prepares a small pool of reusable output buffers. */
static bool app_audio_init(AppState *app)
{
    AudioState *audio = &app->audio;
    WAVEFORMATEX format;
    MMRESULT result;

    ZeroMemory(&format, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = APP_AUDIO_SAMPLE_RATE;
    format.wBitsPerSample = 16;
    format.nBlockAlign = (WORD)(format.nChannels * (format.wBitsPerSample / 8));
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

    result = waveOutOpen(&audio->device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR)
    {
        audio->device = NULL;
        audio->enabled = false;
        return false;
    }

    for (size_t i = 0; i < APP_AUDIO_BUFFER_COUNT; ++i)
    {
        ZeroMemory(&audio->buffers[i].header, sizeof(audio->buffers[i].header));
        audio->buffers[i].header.lpData = (LPSTR)audio->buffers[i].samples;
        audio->buffers[i].header.dwBufferLength = (DWORD)sizeof(audio->buffers[i].samples);
        result = waveOutPrepareHeader(audio->device, &audio->buffers[i].header, sizeof(audio->buffers[i].header));
        if (result != MMSYSERR_NOERROR)
        {
            waveOutReset(audio->device);
            for (size_t j = 0; j < i; ++j)
            {
                waveOutUnprepareHeader(audio->device, &audio->buffers[j].header, sizeof(audio->buffers[j].header));
            }
            waveOutClose(audio->device);
            audio->device = NULL;
            audio->enabled = false;
            return false;
        }
    }

    audio->enabled = true;
    app_audio_service(app);
    return true;
}

/* Drains, unprepares, and closes the waveOut device owned by the frontend. */
static void app_audio_shutdown(AppState *app)
{
    AudioState *audio = &app->audio;

    if (audio->device == NULL)
    {
        audio->enabled = false;
        return;
    }

    waveOutReset(audio->device);
    for (size_t i = 0; i < APP_AUDIO_BUFFER_COUNT; ++i)
    {
        waveOutUnprepareHeader(audio->device, &audio->buffers[i].header, sizeof(audio->buffers[i].header));
    }
    waveOutClose(audio->device);
    audio->device = NULL;
    audio->enabled = false;
}

/* Normalizes printable ASCII for Spectrum text entry so host uppercase letters
   still press the base Spectrum key while punctuation is preserved as-is. */
static int app_normalize_text_char(int ch)
{
    if (ch >= 'A' && ch <= 'Z')
    {
        return 'a' + (ch - 'A');
    }
    return ch;
}

/* Returns a fixed Spectrum key code for non-text keys whose host bindings
   should not depend on the active keyboard layout. */
static int app_lookup_special_key(UINT vk)
{
    for (size_t i = 0; i < sizeof(SPECIAL_KEY_MAP) / sizeof(SPECIAL_KEY_MAP[0]); ++i)
    {
        if (SPECIAL_KEY_MAP[i].vk == vk)
        {
            return SPECIAL_KEY_MAP[i].code;
        }
    }
    return 0;
}

/* Resolves plain alpha-numeric host keys to their Spectrum counterparts when
   Windows does not translate them into a printable ASCII character. */
static int app_lookup_fallback_key(UINT vk)
{
    if (vk >= 'A' && vk <= 'Z')
    {
        return 'a' + (int)(vk - 'A');
    }
    if (vk >= '0' && vk <= '9')
    {
        return (int)vk;
    }
    if (vk == VK_SPACE)
    {
        return ' ';
    }
    return 0;
}

/* Uses the active Windows keyboard layout to translate a key press into the
   printable ASCII character the user actually typed, such as `"` on UK Shift+2. */
static int app_translate_text_key(UINT vk, LPARAM lparam)
{
    BYTE keyboard_state[256];
    WCHAR translated[4];
    HKL layout;
    UINT scan_code;
    int count;

    if (!GetKeyboardState(keyboard_state))
    {
        return 0;
    }

    layout = GetKeyboardLayout(0);
    scan_code = (UINT)((lparam >> 16) & 0xFF);
    count = ToUnicodeEx(vk, scan_code, keyboard_state, translated, 4, 0, layout);
    if (count == 1 && translated[0] > 0 && translated[0] <= 0x7F)
    {
        return app_normalize_text_char((int)translated[0]);
    }
    return 0;
}

/* Maps a Win32 key-down event to the Spectrum key code that should remain held
   until the corresponding host key-up arrives. */
static int app_resolve_key_down(WPARAM wparam, LPARAM lparam)
{
    UINT vk = (UINT)wparam;
    int special = app_lookup_special_key(vk);
    int translated;

    if (special != 0)
    {
        return special;
    }

    if ((GetKeyState(VK_CONTROL) & 0x8000) == 0)
    {
        translated = app_translate_text_key(vk, lparam);
        if (translated != 0)
        {
            return translated;
        }
    }

    return app_lookup_fallback_key(vk);
}

/* Converts internal auto-type text into the limited ASCII subset needed by
   the tape autoload command queue. */
static int app_autotype_translate_char(WCHAR ch)
{
    if (ch == L'\r' || ch == L'\n')
    {
        return 0x0D;
    }
    if (ch == L'\t')
    {
        return ' ';
    }
    if (ch >= 0x20 && ch <= 0x7E)
    {
        return app_normalize_text_char((int)ch);
    }
    return 0;
}

/* Clears any pending auto-type command and releases any injected key that is
   still being held across frames. */
static void app_autotype_clear(AppState *app)
{
    if (app->auto_type.active_key_code != 0)
    {
        if (app->machine_kind == APP_MACHINE_NEXT)
        {
            next_machine_key_up(&app->next, app->auto_type.active_key_code);
        }
        else
        {
            spectrum_key_up(&app->spec, app->auto_type.active_key_code);
        }
    }
    app->auto_type.length = 0;
    app->auto_type.position = 0;
    app->auto_type.cooldown_frames = 0;
    app->auto_type.hold_frames = 0;
    app->auto_type.active_key_code = 0;
    app->tape_autoplay_pending = false;
    if (app->next.initialized && app->next_nexload.active_key_code == -1)
    {
        next_machine_key_up(&app->next, 1);
        next_machine_key_up(&app->next, ' ');
    }
    else if (app->next_nexload.active_key_code != 0 && app->next.initialized)
    {
        next_machine_key_up(&app->next, app->next_nexload.active_key_code);
    }
    app->next_nexload.active_key_code = 0;
    app->next_nexload.active = false;
    free(app->next_nexload.snx_data);
    app->next_nexload.snx_data = NULL;
    app->next_nexload.snx_size = 0;
}

/* Releases every currently held Spectrum key, for example after the emulator
   window loses focus while the user is still holding host keys down. */
static void app_release_all_keys(AppState *app)
{
    for (size_t i = 0; i < sizeof(app->active_key_codes) / sizeof(app->active_key_codes[0]); ++i)
    {
        if (app->active_key_codes[i] != 0)
        {
            if (app->machine_kind == APP_MACHINE_NEXT)
            {
                next_machine_key_up(&app->next, app->active_key_codes[i]);
            }
            else
            {
                spectrum_key_up(&app->spec, app->active_key_codes[i]);
            }
            app->active_key_codes[i] = 0;
        }
    }
    app->controller.keyboard_joystick_mask = 0;
    app_apply_joystick_mask(app);
}

/* ROM loaders execute in the small entry ranges trapped by the core; custom
   loaders execute from RAM. Other ROM reads are normally keyboard scanning
   and must not keep fast tape playback alive while a program waits for input. */
static bool app_tape_read_is_loader(const AppState *app)
{
    const uint16_t pc = app->spec.machine.cpu.pc;
    return pc >= 0x4000u ||
           (pc >= 0x0500u && pc < 0x0600u) ||
           (pc >= 0x0100u && pc < 0x0130u);
}

/* Samples the inserted tape image at the current emulated t-state so ULA
   reads can see the waveform on EAR bit 6. */
static bool app_tape_input_callback(void *user_data, uint64_t tick_count)
{
    AppState *app = (AppState *)user_data;
    if (app == NULL)
    {
        return false;
    }
    if (app->tape.playing)
    {
        if (app_tape_read_is_loader(app))
        {
            app->tape_input_seen = true;
            if (app->tape_input_reads_this_frame < UINT32_MAX)
            {
                app->tape_input_reads_this_frame++;
            }
        }
    }
    return tape_input_level(&app->tape, tick_count);
}

/* Fast-traps the standard ROM tape loader when a TAP/TZX/PZX block can be
   injected directly instead of being edge-timed through the EAR bit. */
static bool app_tape_fast_load_trap(void *user_data, void *machine)
{
    AppState *app = (AppState *)user_data;
    const bool loaded = tape_try_fast_load(&app->tape, (zx_t *)machine);
    if (loaded)
    {
        app->tape_input_seen = true;
        app->tape_input_reads_this_frame = APP_TAPE_LOADER_ACTIVE_READS;
        app->tape_loader_idle_frames = 0;
        /* A later BASIC LOAD may invoke the ROM trap after an inter-block
           auto-stop. Re-arm completion detection now that playback resumed. */
        app->tape_auto_stop_armed =
            app->fast_tape_loading_enabled && app->tape.playing;
    }
    return loaded;
}

/* Queues a short ROM-facing command sequence, such as the tape autoload
   keystrokes, for paced injection over later emulator frames. */
static bool app_start_autotype(AppState *app, const WCHAR *text)
{
    bool queued = false;

    app_release_all_keys(app);
    app_autotype_clear(app);

    for (size_t i = 0; text[i] != L'\0'; ++i)
    {
        int key_code;
        if (text[i] == L'\r' && text[i + 1] == L'\n')
        {
            continue;
        }

        key_code = app_autotype_translate_char(text[i]);
        if (key_code == 0)
        {
            continue;
        }
        if (app->auto_type.length >= sizeof(app->auto_type.buffer) - 1)
        {
            break;
        }

        app->auto_type.buffer[app->auto_type.length++] = (char)key_code;
        queued = true;
    }

    return queued;
}

static int app_tzx_select_callback(
    void *user_data,
    const char *const *descriptions,
    size_t count)
{
    AppTzxSelectRequest request;
    request.descriptions = descriptions;
    request.count = count;
    request.selection = -1;
    SendMessageA(
        (HWND)user_data,
        APP_MSG_TZX_SELECT_REQUEST,
        0,
        (LPARAM)&request);
    return request.selection;
}

/* Single completion path for a tape load job: hands ownership of the job to
   the UI thread message queue or, when the window is already gone and no
   handler can ever run, finalizes the job here. The completion handler frees
   the job and clears the in-flight flag in every handled case. */
static bool app_post_tape_load_complete(AppTapeLoadJob *job)
{
    if (PostMessageA(job->hwnd, APP_MSG_TAPE_LOAD_COMPLETE, 0, (LPARAM)job))
    {
        return true;
    }
    /* The window was destroyed before the worker finished: the message queue
       is gone, so free the job here. tape_discard is idempotent, so this is
       safe whether or not a failed load already discarded the media. */
    tape_discard(&job->tape);
    free(job);
    return false;
}

/* Single completion path for a snapshot load job, mirroring the tape worker.
   On a failed load the worker has already freed the decoded buffer. */
static bool app_post_snapshot_load_complete(AppSnapshotLoadJob *job)
{
    if (PostMessageA(job->hwnd, APP_MSG_SNAPSHOT_LOAD_COMPLETE, 0, (LPARAM)job))
    {
        return true;
    }
    free(job->data);
    free(job);
    return false;
}

/* Drains pending tape/snapshot load completion messages so their handlers can
   free the jobs and clear the in-flight flags, then clears both flags for any
   worker that could not post its completion. Must run on the UI thread while
   the main window is still alive or the handlers cannot be dispatched. */
static void app_drain_load_completions(AppState *app)
{
    /* Filtered peeks remove only the completion messages themselves;
       unrelated queued input is left alone instead of being dropped. */
    static const UINT completion_messages[] = {
        APP_MSG_TAPE_LOAD_COMPLETE,
        APP_MSG_SNAPSHOT_LOAD_COMPLETE
    };
    for (size_t i = 0; i < sizeof(completion_messages) / sizeof(completion_messages[0]); ++i)
    {
        MSG drain_msg;
        while (PeekMessageA(&drain_msg, NULL,
                            completion_messages[i], completion_messages[i], PM_REMOVE))
        {
            DispatchMessageA(&drain_msg);
        }
    }
    app->tape_load_in_progress = false;
    app->snapshot_load_in_progress = false;
}

/* Runs tape file I/O and decode work away from the window thread so opening
   larger TAP/TZX/PZX files does not stall input or trigger the busy cursor. */
static DWORD WINAPI app_tape_load_worker(void *param)
{
    AppTapeLoadJob *job = (AppTapeLoadJob *)param;
    TapeLoadOptions options = {app_tzx_select_callback, job->hwnd};

    tape_init(&job->tape);
    if (job->data != NULL)
    {
        job->ok = tape_load_data_with_options(
            &job->tape,
            job->data,
            job->data_size,
            job->path,
            job->tick_hz,
            job->error,
            sizeof(job->error),
            &options);
        free(job->data);
        job->data = NULL;
    }
    else
    {
        job->ok = tape_load_file_with_options(
            &job->tape,
            job->path,
            job->tick_hz,
            job->error,
            sizeof(job->error),
            &options);
    }
    /* A failed load discards the decoded tape data here but keeps the job
       struct (ok=false) alive so the completion handler that follows always
       has an owner to free and an in-flight flag to clear. */
    if (!job->ok)
    {
        tape_discard(&job->tape);
    }
    app_post_tape_load_complete(job);
    return 0;
}

/* Runs snapshot file I/O and model detection away from the window thread so
   loading larger snapshot files does not stall painting or input. */
static DWORD WINAPI app_snapshot_load_worker(void *param)
{
    AppSnapshotLoadJob *job = (AppSnapshotLoadJob *)param;
    const char *extension = strrchr(job->path, '.');

    if (extension != NULL && _stricmp(extension, ".sna") == 0)
    {
        job->format = APP_SNAPSHOT_FORMAT_SNA;
    }
    else if (extension != NULL && _stricmp(extension, ".szx") == 0)
    {
        job->format = APP_SNAPSHOT_FORMAT_SZX;
    }
    else
    {
        job->format = APP_SNAPSHOT_FORMAT_Z80;
    }

    if (job->data == NULL)
    {
        job->ok = app_read_file_all(
            job->path,
            &job->data,
            &job->size,
            job->error,
            sizeof(job->error),
            "snapshot");
    }
    else
    {
        job->ok = true;
    }
    if (job->ok)
    {
        bool detected;
        const char *format_name;
        if (job->format == APP_SNAPSHOT_FORMAT_SNA)
        {
            detected = spectrum_detect_snapshot_sna_model_data(job->data, job->size, &job->model);
            format_name = "sna";
        }
        else if (job->format == APP_SNAPSHOT_FORMAT_SZX)
        {
            detected = spectrum_detect_snapshot_szx_model_data(job->data, job->size, &job->model);
            format_name = "szx";
        }
        else
        {
            detected = spectrum_detect_snapshot_model_data(job->data, job->size, &job->model);
            format_name = "z80";
        }
        if (!detected)
        {
            snprintf(
                job->error,
                sizeof(job->error),
                "Unsupported or corrupt .%s snapshot: %s",
                format_name,
                job->path);
            job->ok = false;
        }
    }
    /* Keep the job struct (ok=false) for the completion handler to free, but
       drop the decoded buffer here on failure. */
    if (!job->ok)
    {
        free(job->data);
        job->data = NULL;
    }
    app_post_snapshot_load_complete(job);
    return 0;
}

/* Starts an asynchronous tape decode job and returns immediately so the UI
   thread can keep pumping messages while file loading happens in the background. */
static bool app_load_tape_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size)
{
    AppTapeLoadJob *job;
    HANDLE thread_handle;

    if (app->tape_load_in_progress || app->snapshot_load_in_progress)
    {
        snprintf(error_buffer, error_buffer_size, "A tape or snapshot is already loading.");
        return false;
    }

    job = (AppTapeLoadJob *)calloc(1, sizeof(*job));
    if (job == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while starting tape load.");
        return false;
    }

    job->hwnd = hwnd;
    job->tick_hz = app->machine_kind == APP_MACHINE_NEXT ? 3500000 : (uint32_t)app->spec.machine.freq_hz;
    job->assume_128k = assume_128k;
    snprintf(job->path, sizeof(job->path), "%s", path);
    snprintf(job->source_path, sizeof(job->source_path), "%s", path);

    /* Set the in-flight flag before the worker can run so a completion the
       worker posts is always matched by a handler that clears the flag. */
    app->tape_load_in_progress = true;
    thread_handle = CreateThread(NULL, 0, app_tape_load_worker, job, 0, NULL);
    if (thread_handle == NULL)
    {
        app->tape_load_in_progress = false;
        free(job);
        snprintf(error_buffer, error_buffer_size, "Could not create tape loading thread.");
        return false;
    }

    CloseHandle(thread_handle);
    return true;
}

static bool app_load_tape_data(
    HWND hwnd,
    AppState *app,
    uint8_t *data,
    size_t data_size,
    const char *entry_name,
    const char *source_path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size)
{
    AppTapeLoadJob *job;
    HANDLE thread_handle;

    if (app->tape_load_in_progress || app->snapshot_load_in_progress)
    {
        snprintf(error_buffer, error_buffer_size, "A tape or snapshot is already loading.");
        return false;
    }
    job = (AppTapeLoadJob *)calloc(1, sizeof(*job));
    if (job == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while starting tape load.");
        return false;
    }
    job->hwnd = hwnd;
    job->tick_hz = app->machine_kind == APP_MACHINE_NEXT ? 3500000 : (uint32_t)app->spec.machine.freq_hz;
    job->assume_128k = assume_128k;
    job->data = data;
    job->data_size = data_size;
    snprintf(job->path, sizeof(job->path), "%s", entry_name);
    snprintf(job->source_path, sizeof(job->source_path), "%s", source_path);

    app->tape_load_in_progress = true;
    thread_handle = CreateThread(NULL, 0, app_tape_load_worker, job, 0, NULL);
    if (thread_handle == NULL)
    {
        app->tape_load_in_progress = false;
        free(job);
        snprintf(error_buffer, error_buffer_size, "Could not create tape loading thread.");
        return false;
    }
    CloseHandle(thread_handle);
    return true;
}

static bool app_confirm_discard_disk_changes(HWND hwnd, AppState *app, const char *action)
{
    char message[384];
    char error_buffer[256];
    int result;
    if (app == NULL) return true;
    if (app->disk.inserted && app->disk.dirty)
    {
        snprintf(message, sizeof(message),
            "The inserted disk has changed.\n\nSave it to\n%s\nbefore %s?",
            app->disk.path, action);
        result = MessageBoxA(hwnd, message, "Unsaved Disk Changes",
            MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
        if (result == IDCANCEL) return false;
        if (result == IDYES && !dsk_save_file(&app->disk, error_buffer, sizeof(error_buffer)))
        {
            app_show_error(error_buffer);
            return false;
        }
    }
    if (app->disk2.inserted && app->disk2.dirty)
    {
        snprintf(message, sizeof(message),
            "Drive 2 has changed.\n\nSave it to\n%s\nbefore %s?",
            app->disk2.path, action);
        result = MessageBoxA(hwnd, message, "Unsaved Drive 2 Changes",
            MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
        if (result == IDCANCEL) return false;
        if (result == IDYES && !dsk_save_file(&app->disk2, error_buffer, sizeof(error_buffer)))
        {
            app_show_error(error_buffer);
            return false;
        }
    }
    return true;
}

static const char *app_disk_required_rom(const RomSelection *roms, DskInterface controller)
{
    switch (controller)
    {
    case DSK_INTERFACE_MGT:
        return roms->has_plusd_rom || roms->has_disciple_rom ? NULL : "plusd.rom or disciple.rom";
    case DSK_INTERFACE_BETA:
        return roms->has_beta_rom ? NULL : "trdos.rom";
    case DSK_INTERFACE_DIDAKTIK:
        return roms->has_didaktik_rom ? NULL : "didaktik80.rom";
    case DSK_INTERFACE_OPUS:
        return roms->has_opus_rom ? NULL : "opus.rom";
    case DSK_INTERFACE_PLUS3:
        return app_rom_set_is_available(&roms->rom_plus3) ? NULL : "plus3.rom";
    }
    return NULL;
}

/* Mounts drive 1 on a compatible classic model. */
static bool app_insert_loaded_disk(
    HWND hwnd,
    AppState *app,
    DskImage *loaded,
    const char *recent_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    SpectrumModel model = app->spec.model;
    const char *required_rom = app_disk_required_rom(&app->roms, loaded->controller);

    if (required_rom != NULL)
    {
        snprintf(error_buffer, error_buffer_size, "This floppy image requires %s.", required_rom);
        dsk_discard(loaded);
        return false;
    }
    if (loaded->controller == DSK_INTERFACE_PLUS3)
    {
        model = SPECTRUM_MODEL_PLUS3;
    }
    else if (app->spec.model == SPECTRUM_MODEL_PLUS3 ||
             app->spec.model == SPECTRUM_MODEL_PLUS2A ||
             !app_disk_controller_available(&app->spec, loaded->controller))
    {
        model = app_rom_set_is_available(&app->roms.rom_128k)
                    ? SPECTRUM_MODEL_128K : SPECTRUM_MODEL_48K;
    }
    if (app->machine_kind == APP_MACHINE_NEXT &&
        MessageBoxA(hwnd, "Open this floppy image on a compatible classic Spectrum?",
                    "Open floppy image", MB_YESNO | MB_ICONQUESTION) != IDYES)
    {
        dsk_discard(loaded);
        return true;
    }
    if (app->machine_kind == APP_MACHINE_NEXT || app->spec.model != model)
    {
        app_switch_model(hwnd, app, model);
        if (app->machine_kind != APP_MACHINE_CLASSIC || app->spec.model != model)
        {
            snprintf(error_buffer, error_buffer_size, "Could not switch to the required Spectrum model.");
            dsk_discard(loaded);
            return false;
        }
    }

    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    app_stop_tape(app);
    app_select_disk_controller(&app->spec.machine, loaded->controller, app->disciple_interface,
                               app->spec.interface1_rom_loaded);
    dsk_discard(&app->disk);
    app->disk = *loaded;
    dsk_init(loaded);
    spectrum_notify_disk_changed(&app->spec);
    spectrum_reset(&app->spec);
    app_sync_tape_stop_mode(app);
    tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
    if (app->disk.controller == DSK_INTERFACE_PLUS3 && app_start_autotype(app, L"\r"))
    {
        app->auto_type.cooldown_frames = APP_AUTOTYPE_BOOT_DELAY_FRAMES;
    }

    app_update_title(hwnd, &app->spec);
    app_update_model_menu(hwnd, app->spec.model);
    app_update_microdrive_menu(hwnd, app);
    app_update_disk_menu(hwnd, true, !app->disk.source_read_only);
    app_debug_machine_changed(app);
    app_add_recent_media(app, recent_path);
    app_rewind_clear(app);
    InvalidateRect(hwnd, NULL, FALSE);
    return true;
}

static bool app_load_disk_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    DskImage loaded;
    dsk_init(&loaded);
    if (!dsk_load_file(&loaded, path, error_buffer, error_buffer_size))
    {
        return false;
    }
    return app_insert_loaded_disk(
        hwnd,
        app,
        &loaded,
        path,
        error_buffer,
        error_buffer_size);
}

static bool app_load_disk_data(
    HWND hwnd,
    AppState *app,
    const uint8_t *data,
    size_t data_size,
    const char *display_path,
    const char *recent_path,
    bool source_read_only,
    char *error_buffer,
    size_t error_buffer_size)
{
    DskImage loaded;
    dsk_init(&loaded);
    if (!dsk_load_named_data(&loaded, data, data_size, display_path, error_buffer, error_buffer_size))
    {
        return false;
    }
    loaded.source_read_only |= source_read_only;
    snprintf(loaded.path, sizeof(loaded.path), "%s", display_path);
    return app_insert_loaded_disk(
        hwnd,
        app,
        &loaded,
        recent_path,
        error_buffer,
        error_buffer_size);
}

static void app_eject_disk(HWND hwnd, AppState *app)
{
    dsk_discard(&app->disk);
    spectrum_notify_disk_changed(&app->spec);
    app_apply_mgt_interface(app);
    app_update_disk_menu(hwnd, false, false);
}

static bool app_confirm_microdrive_changes(
    HWND hwnd,
    AppState *app,
    uint8_t drive,
    const char *action)
{
    MicrodriveCartridge *cartridge;
    char message[384];
    char error_buffer[320];
    int result;

    if (app == NULL || drive >= MICRODRIVE_COUNT)
    {
        return false;
    }
    cartridge = &app->microdrives.drives[drive];
    if (!cartridge->inserted || !cartridge->dirty)
    {
        return true;
    }
    snprintf(
        message,
        sizeof(message),
        "The cartridge in Microdrive %u has changed.\n\nSave it to\n%s\nbefore %s?",
        (unsigned)drive + 1,
        cartridge->path,
        action);
    result = MessageBoxA(
        hwnd,
        message,
        "Unsaved Microdrive Changes",
        MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
    if (result == IDCANCEL)
    {
        return false;
    }
    if (result == IDYES &&
        !microdrive_save(
            &app->microdrives,
            drive,
            error_buffer,
            sizeof(error_buffer)))
    {
        app_show_error(error_buffer);
        return false;
    }
    return true;
}

static bool app_confirm_all_microdrive_changes(
    HWND hwnd,
    AppState *app,
    const char *action)
{
    for (uint8_t drive = 0; drive < MICRODRIVE_COUNT; ++drive)
    {
        if (!app_confirm_microdrive_changes(hwnd, app, drive, action))
        {
            return false;
        }
    }
    return true;
}

static bool app_insert_loaded_microdrive(
    HWND hwnd,
    AppState *app,
    MicrodriveBank *loaded,
    int requested_drive,
    const char *recent_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    SpectrumModel interface_model;
    const RomSet *set;
    int drive = requested_drive;

    if (!app->roms.has_interface1_rom)
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "Interface 1 ROM is not available. Place Interface1-v2.rom in the roms folder.");
        microdrive_bank_discard(loaded);
        return false;
    }
    if (drive < 0)
    {
        drive = microdrive_first_empty(&app->microdrives);
    }
    if (drive < 0 || drive >= MICRODRIVE_COUNT)
    {
        snprintf(error_buffer, error_buffer_size, "Both Microdrives already contain cartridges.");
        microdrive_bank_discard(loaded);
        return false;
    }
    if (!app_confirm_microdrive_changes(
            hwnd,
            app,
            (uint8_t)drive,
            "inserting another cartridge"))
    {
        microdrive_bank_discard(loaded);
        return true;
    }

    if (app->spec.model == SPECTRUM_MODEL_PLUS2A ||
        app->spec.model == SPECTRUM_MODEL_PLUS3)
    {
        interface_model = app_rom_set_is_available(&app->roms.rom_48k)
                              ? SPECTRUM_MODEL_48K
                              : SPECTRUM_MODEL_128K;
        set = app_rom_set_for_model_const(&app->roms, interface_model);
        if (!app_load_model_roms(
                app,
                interface_model,
                set,
                error_buffer,
                error_buffer_size))
        {
            microdrive_bank_discard(loaded);
            return false;
        }
        app_save_model(interface_model);
        app_update_title(hwnd, &app->spec);
        app_update_model_menu(hwnd, app->spec.model);
        app_debug_machine_changed(app);
    }

    microdrive_eject(&app->microdrives, (uint8_t)drive);
    app->microdrives.drives[drive] = loaded->drives[0];
    memset(&loaded->drives[0], 0, sizeof(loaded->drives[0]));
    microdrive_bank_discard(loaded);
    app_update_microdrive_menu(hwnd, app);
    app_add_recent_media(app, recent_path);
    return true;
}

static bool app_load_microdrive_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    int requested_drive,
    char *error_buffer,
    size_t error_buffer_size)
{
    MicrodriveBank loaded;
    microdrive_bank_init(&loaded);
    if (!microdrive_load_file(
            &loaded,
            0,
            path,
            error_buffer,
            error_buffer_size))
    {
        return false;
    }
    return app_insert_loaded_microdrive(
        hwnd,
        app,
        &loaded,
        requested_drive,
        path,
        error_buffer,
        error_buffer_size);
}

static bool app_load_microdrive_data(
    HWND hwnd,
    AppState *app,
    const uint8_t *data,
    size_t data_size,
    const char *display_path,
    const char *recent_path,
    int requested_drive,
    char *error_buffer,
    size_t error_buffer_size)
{
    MicrodriveBank loaded;
    microdrive_bank_init(&loaded);
    if (!microdrive_load_data(
            &loaded,
            0,
            data,
            data_size,
            display_path,
            true,
            error_buffer,
            error_buffer_size))
    {
        return false;
    }
    return app_insert_loaded_microdrive(
        hwnd,
        app,
        &loaded,
        requested_drive,
        recent_path,
        error_buffer,
        error_buffer_size);
}

static bool app_create_microdrive_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    uint8_t drive,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (!app->roms.has_interface1_rom ||
        app->spec.model == SPECTRUM_MODEL_PLUS2A ||
        app->spec.model == SPECTRUM_MODEL_PLUS3)
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "Interface 1 is available on the 48K, 128K, and +2 models.");
        return false;
    }
    if (drive >= MICRODRIVE_COUNT)
    {
        snprintf(error_buffer, error_buffer_size, "Invalid Microdrive number.");
        return false;
    }
    if (!app_confirm_microdrive_changes(
            hwnd,
            app,
            drive,
            "creating a new cartridge"))
    {
        return true;
    }
    if (!microdrive_create_file(
            &app->microdrives,
            drive,
            path,
            error_buffer,
            error_buffer_size))
    {
        return false;
    }
    app_update_microdrive_menu(hwnd, app);
    app_add_recent_media(app, path);
    return true;
}

static void app_eject_microdrive(HWND hwnd, AppState *app, uint8_t drive)
{
    if (drive >= MICRODRIVE_COUNT ||
        !app_confirm_microdrive_changes(
            hwnd,
            app,
            drive,
            "ejecting it"))
    {
        return;
    }
    microdrive_eject(&app->microdrives, drive);
    app_update_microdrive_menu(hwnd, app);
}

/* Starts an asynchronous snapshot file read/validation job and returns
   immediately so the UI thread stays responsive while disk work completes. */
static bool app_load_snapshot_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    AppSnapshotLoadJob *job;
    HANDLE thread_handle;

    if (app->snapshot_load_in_progress || app->tape_load_in_progress)
    {
        snprintf(error_buffer, error_buffer_size, "A tape or snapshot is already loading.");
        return false;
    }

    job = (AppSnapshotLoadJob *)calloc(1, sizeof(*job));
    if (job == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while starting snapshot load.");
        return false;
    }
    job->hwnd = hwnd;
    snprintf(job->path, sizeof(job->path), "%s", path);
    snprintf(job->source_path, sizeof(job->source_path), "%s", path);

    /* Set the in-flight flag before the worker can run so a completion the
       worker posts is always matched by a handler that clears the flag. */
    app->snapshot_load_in_progress = true;
    thread_handle = CreateThread(NULL, 0, app_snapshot_load_worker, job, 0, NULL);
    if (thread_handle == NULL)
    {
        app->snapshot_load_in_progress = false;
        free(job);
        snprintf(error_buffer, error_buffer_size, "Could not create snapshot loading thread.");
        return false;
    }

    CloseHandle(thread_handle);
    return true;
}

static bool app_load_snapshot_data(
    HWND hwnd,
    AppState *app,
    uint8_t *data,
    size_t data_size,
    const char *entry_name,
    const char *source_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    AppSnapshotLoadJob *job;
    HANDLE thread_handle;

    if (app->snapshot_load_in_progress || app->tape_load_in_progress)
    {
        snprintf(error_buffer, error_buffer_size, "A tape or snapshot is already loading.");
        return false;
    }
    job = (AppSnapshotLoadJob *)calloc(1, sizeof(*job));
    if (job == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory while starting snapshot load.");
        return false;
    }
    job->hwnd = hwnd;
    job->data = data;
    job->size = data_size;
    snprintf(job->path, sizeof(job->path), "%s", entry_name);
    snprintf(job->source_path, sizeof(job->source_path), "%s", source_path);

    app->snapshot_load_in_progress = true;
    thread_handle = CreateThread(NULL, 0, app_snapshot_load_worker, job, 0, NULL);
    if (thread_handle == NULL)
    {
        app->snapshot_load_in_progress = false;
        free(job);
        snprintf(error_buffer, error_buffer_size, "Could not create snapshot loading thread.");
        return false;
    }
    CloseHandle(thread_handle);
    return true;
}

static bool app_is_supported_media_name(const char *name)
{
    const char *extension = name != NULL ? strrchr(name, '.') : NULL;
    return extension != NULL &&
           (_stricmp(extension, ".nex") == 0 ||
            _stricmp(extension, ".snx") == 0 ||
            _stricmp(extension, ".tap") == 0 ||
            _stricmp(extension, ".tzx") == 0 ||
            _stricmp(extension, ".pzx") == 0 ||
            (_stricmp(extension, ".mdr") == 0 || _stricmp(extension, ".rmd") == 0) ||
            _stricmp(extension, ".dsk") == 0 ||
            _stricmp(extension, ".mgt") == 0 ||
            _stricmp(extension, ".img") == 0 ||
            _stricmp(extension, ".d40") == 0 ||
            _stricmp(extension, ".d80") == 0 ||
            _stricmp(extension, ".trd") == 0 ||
            _stricmp(extension, ".scl") == 0 ||
            _stricmp(extension, ".sad") == 0 ||
            _stricmp(extension, ".sdf") == 0 ||
            _stricmp(extension, ".opd") == 0 ||
            _stricmp(extension, ".opu") == 0 ||
            _stricmp(extension, ".fdi") == 0 ||
            _stricmp(extension, ".udi") == 0 ||
            _stricmp(extension, ".td0") == 0 ||
            _stricmp(extension, ".scr") == 0 ||
            _stricmp(extension, ".z80") == 0 ||
            _stricmp(extension, ".sna") == 0 ||
            _stricmp(extension, ".szx") == 0);
}

static void app_zip_entry_short_name(
    char *output,
    size_t output_size,
    const char *name)
{
    const size_t name_length = strlen(name);
    if (output_size == 0)
    {
        return;
    }
    if (name_length < output_size)
    {
        memcpy(output, name, name_length + 1);
        return;
    }
    if (output_size <= 4)
    {
        memcpy(output, name + name_length - (output_size - 1), output_size - 1);
        output[output_size - 1] = '\0';
        return;
    }
    memcpy(output, "...", 3);
    memcpy(
        output + 3,
        name + name_length - (output_size - 4),
        output_size - 4);
    output[output_size - 1] = '\0';
}

static int app_choose_zip_entry(
    HWND hwnd,
    const ZipArchive *archive,
    const size_t *matches,
    size_t match_count)
{
    HMENU menu;
    RECT window_rect;
    UINT command;
    int x;
    int y;

    if (match_count == 1)
    {
        return 0;
    }
    menu = CreatePopupMenu();
    if (menu == NULL)
    {
        return -2;
    }
    AppendMenuA(menu, MF_STRING | MF_DISABLED, 0, "Choose a file from the ZIP archive:");
    AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
    for (size_t index = 0; index < match_count; ++index)
    {
        const char *name = archive->entries[matches[index]].name;
        char short_name[ZIP_ENTRY_NAME_CAPACITY];
        char label[ZIP_ENTRY_NAME_CAPACITY * 2];
        size_t output = 0;
        app_zip_entry_short_name(short_name, sizeof(short_name), name);
        for (size_t input = 0; short_name[input] != '\0' && output + 2 < sizeof(label); ++input)
        {
            if (short_name[input] == '&')
            {
                label[output++] = '&';
            }
            label[output++] = short_name[input];
        }
        label[output] = '\0';
        AppendMenuA(menu, MF_STRING, (UINT_PTR)(index + 1), label);
    }
    GetWindowRect(hwnd, &window_rect);
    x = (window_rect.left + window_rect.right) / 2;
    y = (window_rect.top + window_rect.bottom) / 2;
    SetForegroundWindow(hwnd);
    command = TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN,
        x,
        y,
        0,
        hwnd,
        NULL);
    DestroyMenu(menu);
    return command == 0 ? -1 : (int)command - 1;
}

static bool app_tape_assume_128k(
    const AppState *app,
    const char *extension,
    bool requested_128k)
{
    if (extension != NULL && _stricmp(extension, ".tap") == 0)
    {
        return app->spec.model != SPECTRUM_MODEL_48K;
    }
    return requested_128k;
}

static bool app_is_disk_extension(const char *extension)
{
    return extension != NULL &&
           (_stricmp(extension, ".dsk") == 0 ||
            _stricmp(extension, ".mgt") == 0 ||
            _stricmp(extension, ".img") == 0 ||
            _stricmp(extension, ".d40") == 0 ||
            _stricmp(extension, ".d80") == 0 ||
            _stricmp(extension, ".trd") == 0 ||
            _stricmp(extension, ".scl") == 0 ||
            _stricmp(extension, ".sad") == 0 ||
            _stricmp(extension, ".sdf") == 0 ||
            _stricmp(extension, ".opd") == 0 ||
            _stricmp(extension, ".opu") == 0 ||
            _stricmp(extension, ".fdi") == 0 ||
            _stricmp(extension, ".udi") == 0 ||
            _stricmp(extension, ".td0") == 0);
}

static bool app_is_tape_extension(const char *extension)
{
    return extension != NULL &&
           (_stricmp(extension, ".tap") == 0 ||
            _stricmp(extension, ".tzx") == 0 ||
            _stricmp(extension, ".pzx") == 0);
}

/* Classic media belongs to the Sinclair machine, so opening it while the Next
   is running switches back to the last Sinclair model first. */
static bool app_leave_next(
    HWND hwnd,
    AppState *app,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (app->machine_kind != APP_MACHINE_NEXT)
        return true;
    app_switch_model(hwnd, app, app->spec.model);
    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        snprintf(error_buffer, error_buffer_size,
                 "Could not switch to the %s to open this file.", app_model_name(app->spec.model));
        return false;
    }
    return true;
}

static bool app_load_host_snx(HWND hwnd, AppState *app, const uint8_t *data,
                              size_t size, const char *recent_path,
                              char *error_buffer, size_t error_buffer_size)
{
    if ((!app->next.initialized &&
         !app_prepare_next(app, false, error_buffer, error_buffer_size)) ||
        !next_machine_load_snx_data(&app->next, data, size, error_buffer, error_buffer_size))
        return false;
    next_machine_render_frame(&app->next);
    app_activate_next(hwnd, app);
    app_debug_machine_changed(app);
    app_add_recent_media(app, recent_path);
    return true;
}

static bool app_load_zip_file(
    HWND hwnd,
    AppState *app,
    const char *path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size)
{
    ZipArchive archive;
    size_t *matches = NULL;
    size_t match_count = 0;
    int choice;
    size_t entry_index;
    char entry_name[ZIP_ENTRY_NAME_CAPACITY];
    char display_path[MAX_PATH];
    const char *extension;
    uint8_t *data = NULL;
    size_t data_size = 0;
    bool loaded = false;

    zip_init(&archive);
    if (!zip_open_file(&archive, path, error_buffer, error_buffer_size))
    {
        return false;
    }
    matches = (size_t *)malloc(archive.entry_count * sizeof(*matches));
    if (archive.entry_count != 0 && matches == NULL)
    {
        zip_discard(&archive);
        snprintf(error_buffer, error_buffer_size, "Out of memory while scanning ZIP archive.");
        return false;
    }
    for (size_t index = 0; index < archive.entry_count; ++index)
    {
        if (!archive.entries[index].is_directory &&
            app_is_supported_media_name(archive.entries[index].name))
        {
            matches[match_count++] = index;
        }
    }
    if (match_count == 0)
    {
        free(matches);
        zip_discard(&archive);
        snprintf(
            error_buffer,
            error_buffer_size,
            "The ZIP archive contains no supported ZX Spectrum media files.");
        return false;
    }
    choice = app_choose_zip_entry(hwnd, &archive, matches, match_count);
    if (choice == -1)
    {
        free(matches);
        zip_discard(&archive);
        return true;
    }
    if (choice < 0 || (size_t)choice >= match_count)
    {
        free(matches);
        zip_discard(&archive);
        snprintf(error_buffer, error_buffer_size, "Could not create the ZIP file selection menu.");
        return false;
    }
    entry_index = matches[choice];
    app_zip_entry_short_name(
        entry_name,
        sizeof(entry_name),
        archive.entries[entry_index].name);
    free(matches);
    if (!zip_extract_entry(
            &archive,
            entry_index,
            &data,
            &data_size,
            error_buffer,
            error_buffer_size))
    {
        zip_discard(&archive);
        return false;
    }
    zip_discard(&archive);
    snprintf(display_path, sizeof(display_path), "%s > %s", path, entry_name);
    extension = strrchr(entry_name, '.');

    if (_stricmp(extension, ".snx") == 0)
    {
        loaded = app_load_host_snx(hwnd, app, data, data_size, path,
                                   error_buffer, error_buffer_size);
    }
    else if (_stricmp(extension, ".nex") == 0)
    {
        NextNexLoadResult result = {0};
        loaded = app_prepare_next(app, false, error_buffer, error_buffer_size) &&
                 next_machine_load_nex_data(&app->next, data, data_size, &result,
                                            error_buffer, error_buffer_size);
        if (loaded && !result.runnable)
        {
            snprintf(error_buffer, error_buffer_size,
                     "This NEX image has no runnable entry point.");
            loaded = false;
        }
        if (loaded)
        {
            app->next.loader_active = false;
            next_machine_render_frame(&app->next);
            app_activate_next(hwnd, app);
            app_add_recent_media(app, path);
        }
    }
    else if (!app_is_tape_extension(extension) && !app_is_disk_extension(extension) &&
             !app_leave_next(hwnd, app, error_buffer, error_buffer_size))
    {
        loaded = false;
    }
    else if (app_is_disk_extension(extension))
    {
        if (!app_confirm_discard_disk_changes(hwnd, app, "Insert another disk"))
        {
            loaded = true;
        }
        else
        {
            loaded = app_load_disk_data(
                hwnd,
                app,
                data,
                data_size,
                display_path,
                path,
                true,
                error_buffer,
                error_buffer_size);
        }
    }
    else if ((_stricmp(extension, ".mdr") == 0 || _stricmp(extension, ".rmd") == 0))
    {
        loaded = app_load_microdrive_data(
            hwnd,
            app,
            data,
            data_size,
            display_path,
            path,
            -1,
            error_buffer,
            error_buffer_size);
    }
    else if (_stricmp(extension, ".scr") == 0)
    {
        loaded = spectrum_load_screen_scr_data(
            &app->spec,
            data,
            data_size,
            error_buffer,
            error_buffer_size);
        if (loaded)
        {
            app_add_recent_media(app, path);
            app_rewind_clear(app);
            app_debug_machine_changed(app);
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    else if (app_is_tape_extension(extension))
    {
        loaded = app_load_tape_data(
            hwnd,
            app,
            data,
            data_size,
            entry_name,
            path,
            app_tape_assume_128k(app, extension, assume_128k),
            error_buffer,
            error_buffer_size);
        if (loaded)
        {
            data = NULL;
        }
    }
    else
    {
        loaded = app_load_snapshot_data(
            hwnd,
            app,
            data,
            data_size,
            entry_name,
            path,
            error_buffer,
            error_buffer_size);
        if (loaded)
        {
            data = NULL;
        }
    }
    free(data);
    return loaded;
}

static bool app_next_program_sd_path(
    const char *host_path, char *sd_path, size_t sd_path_size)
{
    char absolute[MAX_PATH];
    char directory[MAX_PATH];
    DWORD length = GetFullPathNameA(host_path, MAX_PATH, absolute, NULL);
    const char *relative = NULL;
    const char *file_name = strrchr(host_path, '\\');
    size_t output = 0;

    /* Explorer can start us in the game's directory. Match the actual
       folder card beside the executable, including apps and demos. */
    if (length > 0 && length < MAX_PATH &&
        app_get_module_file_name(directory, sizeof(directory)) &&
        app_parent_dir(directory))
    {
        size_t base = strlen(directory);
        if (_strnicmp(absolute, directory, base) == 0 &&
            _strnicmp(absolute + base, "\\sdcard\\", 8) == 0)
        {
            relative = absolute + base + 8;
        }
    }

    if (file_name == NULL)
        file_name = strrchr(host_path, '/');
    file_name = file_name != NULL ? file_name + 1 : host_path;
    if (relative == NULL && _stricmp(file_name, "pogie2.snx") == 0)
    {
        const char *pogie_path = "/games/next/pogie/pogie2.snx";
        if (strlen(pogie_path) + 1 > sd_path_size)
            return false;
        memcpy(sd_path, pogie_path, strlen(pogie_path) + 1);
        return true;
    }

    /* Also support the original extracted games collection. */
    for (const char *scan = host_path; relative == NULL && *scan != '\0'; ++scan)
    {
        if (_strnicmp(scan, "nex-corpus", 10) == 0)
        {
            relative = scan + 10;
            while (*relative == '\\' || *relative == '/')
                ++relative;
            if (_strnicmp(relative, "games", 5) != 0)
                return false;
            break;
        }
    }
    if (relative == NULL)
        return false;
    if (sd_path_size < 2)
        return false;
    sd_path[output++] = '/';
    while (*relative != '\0' && output + 1 < sd_path_size)
    {
        sd_path[output++] = *relative == '\\' ? '/' : *relative;
        ++relative;
    }
    if (*relative != '\0')
        return false;
    sd_path[output] = '\0';
    return true;
}

static bool app_start_bundled_nex(
    HWND hwnd,
    AppState *app,
    const char *host_path,
    const char *sd_path,
    char *error_buffer,
    size_t error_buffer_size)
{
    const char *file_name = strrchr(sd_path, '/');

    if (!app_prepare_next(app, true, error_buffer, error_buffer_size))
        return false;
    next_machine_reset(&app->next);
    next_machine_render_frame(&app->next);
    app_activate_next(hwnd, app);
    if (file_name != NULL && file_name != sd_path)
    {
        snprintf(app->next_nexload.commands[0],
                 sizeof(app->next_nexload.commands[0]),
                 ".cd \"%.*s\"", (int)(file_name - sd_path), sd_path);
        snprintf(app->next_nexload.commands[1],
                 sizeof(app->next_nexload.commands[1]),
                 ".nexload %s", file_name + 1);
        app->next_nexload.command_count = 2;
    }
    else
    {
        snprintf(app->next_nexload.commands[0],
                 sizeof(app->next_nexload.commands[0]),
                 ".nexload %s",
                 file_name != NULL ? file_name + 1 : sd_path);
        app->next_nexload.command_count = 1;
    }
    for (int command = 0; command < app->next_nexload.command_count; ++command)
    {
        for (size_t i = 0; app->next_nexload.commands[command][i] != '\0'; ++i)
        {
            app->next_nexload.commands[command][i] =
                (char)tolower((unsigned char)app->next_nexload.commands[command][i]);
        }
    }
    app->next_nexload.command_index = 0;
    app->next_nexload.position = 0;
    app->next_nexload.active_key_code = 0;
    app->next_nexload.stage = 0;
    app->next_nexload.wait_frames = 0;
    app->next_nexload.key_retries = 0;
    app->next_nexload.active = true;
    app_add_recent_media(app, host_path);
    return true;
}

static bool app_start_bundled_snx(
    HWND hwnd,
    AppState *app,
    const char *host_path,
    const char *sd_path,
    uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    const char *file_name = strrchr(sd_path, '/');

    if (data_size != 27 + 3 * 0x4000 || data[25] > 2)
    {
        snprintf(error_buffer, error_buffer_size,
                 "Unsupported or corrupt 48K SNX snapshot.");
        return false;
    }
    if (file_name == NULL || file_name == sd_path)
    {
        snprintf(error_buffer, error_buffer_size,
                 "SNX runtime directory could not be resolved on the NextZXOS SD image.");
        return false;
    }
    if (!app_prepare_next(app, true, error_buffer, error_buffer_size))
        return false;
    next_machine_reset(&app->next);
    next_machine_render_frame(&app->next);
    app_activate_next(hwnd, app);
    snprintf(app->next_nexload.commands[0],
             sizeof(app->next_nexload.commands[0]),
             ".cd \"%.*s\"", (int)(file_name - sd_path), sd_path);
    for (size_t i = 0; app->next_nexload.commands[0][i] != '\0'; ++i)
    {
        app->next_nexload.commands[0][i] =
            (char)tolower((unsigned char)app->next_nexload.commands[0][i]);
    }
    snprintf(app->next_nexload.commands[1],
             sizeof(app->next_nexload.commands[1]),
             "spectrum\"%s\"",
             file_name + 1);
    for (size_t i = 0; app->next_nexload.commands[1][i] != '\0'; ++i)
    {
        app->next_nexload.commands[1][i] =
            (char)tolower((unsigned char)app->next_nexload.commands[1][i]);
    }
    free(data);
    app->next_nexload.snx_data = NULL;
    app->next_nexload.snx_size = 0;
    app->next_nexload.command_count = 2;
    app->next_nexload.command_index = 0;
    app->next_nexload.position = 0;
    app->next_nexload.active_key_code = 0;
    app->next_nexload.stage = 0;
    app->next_nexload.wait_frames = 0;
    app->next_nexload.key_retries = 0;
    app->next_nexload.active = true;
    app_add_recent_media(app, host_path);
    return true;
}

#include "next_state_ui.c"
#include "next_inspect.c"

/* Routes a media path through the same loaders used by the Open dialog. */
static bool app_load_media_path(
    HWND hwnd,
    AppState *app,
    const char *path,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size)
{
    const char *extension = strrchr(path, '.');

    if (extension && !_stricmp(extension, ".nstate"))
    {
        if (!app_load_next_state(hwnd, app, path, error_buffer, error_buffer_size)) return false;
        app_add_recent_media(app, path);
        return true;
    }
    if (extension != NULL &&
        (_stricmp(extension, ".nex") == 0 ||
         _stricmp(extension, ".snx") == 0))
    {
        char sd_path[MAX_PATH];
        uint8_t *data = NULL;
        size_t data_size = 0;
        NextNexLoadResult result = {0};
        bool loaded;
        if (_stricmp(extension, ".snx") == 0)
        {
            if (!app_read_file_all(path, &data, &data_size,
                                   error_buffer, error_buffer_size, "SNX"))
            {
                return false;
            }
            if (data_size == 27 + 3 * 0x4000 && data[25] <= 2 &&
                !app->next_sd_override &&
                app_next_program_sd_path(path, sd_path, sizeof(sd_path)) &&
                app_start_bundled_snx(hwnd, app, path, sd_path, data, data_size,
                                      error_buffer, error_buffer_size))
                return true;
            loaded = app_load_host_snx(hwnd, app, data, data_size, path,
                                       error_buffer, error_buffer_size);
            free(data);
            return loaded;
        }
        if (!app->next_sd_override &&
            app_next_program_sd_path(path, sd_path, sizeof(sd_path)))
        {
            return app_start_bundled_nex(
                hwnd, app, path, sd_path, error_buffer, error_buffer_size);
        }
        if (!app_read_file_all(path, &data, &data_size,
                               error_buffer, error_buffer_size, "NEX"))
        {
            return false;
        }
        loaded = app_prepare_next(app, false, error_buffer, error_buffer_size) &&
                 next_machine_load_nex_data(&app->next, data, data_size, &result,
                                            error_buffer, error_buffer_size);
        free(data);
        if (!loaded)
            return false;
        if (!result.runnable)
        {
            snprintf(error_buffer, error_buffer_size,
                     "This NEX image has no runnable entry point.");
            return false;
        }
        /* Boot through NextZXOS so external games inherit the same DOS
           state, open file handle and working directory as browser launches.
           Never import host files onto a user-selected disk image. */
        if (!app->next_sd_override && app->next_sd_folder_backed &&
            app->next.sd_card.image != NULL)
        {
            next_sd_close(&app->next.sd_card);
            const bool staged = next_sd_stage_nex(app->next_sd_image, path,
                                                  sd_path, sizeof(sd_path),
                                                  error_buffer, error_buffer_size);
            if (!next_machine_open_sd_image(&app->next, app->next_sd_image, true,
                                            error_buffer, error_buffer_size) || !staged)
                return false;
            return app_start_bundled_nex(hwnd, app, path, sd_path,
                                         error_buffer, error_buffer_size);
        }
        app->next.loader_active = false;
        next_machine_render_frame(&app->next);
        app_activate_next(hwnd, app);
        app_add_recent_media(app, path);
        return true;
    }

    if (extension != NULL && _stricmp(extension, ".zip") == 0)
    {
        return app_load_zip_file(
            hwnd,
            app,
            path,
            assume_128k,
            error_buffer,
            error_buffer_size);
    }

    if (!app_is_tape_extension(extension) && !app_is_disk_extension(extension) &&
        !app_leave_next(hwnd, app, error_buffer, error_buffer_size))
    {
        return false;
    }

    if (app_is_disk_extension(extension))
    {
        if (!app_confirm_discard_disk_changes(hwnd, app, "Insert another disk"))
        {
            return true;
        }
        return app_load_disk_file(
            hwnd,
            app,
            path,
            error_buffer,
            error_buffer_size);
    }

    if (extension != NULL && (_stricmp(extension, ".mdr") == 0 || _stricmp(extension, ".rmd") == 0))
    {
        return app_load_microdrive_file(
            hwnd,
            app,
            path,
            -1,
            error_buffer,
            error_buffer_size);
    }
    if (extension != NULL && _stricmp(extension, ".scr") == 0)
    {
        uint8_t *data = NULL;
        size_t data_size = 0;
        const bool read_ok = app_read_file_all(
            path,
            &data,
            &data_size,
            error_buffer,
            error_buffer_size,
            "SCR");
        const bool loaded = read_ok && spectrum_load_screen_scr_data(
                                           &app->spec,
                                           data,
                                           data_size,
                                           error_buffer,
                                           error_buffer_size);
        free(data);
        if (loaded)
        {
            app_add_recent_media(app, path);
            app_rewind_clear(app);
            app_debug_machine_changed(app);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return loaded;
    }

    if (app_is_tape_extension(extension))
    {
        return app_load_tape_file(
            hwnd,
            app,
            path,
            app_tape_assume_128k(app, extension, assume_128k),
            error_buffer,
            error_buffer_size);
    }

    if (extension != NULL &&
        (_stricmp(extension, ".z80") == 0 ||
         _stricmp(extension, ".sna") == 0 ||
         _stricmp(extension, ".szx") == 0))
    {
        return app_load_snapshot_file(
            hwnd,
            app,
            path,
            error_buffer,
            error_buffer_size);
    }

    snprintf(
        error_buffer,
        error_buffer_size,
        "Unsupported file type. Open or drop a .nstate, .nex, .snx, .zip, .tap, .tzx, .pzx, .mdr, .rmd, .dsk, .mgt, .img, .d40, .d80, .trd, .scl, .sad, .sdf, .opd, .opu, .fdi, .udi, .td0, .scr, .z80, .sna, or .szx file.");
    return false;
}

/* Inserts an already decoded TAP/TZX/PZX image, then either auto-starts a standard
   ROM load or leaves the tape inserted for manual control depending on user
   preference. This runs on the main thread after background file decode ends. */
static void app_tape_begin_autoload(AppState *app)
{
    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    spectrum_reset(&app->spec);
    app_sync_tape_stop_mode(app);
    tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
    if (app->spec.model != SPECTRUM_MODEL_48K)
    {
        app->tape_autoplay_pending = app_start_autotype(app, L"\r");
    }
    else
    {
        app->tape_autoplay_pending = app_start_autotype(app, L"j\"\"\r");
    }
    if (app->tape_autoplay_pending)
    {
        app->auto_type.cooldown_frames = APP_AUTOTYPE_BOOT_DELAY_FRAMES;
    }
    if (!app->tape_autoplay_pending)
    {
        app_start_tape_playback(app);
    }
}

static bool app_apply_loaded_tape(
    HWND hwnd,
    AppState *app,
    TapePlayer *loaded_tape,
    const char *media_name,
    bool assume_128k,
    char *error_buffer,
    size_t error_buffer_size)
{
    const TapeAutoloadTarget autoload_target = tape_autoload_target(loaded_tape);
    const char *extension = media_name != NULL ? strrchr(media_name, '.') : NULL;
    const bool is_tap = extension != NULL && _stricmp(extension, ".tap") == 0;
    SpectrumModel autoload_model = assume_128k
                                       ? SPECTRUM_MODEL_128K
                                       : app->spec.model;

    /* NextZXOS and NEX programs keep running while a tape is inserted. */
    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        tape_discard(&app->tape);
        app->tape = *loaded_tape;
        tape_init(loaded_tape);
        app_stop_tape(app);
        app_sync_tape_stop_mode(app);
        tape_rewind(&app->tape, 3500000);
        InvalidateRect(hwnd, NULL, FALSE);
        return true;
    }

    if (app->tape_autoload_enabled)
    {
        if (is_tap)
        {
            autoload_model = assume_128k
                                 ? SPECTRUM_MODEL_128K
                                 : SPECTRUM_MODEL_48K;
        }
        else if (!assume_128k)
        {
            if (autoload_target == TAPE_AUTOLOAD_TARGET_128_MENU)
            {
                autoload_model = app->spec.model == SPECTRUM_MODEL_48K
                                     ? SPECTRUM_MODEL_128K
                                     : app->spec.model;
            }
            else if (autoload_target == TAPE_AUTOLOAD_TARGET_48_BASIC)
            {
                autoload_model = SPECTRUM_MODEL_48K;
            }
            else if (app->spec.model == SPECTRUM_MODEL_48K)
            {
                autoload_model = SPECTRUM_MODEL_128K;
            }
        }

        if (app->spec.model == SPECTRUM_MODEL_PENTAGON && autoload_model == SPECTRUM_MODEL_128K)
            autoload_model = SPECTRUM_MODEL_PENTAGON;
        if (autoload_model != app->spec.model)
        {
            const RomSet *set = app_rom_set_for_model_const(&app->roms, autoload_model);
            if (!app_load_model_roms(app, autoload_model, set, error_buffer, error_buffer_size))
            {
                return false;
            }
            app_update_title(hwnd, &app->spec);
            app_update_model_menu(hwnd, app->spec.model);
            app_update_microdrive_menu(hwnd, app);
        }
    }

    /* Take ownership only after every operation which can fail has succeeded. */
    tape_discard(&app->tape);
    app->tape = *loaded_tape;
    tape_init(loaded_tape);
    app_stop_tape(app);

    if (app->tape_autoload_enabled)
    {
        app_tape_begin_autoload(app);
    }
    else
    {
        app_sync_tape_stop_mode(app);
        tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
    }

    app_debug_machine_changed(app);
    InvalidateRect(hwnd, NULL, FALSE);
    return true;
}

/* Applies a background-loaded snapshot on the main thread, rebuilding the
   machine only if the decoded payload targets a different model. */
static bool app_apply_loaded_snapshot(
    HWND hwnd,
    AppState *app,
    AppSnapshotLoadJob *job,
    char *error_buffer,
    size_t error_buffer_size)
{
    const bool model_changed =
        job->model != app->spec.model &&
        !(job->model == SPECTRUM_MODEL_128K &&
          (app->spec.model == SPECTRUM_MODEL_PLUS2 || app->spec.model == SPECTRUM_MODEL_PENTAGON));
    Spectrum *previous_spec;

    /* Spectrum embeds the emulated RAM and framebuffer, so a transactional
       rollback copy must live on the heap rather than the thread stack. */
    previous_spec = (Spectrum *)malloc(sizeof(*previous_spec));
    if (previous_spec == NULL)
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "Out of memory while preparing to load snapshot.");
        return false;
    }
    *previous_spec = app->spec;

    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    tape_stop(&app->tape);

    if (model_changed)
    {
        const RomSet *set = app_rom_set_for_model_const(&app->roms, job->model);
        if (!app_load_model_roms(app, job->model, set, error_buffer, error_buffer_size))
        {
            free(previous_spec);
            return false;
        }
    }
    bool loaded;
    if (job->format == APP_SNAPSHOT_FORMAT_SNA)
    {
        loaded = spectrum_load_snapshot_sna_data(
            &app->spec, job->data, job->size, error_buffer, error_buffer_size);
    }
    else if (job->format == APP_SNAPSHOT_FORMAT_SZX)
    {
        loaded = spectrum_load_snapshot_szx_data(
            &app->spec, job->data, job->size, error_buffer, error_buffer_size);
    }
    else
    {
        loaded = spectrum_load_snapshot_z80_data(
            &app->spec, job->data, job->size, error_buffer, error_buffer_size);
    }
    if (!loaded)
    {
        if (model_changed)
        {
            app->spec = *previous_spec;
            app_sync_tape_stop_mode(app);
        }
        free(previous_spec);
        return false;
    }

    if (job->format == APP_SNAPSHOT_FORMAT_SZX)
    {
        app->fuller_audio_enabled = app->spec.fuller_audio_enabled;
        app->specdrum_enabled = app->spec.specdrum_enabled;
        app->covox_enabled = app->spec.covox_enabled;
        app->multiface_enabled = app->spec.multiface_enabled;
    }

    app_audio_flush(app);
    app_sync_tape_stop_mode(app);
    if (model_changed)
    {
        tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
    }
    free(previous_spec);
    app_update_title(hwnd, &app->spec);
    app_update_model_menu(hwnd, app->spec.model);
    app_update_microdrive_menu(hwnd, app);
    app_update_sound_menu(hwnd, app);
    app_update_runtime_menu(hwnd, app);
    app_rewind_clear(app);
    app_debug_machine_changed(app);
    InvalidateRect(hwnd, NULL, FALSE);
    return true;
}

/* Advances the queued text-entry path once per frame, tapping a single
   Spectrum key with a short gap between characters for ROM scanning safety. */
static void app_run_autotype(AppState *app)
{
    if (app->auto_type.active_key_code != 0)
    {
        if (app->auto_type.hold_frames > 0)
        {
            app->auto_type.hold_frames--;
            return;
        }
        if (app->machine_kind == APP_MACHINE_NEXT)
        {
            next_machine_key_up(&app->next, app->auto_type.active_key_code);
        }
        else
        {
            spectrum_key_up(&app->spec, app->auto_type.active_key_code);
        }
        app->auto_type.active_key_code = 0;
        app->auto_type.cooldown_frames = APP_AUTOTYPE_COOLDOWN_FRAMES;
        if (app->auto_type.position >= app->auto_type.length)
        {
            app->auto_type.length = 0;
            app->auto_type.position = 0;
            if (app->tape_autoplay_pending)
            {
                app->tape_autoplay_pending = false;
                app_start_tape_playback(app);
            }
        }
        return;
    }
    if (app->auto_type.cooldown_frames > 0)
    {
        app->auto_type.cooldown_frames--;
        return;
    }
    if (app->auto_type.position >= app->auto_type.length)
    {
        return;
    }

    app->auto_type.active_key_code = (unsigned char)app->auto_type.buffer[app->auto_type.position++];
    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        next_machine_key_down(&app->next, app->auto_type.active_key_code);
    }
    else
    {
        spectrum_key_down(&app->spec, app->auto_type.active_key_code);
    }
    app->auto_type.hold_frames = APP_AUTOTYPE_HOLD_FRAMES;
}

/* Drives bundled NEX games through the real NextZXOS command line.  Direct
   bank injection cannot provide the DOS/runtime workspace several games keep
   using after launch. */
/* Copies the printable part of the NextBASIC edit line into echo and returns
   its length. */
static size_t app_next_command_echo(const AppState *app, char *echo, size_t echo_size)
{
    size_t length = 0;
    static const unsigned ranges[2][2] = {{0x00, 0x20}, {0x28, 0x43}};

    for (unsigned range = 0; range < 2; ++range)
    {
        for (unsigned offset = ranges[range][0]; offset < ranges[range][1]; ++offset)
        {
            const uint8_t value =
                app->next.ram[7 * NEXT_NEX_BANK_SIZE + offset];
            if (value >= 0x20 && value < 0x7F && length + 1 < echo_size)
            {
                echo[length++] = (char)value;
            }
        }
    }
    return length;
}

static bool app_next_command_echo_matches(
    const AppState *app, const char *expected, size_t expected_length)
{
    char echo[64];
    const size_t length = app_next_command_echo(app, echo, sizeof(echo));
    return length == expected_length &&
           _strnicmp(echo, expected, expected_length) == 0;
}

/* NextBASIC turns typed keywords into tokens and changes their case, so a
   key counts as echoed once the edit line has changed and ends with it. */
static bool app_next_command_key_echoed(const AppState *app, char key, size_t length_before)
{
    char echo[64];
    const size_t length = app_next_command_echo(app, echo, sizeof(echo));
    return length > 0 && length != length_before &&
           tolower((unsigned char)echo[length - 1]) == tolower((unsigned char)key);
}

static void app_next_nexload_press(AppState *app, int key_code)
{
    app->next_nexload.active_key_code = key_code;
    next_machine_key_down(&app->next, key_code);
}

static void app_next_nexload_release(AppState *app)
{
    if (app->next_nexload.active_key_code == -1)
    {
        next_machine_key_up(&app->next, 1);
        next_machine_key_up(&app->next, ' ');
        app->next_nexload.active_key_code = 0;
    }
    else if (app->next_nexload.active_key_code != 0)
    {
        next_machine_key_up(&app->next, app->next_nexload.active_key_code);
        app->next_nexload.active_key_code = 0;
    }
}

static void app_run_next_nexload(AppState *app)
{
    NextNexLoadState *load = &app->next_nexload;

    if (!load->active)
        return;
    switch (load->stage)
    {
    case 0:
        if (app->next.cpu.pc == 0x0C90 || ++load->wait_frames >= 900)
        {
            next_machine_key_down(&app->next, 1);
            next_machine_key_down(&app->next, ' ');
            load->active_key_code = -1;
            load->stage = 14;
            load->wait_frames = 0;
        }
        break;
    case 14:
        if (++load->wait_frames >= 6)
        {
            app_next_nexload_release(app);
            load->stage = 15;
            load->wait_frames = 0;
        }
        break;
    case 15:
        if (++load->wait_frames >= 6)
        {
            app_next_nexload_press(app, 0x0B);
            load->stage = 3;
            load->wait_frames = 0;
        }
        break;
    case 3:
        if (++load->wait_frames >= 2)
        {
            app_next_nexload_release(app);
            load->stage = 4;
            load->wait_frames = 0;
        }
        break;
    case 4:
        if (++load->wait_frames >= 10)
        {
            app_next_nexload_press(app, 0x0D);
            load->stage = 5;
            load->wait_frames = 0;
        }
        break;
    case 5:
        if (++load->wait_frames >= 2)
        {
            app_next_nexload_release(app);
            load->stage = 11;
            load->wait_frames = 0;
        }
        break;
    case 11:
        if (++load->wait_frames >= 6)
        {
            app_next_nexload_press(app, 0x0A);
            load->stage = 12;
            load->wait_frames = 0;
        }
        break;
    case 12:
        if (++load->wait_frames >= 2)
        {
            app_next_nexload_release(app);
            load->stage = 13;
            load->wait_frames = 0;
        }
        break;
    case 13:
        if (++load->wait_frames >= 4)
        {
            app_next_nexload_press(app, 0x0D);
            load->stage = 16;
            load->wait_frames = 0;
        }
        break;
    case 16:
        if (++load->wait_frames >= 2)
        {
            app_next_nexload_release(app);
            load->stage = 6;
            load->wait_frames = 0;
        }
        break;
    case 6:
        if (app_next_command_echo_matches(app, "", 0) ||
            ++load->wait_frames >= 300)
        {
            load->stage = 7;
            load->wait_frames = 0;
        }
        break;
    case 7:
        if (load->position >= strlen(load->commands[load->command_index]))
        {
            app_next_nexload_press(app, 0x0D);
            load->stage = 10;
        }
        else
        {
            char echo[64];
            load->echo_length_before = app_next_command_echo(app, echo, sizeof(echo));
            app_next_nexload_press(
                app, (unsigned char)load->commands[load->command_index][load->position]);
            load->stage = 8;
        }
        load->wait_frames = 0;
        break;
    case 8:
        if (app_next_command_key_echoed(
                app, load->commands[load->command_index][load->position],
                load->echo_length_before))
        {
            app_next_nexload_release(app);
            load->key_retries = 0;
            ++load->position;
            load->stage = 9;
            load->wait_frames = 0;
        }
        else if (++load->wait_frames >= 12)
        {
            /* Same-key transitions (e.g. '"' then 'p' on the P key) can
               swallow a press entirely: the echo shows the character
               never arrived, so re-press the same character after the
               released gap instead of silently dropping it (which made
               bundled launches type a wrong filename). Only after a
               few retries assume it registered with a different echo. */
            app_next_nexload_release(app);
            if (load->key_retries < 3)
            {
                ++load->key_retries;
            }
            else
            {
                load->key_retries = 0;
                ++load->position;
            }
            load->stage = 9;
            load->wait_frames = 0;
        }
        break;
    case 9:
        /* A few released frames let the ROM see a repeated key (such as
           '"' followed by 'p', both on the P key) as a new press. When
           retrying a swallowed press, the ROM needs a longer all-up
           gap to drop its latched shift/key state before the re-press. */
        if (++load->wait_frames >= (load->key_retries > 0 ? 20 : 4))
            load->stage = 7;
        break;
    case 10:
        if (++load->wait_frames >= 2)
        {
            app_next_nexload_release(app);
            if (++load->command_index < load->command_count)
            {
                load->position = 0;
                load->stage = 6;
                load->wait_frames = 0;
            }
            else
            {
                if (load->snx_data != NULL)
                {
                    /* Unlike .nexload, an SNX is restored by the frontend.
                       Wait for the preceding .cd command to finish so the
                       snapshot inherits its completed filesystem context. */
                    load->stage = 17;
                    load->wait_frames = 0;
                    break;
                }
                load->active = false;
            }
        }
        break;
    case 17:
        if ((++load->wait_frames >= 6 &&
             app_next_command_echo_matches(app, "", 0)) ||
            load->wait_frames >= 300)
        {
            char error_buffer[256];
            if (!next_machine_load_snx_data(
                    &app->next, load->snx_data, load->snx_size,
                    error_buffer, sizeof(error_buffer)))
            {
                app_show_error(error_buffer);
            }
            else
            {
                next_machine_render_frame(&app->next);
                InvalidateRect(app->main_hwnd, NULL, FALSE);
            }
            free(load->snx_data);
            load->snx_data = NULL;
            load->snx_size = 0;
            load->active = false;
        }
        break;
    default:
        app_next_nexload_release(app);
        load->active = false;
        break;
    }
}

/* Starts the inserted tape from the current position, rewinding only after
   the decoded waveform has already reached the end. */
static void app_play_tape(AppState *app)
{
    if (!tape_has_tape(&app->tape))
    {
        return;
    }
    app->tape_autoplay_pending = false;
    app_sync_tape_stop_mode(app);
    app_start_tape_playback(app);
}

/* Stops the current tape playback position without ejecting the inserted tape. */
static void app_stop_tape(AppState *app)
{
    app->tape_autoplay_pending = false;
    tape_stop(&app->tape);
    app->tape_auto_stop_armed = false;
    app->tape_input_seen = false;
    app->tape_input_reads_this_frame = 0;
    app->tape_loader_idle_frames = 0;
}

/* Arms loader-completion detection whenever tape playback begins. */
static void app_start_tape_playback(AppState *app)
{
    const bool is_next = app->machine_kind == APP_MACHINE_NEXT;
    tape_start(&app->tape, is_next ? app->next.tape_ticks : app->spec.machine.tick_count);
    app->tape_auto_stop_armed = !is_next && app->fast_tape_loading_enabled && app->tape.playing;
    app->tape_input_seen = false;
    app->tape_input_reads_this_frame = 0;
    app->tape_loader_idle_frames = 0;
}

/* Stops a fast-running tape after sustained low EAR-read activity indicates
   that control has passed from the loader to the loaded program. */
static bool app_update_tape_loader_activity(AppState *app)
{
    if (!app->tape_auto_stop_armed)
    {
        app->tape_input_reads_this_frame = 0;
        return false;
    }

    if (!app->tape.playing)
    {
        app->tape_auto_stop_armed = false;
        app->tape_input_reads_this_frame = 0;
        app->tape_loader_idle_frames = 0;
        return false;
    }

    if (app->tape_input_reads_this_frame >= APP_TAPE_LOADER_ACTIVE_READS)
    {
        app->tape_loader_idle_frames = 0;
    }
    else if (app->tape_input_seen &&
             app->tape_loader_idle_frames < APP_TAPE_LOADER_IDLE_FRAMES)
    {
        app->tape_loader_idle_frames++;
    }
    app->tape_input_reads_this_frame = 0;

    if (app->tape_loader_idle_frames >= APP_TAPE_LOADER_IDLE_FRAMES)
    {
        app_stop_tape(app);
        return true;
    }
    return false;
}

static void app_sync_tape_stop_mode(AppState *app)
{
    const bool is_48k = app->machine_kind == APP_MACHINE_NEXT
        ? (app->next.nextregs[0x03] & 7) == 1
        : app->spec.model == SPECTRUM_MODEL_48K;
    tape_set_stop_mode(&app->tape, is_48k);
}

static bool app_find_file_pattern(
    const char *directory,
    const char *pattern,
    char *out_path,
    size_t out_size)
{
    WIN32_FIND_DATAA found;
    char search[MAX_PATH];
    HANDLE handle;

    if (!app_join_path(search, sizeof(search), directory, pattern))
        return false;
    handle = FindFirstFileA(search, &found);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    do
    {
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
            app_join_path(out_path, out_size, directory, found.cFileName))
        {
            FindClose(handle);
            return true;
        }
    } while (FindNextFileA(handle, &found));
    FindClose(handle);
    return false;
}

/* Finds assets downloaded under redist/nextzxos without baking a release number
   into the executable. Official emulator packages unpack as sn-emulator-* . */
static bool app_find_next_asset(
    const char *pattern,
    char *out_path,
    size_t out_size)
{
    WIN32_FIND_DATAA found;
    char module_path[MAX_PATH];
    char module_dir[MAX_PATH];
    char next_dir[MAX_PATH];
    char search[MAX_PATH];
    HANDLE handle;

    if (!app_get_module_file_name(module_path, sizeof(module_path)))
        return false;
    snprintf(module_dir, sizeof(module_dir), "%s", module_path);
    if (!app_parent_dir(module_dir) ||
        !app_join_path(next_dir, sizeof(next_dir), module_dir, "nextzxos"))
    {
        return false;
    }
    if (app_find_file_pattern(next_dir, pattern, out_path, out_size))
        return true;
    if (!app_join_path(search, sizeof(search), next_dir, "sn-emulator-*"))
        return false;
    handle = FindFirstFileA(search, &found);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    do
    {
        char candidate[MAX_PATH];
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            found.cFileName[0] != '.' &&
            app_join_path(candidate, sizeof(candidate), next_dir, found.cFileName) &&
            app_find_file_pattern(candidate, pattern, out_path, out_size))
        {
            FindClose(handle);
            return true;
        }
    } while (FindNextFileA(handle, &found));
    FindClose(handle);
    return false;
}

/* Prefer the user's NextZXOS package over the bundled firmware. */
static bool app_find_next_rom(const char *filename, char *out_path, size_t out_size)
{
    char relative[MAX_PATH];
    return app_find_next_asset(filename, out_path, out_size) ||
           (app_join_path(relative, sizeof(relative), "next", filename) &&
            app_find_rom(out_path, out_size, relative));
}

/* Exports guest SD changes to the sdcard folder and closes the card.
   No-op unless the folder-backed working image is currently open. */
static void app_next_sd_flush_folder(AppState *app)
{
    char error[256] = {0};
    if (app == NULL || !app->next_sd_folder_backed ||
        app->next_sd_image[0] == '\0' || app->next.sd_card.image == NULL)
    {
        return;
    }
    next_sd_close(&app->next.sd_card);
    (void)next_sd_export_folder(app->next_sd_folder, app->next_sd_image,
                                error, sizeof(error));
}

static bool app_prepare_next(
    AppState *app,
    bool require_boot_media,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t *rom = NULL;
    uint8_t *divmmc = NULL;
    uint8_t *loader = NULL;
    size_t rom_size = 0;
    size_t divmmc_size = 0;
    size_t loader_size = 0;
    char rom_path[MAX_PATH];
    char divmmc_path[MAX_PATH];
    char loader_path[MAX_PATH];
    char image_path[MAX_PATH];
    bool loaded = false;

    if (!app->next.initialized &&
        !next_machine_init(&app->next, error_buffer, error_buffer_size))
    {
        return false;
    }
    next_machine_set_host_networking(&app->next,
                                     app->host_networking_enabled);
    {
        chips_audio_callback_t audio_callback;
        ZeroMemory(&audio_callback, sizeof(audio_callback));
        audio_callback.func = app_audio_callback_stereo;
        audio_callback.user_data = app;
        next_machine_configure_audio(
            &app->next,
            audio_callback,
            APP_AUDIO_SAMPLE_RATE,
            APP_AUDIO_CALLBACK_SAMPLES,
            0.35f,
            0.20f);
    }
    const bool found_image = app->next_sd_override ||
        app_find_next_asset("zxspecemu-next-boot.img", image_path, sizeof(image_path)) ||
        app_find_next_asset("cspect-next-*-fixed.img", image_path, sizeof(image_path)) ||
        app_find_next_asset("cspect-next-*.img", image_path, sizeof(image_path));

    if (!app_find_next_rom("enNextZX.rom", rom_path, sizeof(rom_path)) ||
        !app_find_next_rom("enNxtmmc.rom", divmmc_path, sizeof(divmmc_path)) ||
        !app_find_next_rom("tbblue_loader.rom", loader_path, sizeof(loader_path)) ||
        !found_image)
    {
        if (!require_boot_media)
            return true;
        snprintf(error_buffer, error_buffer_size,
                 found_image ? "Missing Next firmware. Check roms\\next or nextzxos beside the emulator."
                             : "Missing NextZXOS SD image. Place zxspecemu-next-boot.img or cspect-next-*.img in nextzxos beside the emulator.");
        return false;
    }
    if (!app_read_file_all(rom_path, &rom, &rom_size,
                           error_buffer, error_buffer_size, "Next ROM") ||
        !app_read_file_all(divmmc_path, &divmmc, &divmmc_size,
                           error_buffer, error_buffer_size, "Next divMMC ROM") ||
        !app_read_file_all(loader_path, &loader, &loader_size,
                           error_buffer, error_buffer_size, "Next FPGA loader ROM"))
    {
        goto cleanup;
    }
    if (!next_machine_load_rom_data(&app->next, rom, rom_size, divmmc, divmmc_size,
                                    error_buffer, error_buffer_size) ||
        !next_machine_load_loader_rom_data(&app->next, loader, loader_size,
                                           error_buffer, error_buffer_size))
    {
        goto cleanup;
    }
    if (!app->next_sd_override && app->next.sd_card.image == NULL)
    {
        char directory[MAX_PATH];
        char folder[MAX_PATH];
        char working_image[MAX_PATH];
        char settings_path[MAX_PATH];
        if (!app_get_module_file_name(directory, sizeof(directory)) || !app_parent_dir(directory))
        {
            snprintf(error_buffer, error_buffer_size, "Could not locate the Next SD card folder.");
            goto cleanup;
        }
        /* The sdcard folder beside the emulator is the user-visible card;
           the guest's working FAT image is a cache in the settings
           directory (regenerated from the boot template plus the folder
           whenever it is missing). */
        if (snprintf(folder, sizeof(folder), "%s\\sdcard", directory) >= (int)sizeof(folder) ||
            !app_settings_path(settings_path, sizeof(settings_path)) || !app_parent_dir(settings_path) ||
            snprintf(working_image, sizeof(working_image), "%s\\zxspecemu-next-sdcard.img", settings_path) >= (int)sizeof(working_image))
        {
            snprintf(error_buffer, error_buffer_size, "Could not locate the Next SD card working image.");
            goto cleanup;
        }
        if (!next_sd_prepare_folder(folder, working_image, image_path,
                                    error_buffer, error_buffer_size) ||
            !next_machine_open_sd_image(&app->next, working_image, true,
                                        error_buffer, error_buffer_size))
        {
            goto cleanup;
        }
        strcpy_s(app->next_sd_folder, sizeof(app->next_sd_folder), folder);
        strcpy_s(app->next_sd_image, sizeof(app->next_sd_image), working_image);
        app->next_sd_folder_backed = true;
    }
    loaded = true;

cleanup:
    free(rom);
    free(divmmc);
    free(loader);
    return loaded;
}

static void app_tape_record_edge(void *user_data, bool level, uint64_t ticks)
{
    AppState *app = user_data;
    AppTapeRecording *recording = &app->tape_recording;
    if (!recording->active || recording->failed)
        return;
    const uint32_t hz = app->machine_kind == APP_MACHINE_NEXT ? 3500000u :
                        (uint32_t)app->spec.machine.freq_hz;
    if (app->machine_kind != recording->machine || hz != recording->clock_hz)
    {
        recording->failed = true;
        return;
    }
    if (ticks == recording->tick && recording->count == 0)
    {
        recording->initial_level = level;
        return;
    }
    if (ticks <= recording->tick || ticks - recording->tick > UINT32_MAX ||
        recording->count == 8u * 1024 * 1024)
    {
        recording->failed = true;
        return;
    }
    if (recording->count == recording->capacity)
    {
        const size_t capacity = recording->capacity == 0 ? 1024 : recording->capacity * 2;
        uint8_t *pulses = realloc(recording->pulses, capacity * 5);
        if (pulses == NULL)
        {
            recording->failed = true;
            return;
        }
        recording->pulses = pulses;
        recording->capacity = capacity;
    }
    uint8_t *pulse = recording->pulses + recording->count++ * 5;
    const uint32_t duration = (uint32_t)(ticks - recording->tick);
    pulse[0] = 0; /* Extended RLE pulse length. */
    for (unsigned i = 0; i < 4; ++i)
        pulse[i + 1] = (uint8_t)(duration >> (8 * i));
    recording->tick = ticks;
}

static bool app_save_tape_recording(const AppTapeRecording *recording, const char *path,
                                    char *error, size_t error_size)
{
    uint8_t header[31] = {
        'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20,
        0x2B, 1, 0, 0, 0, 0,
        0x18, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0
    };
    const uint32_t bytes = (uint32_t)(recording->count * 5);
    header[15] = recording->initial_level;
    for (unsigned i = 0; i < 4; ++i)
    {
        header[17 + i] = (uint8_t)((10u + bytes) >> (8 * i));
        header[27 + i] = (uint8_t)(recording->count >> (8 * i));
    }
    for (unsigned i = 0; i < 3; ++i)
        header[23 + i] = (uint8_t)(recording->clock_hz >> (8 * i));
    const FileWriteChunk chunks[] = {{header, sizeof(header)}, {recording->pulses, bytes}};
    return file_write_atomic(path, chunks, 2, "cassette recording", error, error_size);
}

static void app_toggle_tape_recording(HWND hwnd, AppState *app)
{
    AppTapeRecording *recording = &app->tape_recording;
    HMENU menu = app_window_menu(hwnd);
    const bool next = app->machine_kind == APP_MACHINE_NEXT;
    const uint64_t ticks = next ? app->next.tape_ticks : app->spec.machine.tick_count;
    if (!recording->active)
    {
        recording->count = 0;
        recording->tick = ticks;
        recording->clock_hz = next ? 3500000u : (uint32_t)app->spec.machine.freq_hz;
        recording->machine = app->machine_kind;
        recording->initial_level = next ? app->next.mic_level :
                                         (app->spec.machine.last_fe_out & 8) != 0;
        recording->failed = false;
        recording->active = true;
        CheckMenuItem(menu, APP_MENU_TAPE_RECORD, MF_BYCOMMAND | MF_CHECKED);
        return;
    }

    if (recording->count != 0 && ticks > recording->tick)
        app_tape_record_edge(app, false, ticks);
    recording->active = false;
    CheckMenuItem(menu, APP_MENU_TAPE_RECORD, MF_BYCOMMAND | MF_UNCHECKED);
    if (recording->failed || recording->count == 0)
    {
        app_show_error(recording->failed ? "Cassette recording was interrupted or exceeded its limits." :
                                         "No cassette output was recorded.");
        return;
    }

    OPENFILENAMEA ofn = {0};
    char path[MAX_PATH] = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = "TZX Tape (*.tzx)\0*.tzx\0";
    ofn.lpstrDefExt = "tzx";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (GetSaveFileNameA(&ofn))
    {
        char error[256];
        if (!app_save_tape_recording(recording, path, error, sizeof(error)))
            app_show_error(error);
    }
}

static bool app_next_tape_input(void *user_data, uint64_t ticks)
{
    AppState *app = user_data;
    if (!app->tape.playing)
    {
        return true;
    }
    return tape_input_level(&app->tape, ticks);
}

static uint8_t app_next_tape_read(void *memory, uint16_t address)
{
    return next_machine_read_memory(memory, address);
}

static void app_next_tape_write(void *memory, uint16_t address, uint8_t value)
{
    next_machine_write_memory(memory, address, value);
}

static bool app_next_tape_load_trap(void *user_data, NextMachine *machine)
{
    AppState *app = user_data;
    return tape_has_tape(&app->tape) &&
           tape_try_fast_load_cpu(&app->tape, &machine->cpu, machine->tape_ticks,
                                 machine, app_next_tape_read, app_next_tape_write);
}

static void app_activate_next(HWND hwnd, AppState *app)
{
    HMENU menu = app_window_menu(hwnd);

    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    app_stop_tape(app);
    app->machine_kind = APP_MACHINE_NEXT;
    app_rewind_clear(app);
    app->next.tape_output = app_tape_record_edge;
    app->next.tape_input = app_next_tape_input;
    app->next.tape_load_trap = app_next_tape_load_trap;
    app->next.tape_user_data = app;
    app_sync_tape_stop_mode(app);
    tape_rewind(&app->tape, 3500000);
    CheckMenuRadioItem(menu, APP_MENU_MACHINE_48K, APP_MENU_MACHINE_PENTAGON,
                       APP_MENU_MACHINE_NEXT, MF_BYCOMMAND);
    for (size_t i = 0; i < sizeof(app_classic_only_commands) / sizeof(app_classic_only_commands[0]); ++i)
    {
        EnableMenuItem(menu, app_classic_only_commands[i], MF_BYCOMMAND | MF_GRAYED);
    }
    SetWindowTextA(hwnd, "ZX Spectrum Emulator (Next)");
    app_save_machine_is_next(true);
    app_update_microdrive_menu(hwnd, app);
    app_update_runtime_menu(hwnd, app);
    InvalidateRect(hwnd, NULL, FALSE);
}

static bool app_switch_next(
    HWND hwnd,
    AppState *app,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (!app_prepare_next(app, true, error_buffer, error_buffer_size))
        return false;
    next_machine_reset(&app->next);
    next_machine_render_frame(&app->next);
    app_activate_next(hwnd, app);
    return true;
}

static bool app_pick_rom_file(HWND hwnd, const char *title, char *out_path, size_t out_size)
{
    OPENFILENAMEA ofn = {0};
    if (out_size == 0) return false;
    out_path[0] = '\0';
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = "ROM Files (*.rom;*.bin)\0*.rom;*.bin\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = out_path;
    ofn.nMaxFile = (DWORD)out_size;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) != FALSE;
}

static bool app_rom_image_size(const char *path, uint64_t *size_out)
{
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &attributes) == FALSE)
        return false;
    *size_out = ((uint64_t)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow;
    return true;
}

/* Machine > Load Custom ROM: pick a ROM image for the current classic
   model, apply it to that model's ROM set for this session, and restart
   the machine on it. The previous ROM set is restored if loading fails. */
static void app_load_custom_rom(HWND hwnd, AppState *app)
{
    char error_buffer[512];
    char first_path[MAX_PATH];
    char second_path[MAX_PATH];
    char title[128];
    uint64_t size = 0;
    const SpectrumModel model = app->spec.model;
    RomSet *set;
    RomSet previous;
    const char *second = NULL;

    if (app->machine_kind != APP_MACHINE_CLASSIC)
    {
        app_show_error("Custom ROMs apply to the classic models. For the Next, "
                       "place firmware files in the nextzxos folder or roms\\next.");
        return;
    }
    set = app_rom_set_for_model(&app->roms, model);
    snprintf(title, sizeof(title), "Custom ROM for %s (first file)", app_model_name(model));
    if (!app_pick_rom_file(hwnd, title, first_path, sizeof(first_path)))
        return;
    if (!app_validate_rom_path(first_path, error_buffer, sizeof(error_buffer)) ||
        !app_rom_image_size(first_path, &size))
    {
        app_show_error(error_buffer);
        return;
    }
    if (model == SPECTRUM_MODEL_PLUS2A || model == SPECTRUM_MODEL_PLUS3)
    {
        if (size != 0x10000)
        {
            snprintf(error_buffer, sizeof(error_buffer),
                     "%s mode needs one combined 64 KB ROM file (this file is %llu bytes).",
                     app_model_name(model), (unsigned long long)size);
            app_show_error(error_buffer);
            return;
        }
    }
    else if (model == SPECTRUM_MODEL_48K)
    {
        if (size != 0x4000 && size != 0x8000)
        {
            snprintf(error_buffer, sizeof(error_buffer),
                     "48K mode needs a 16 KB or 32 KB ROM file (this file is %llu bytes).",
                     (unsigned long long)size);
            app_show_error(error_buffer);
            return;
        }
    }
    else
    {
        if (size == 0x4000)
        {
            snprintf(title, sizeof(title), "Custom ROM for %s (second file)", app_model_name(model));
            if (!app_pick_rom_file(hwnd, title, second_path, sizeof(second_path)))
                return;
            if (!app_validate_rom_path(second_path, error_buffer, sizeof(error_buffer)) ||
                !app_rom_image_size(second_path, &size) || size != 0x4000)
            {
                snprintf(error_buffer, sizeof(error_buffer),
                         "The second 128K-family ROM must be exactly 16 KB.");
                app_show_error(error_buffer);
                return;
            }
            second = second_path;
        }
        else if (size != 0x8000)
        {
            snprintf(error_buffer, sizeof(error_buffer),
                     "%s mode needs a combined 32 KB ROM or two 16 KB ROM files (this file is %llu bytes).",
                     app_model_name(model), (unsigned long long)size);
            app_show_error(error_buffer);
            return;
        }
    }

    previous = *set;
    app_rom_set_set_paths(set, first_path, second);
    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    tape_stop(&app->tape);
    if (!app_load_model_roms(app, model, set, error_buffer, sizeof(error_buffer)))
    {
        char rollback_error[256];
        *set = previous;
        (void)app_load_model_roms(app, model, set, rollback_error, sizeof(rollback_error));
        app_show_error(error_buffer);
        return;
    }
    app_rewind_clear(app);
    tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
    app_apply_joystick_mask(app);
    app_debug_machine_changed(app);
    app_update_title(hwnd, &app->spec);
    InvalidateRect(hwnd, NULL, FALSE);
}

/* Switches the running machine between 48K and 128K by reloading the ROM
   bundle assigned to that model, then persists the user's choice. */
static void app_switch_model(HWND hwnd, AppState *app, SpectrumModel model)
{
    char error_buffer[256];
    const RomSet *set = app_rom_set_for_model_const(&app->roms, model);

    if (app->machine_kind == APP_MACHINE_CLASSIC && app->spec.model == model)
    {
        app_save_model(model);
        app_update_model_menu(hwnd, model);
        app_update_microdrive_menu(hwnd, app);
        app_audio_flush(app);
        return;
    }

    app_autotype_clear(app);
    app_release_all_keys(app);
    app_audio_flush(app);
    tape_stop(&app->tape);
    if (!app_load_model_roms(app, model, set, error_buffer, sizeof(error_buffer)))
    {
        app_show_error(error_buffer);
        if (app->machine_kind == APP_MACHINE_NEXT)
        {
            CheckMenuRadioItem(app_window_menu(hwnd), APP_MENU_MACHINE_48K, APP_MENU_MACHINE_PENTAGON,
                               APP_MENU_MACHINE_NEXT, MF_BYCOMMAND);
        }
        else
        {
            app_update_model_menu(hwnd, app->spec.model);
        }
        app_update_microdrive_menu(hwnd, app);
        return;
    }
    app->machine_kind = APP_MACHINE_CLASSIC;
    app_rewind_clear(app);
    if (app->disk.inserted && app_disk_controller_available(&app->spec, app->disk.controller))
    {
        app_select_disk_controller(&app->spec.machine, app->disk.controller, app->disciple_interface,
                                   app->spec.interface1_rom_loaded);
        spectrum_reset(&app->spec);
        app_apply_joystick_mask(app);
    }
    /* Re-enable exactly the commands Next activation greys, so the two
       lists cannot drift apart (Load Custom ROM was missing here). */
    for (size_t i = 0; i < sizeof(app_classic_only_commands) / sizeof(app_classic_only_commands[0]); ++i)
    {
        EnableMenuItem(app_window_menu(hwnd), app_classic_only_commands[i], MF_BYCOMMAND | MF_ENABLED);
    }
    app_sync_tape_stop_mode(app);
    tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);

    app_save_model(model);
    app_update_title(hwnd, &app->spec);
    app_update_model_menu(hwnd, app->spec.model);
    app_update_microdrive_menu(hwnd, app);
    app_update_sound_menu(hwnd, app);
    EnableMenuItem(app_window_menu(hwnd), APP_MENU_DISK2_OPEN, MF_BYCOMMAND | MF_ENABLED);
    app_update_disk_menu(hwnd, app->disk.inserted, !app->disk.source_read_only);
    app_update_disk2_menu(hwnd, &app->disk2);
    app_update_runtime_menu(hwnd, app);
    app_debug_machine_changed(app);
    InvalidateRect(hwnd, NULL, FALSE);
}

/* Tracks which Spectrum key code each host virtual key resolved to so that
   translated text keys and held game controls both release correctly. */
static void app_handle_key_down(AppState *app, WPARAM wparam, LPARAM lparam)
{
    UINT vk = (UINT)wparam;
    uint8_t joystick_bit;
    int key_code;

    if (vk >= sizeof(app->active_key_codes) / sizeof(app->active_key_codes[0]))
    {
        return;
    }

    joystick_bit = app_keyboard_joystick_bit(app->keyboard_joystick_preset, vk);
    if (joystick_bit != 0)
    {
        app->controller.keyboard_joystick_mask |= joystick_bit;
        app_apply_joystick_mask(app);
        return;
    }

    key_code = app_resolve_key_down(wparam, lparam);
    if (key_code == 0)
    {
        return;
    }

    if (app->active_key_codes[vk] != 0 && app->active_key_codes[vk] != key_code)
    {
        if (app->machine_kind == APP_MACHINE_NEXT)
        {
            next_machine_key_up(&app->next, app->active_key_codes[vk]);
        }
        else
        {
            spectrum_key_up(&app->spec, app->active_key_codes[vk]);
        }
    }

    app->active_key_codes[vk] = key_code;
    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        next_machine_key_down(&app->next, key_code);
    }
    else
    {
        spectrum_key_down(&app->spec, key_code);
    }
}

/* Releases the exact Spectrum key code associated with the host virtual key
   that has just been released by Windows. */
static void app_handle_key_up(AppState *app, WPARAM wparam)
{
    UINT vk = (UINT)wparam;
    uint8_t joystick_bit;
    int key_code;

    if (vk >= sizeof(app->active_key_codes) / sizeof(app->active_key_codes[0]))
    {
        return;
    }

    joystick_bit = app_keyboard_joystick_bit(app->keyboard_joystick_preset, vk);
    if (joystick_bit != 0)
    {
        app->controller.keyboard_joystick_mask &= (uint8_t)~joystick_bit;
        app_apply_joystick_mask(app);
        return;
    }

    key_code = app->active_key_codes[vk];
    if (key_code == 0)
    {
        return;
    }

    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        next_machine_key_up(&app->next, key_code);
    }
    else
    {
        spectrum_key_up(&app->spec, key_code);
    }
    app->active_key_codes[vk] = 0;
}

/* Derives frame timing from the active core configuration so CPU execution
   and host pacing cannot disagree about a model's clock or video geometry. */
static uint32_t app_machine_frame_tstates(const Spectrum *spec)
{
    return (uint32_t)spec->machine.frame_scan_lines *
           (uint32_t)spec->machine.scanline_period;
}

static double app_machine_frame_duration_ms(const Spectrum *spec)
{
    return ((double)app_machine_frame_tstates(spec) * 1000.0) /
           (double)spec->machine.freq_hz;
}

/* Adds real elapsed time, scaled by the speed setting, to the emulation
   backlog. Up to eight frames per speed step may queue so 2x-8x keep up even
   when the host loop runs late. */
static void app_accumulate_emulation_time(AppState *app, double elapsed_ms, double frame_ms)
{
    const unsigned multiplier = app->speed_multiplier > 0 ? app->speed_multiplier : 1;
    const double max_backlog_ms = frame_ms * 8.0 * (double)multiplier;

    app->emulation_accumulator_ms += elapsed_ms * (double)multiplier;
    if (app->emulation_accumulator_ms > max_backlog_ms)
    {
        app->emulation_accumulator_ms = max_backlog_ms;
    }
}

/* Returns true while another frame is due in this timing slice. Stops once
   the slice budget is spent so input and paint messages still get a turn;
   the remaining backlog carries over (it is capped when accumulated), so an
   occasional slow frame is caught up instead of losing emulated time. */
/* Tracks the emulated/real time ratio of recent slices for audio. */
static void app_note_achieved_speed(AppState *app, int frames_run, double frame_ms, double elapsed_ms)
{
    if (elapsed_ms <= 0.0 || elapsed_ms > 250.0)
    {
        return;
    }
    app->achieved_speed += 0.05 * ((double)frames_run * frame_ms / elapsed_ms - app->achieved_speed);
}

static bool app_frame_due(AppState *app, double frame_ms, const LARGE_INTEGER *slice_start)
{
    LARGE_INTEGER now;
    double spent_ms;

    if (app->emulation_accumulator_ms < frame_ms)
    {
        return false;
    }
    QueryPerformanceCounter(&now);
    spent_ms = (double)(now.QuadPart - slice_start->QuadPart) * 1000.0 /
               (double)app->perf_freq.QuadPart;
    if (spent_ms >= APP_FRAME_SLICE_BUDGET_MS)
    {
        return false;
    }
    return true;
}

/* Fast-forward tape data and autoload typing, but leave explicit inter-block
   pauses at real speed. Programs use those pauses for visible loading screens
   and slideshows while the next tape block remains queued. */
static bool app_tape_warp_requested(AppState *app)
{
    bool in_pause;
    if (!app->fast_tape_loading_enabled || app->debug.paused)
    {
        return false;
    }
    if (app->tape_autoplay_pending)
    {
        return true;
    }
    if (!app->tape.playing)
    {
        return false;
    }
    in_pause = tape_is_in_pause(
        &app->tape,
        app->spec.machine.tick_count);
    if (in_pause)
    {
        return false;
    }
    /* If an explicit pause elapsed without sustained EAR reads, the loaded
       program is using the gap rather than waiting for the next tape block.
       Stop at that boundary so a slideshow cannot consume future images while
       it waits for a key. The next ROM fast-load trap resumes automatically. */
    if (app->tape_auto_stop_armed && app->tape_input_seen &&
        app->tape_loader_idle_frames > 0)
    {
        app_stop_tape(app);
        return false;
    }
    return true;
}

/* Runs one timing slice of the emulator and audio service. This is shared by
   the normal idle loop and the timer path used during modal menu, move, and
   size loops. */
static void app_tick_emulator(AppState *app)
{
    LARGE_INTEGER now;
    LARGE_INTEGER warp_started;
    LARGE_INTEGER warp_now;
    double elapsed_ms;
    double frame_ms;
    bool warp_requested;
    bool rendered = false;
    int frames_run = 0;

    if (app == NULL || !app->running)
    {
        return;
    }

    QueryPerformanceCounter(&now);
    elapsed_ms = (double)(now.QuadPart - app->last_tick.QuadPart) * 1000.0 / (double)app->perf_freq.QuadPart;
    app->last_tick = now;
    frame_ms = app->machine_kind == APP_MACHINE_NEXT
                   ? next_machine_frame_duration_ms(&app->next)
                   : app_machine_frame_duration_ms(&app->spec);

    if (app->machine_kind == APP_MACHINE_NEXT)
    {
        app_accumulate_emulation_time(app, elapsed_ms, frame_ms);
        app_controller_poll(app);
        if (!app->debug.paused)
        {
            while (app_frame_due(app, frame_ms, &now))
            {
                if (app->debug.debugger_hwnd != NULL)
                {
                    /* The debugger arms breakpoints and may pause mid-frame. */
                    app_debug_run_frame(app, true);
                    if (app->debug.paused)
                    {
                        app->emulation_accumulator_ms = 0.0;
                        break;
                    }
                }
                else
                {
                    next_machine_exec_frame(&app->next);
                }
                app_run_next_nexload(app);
                app_rewind_capture(app);
                app->emulation_accumulator_ms -= frame_ms;
                rendered = true;
                ++frames_run;
            }
            app_note_achieved_speed(app, frames_run, frame_ms, elapsed_ms);
            if (rendered)
                InvalidateRect(app->main_hwnd, NULL, FALSE);
        }
        else
        {
            app->emulation_accumulator_ms = 0.0;
        }
        app_audio_service(app);
        return;
    }

    warp_requested = app_tape_warp_requested(app);
    if (warp_requested)
    {
        if (!app->tape_warp_active)
        {
            app->tape_warp_active = true;
            app->emulation_accumulator_ms = 0.0;
            app_audio_flush(app);
        }

        warp_started = now;
        while (frames_run < APP_TAPE_WARP_MAX_FRAMES && !app->debug.paused)
        {
            app_run_autotype(app);
            app_debug_run_frame(app, false);
            app_if1_serial_service(app, app->spec.machine.tick_count);
            app_rewind_capture(app);
            frames_run++;
            (void)app_update_tape_loader_activity(app);

            if (!app_tape_warp_requested(app))
            {
                break;
            }
            if ((frames_run & 7) == 0)
            {
                QueryPerformanceCounter(&warp_now);
                if ((warp_now.QuadPart - warp_started.QuadPart) * 1000 >=
                    app->perf_freq.QuadPart * APP_TAPE_WARP_BUDGET_MS)
                {
                    break;
                }
            }
        }

        if (frames_run > 0)
        {
            spectrum_render_frame(&app->spec);
            InvalidateRect(app->main_hwnd, NULL, FALSE);
        }
        if (!app_tape_warp_requested(app))
        {
            app->tape_warp_active = false;
            app->emulation_accumulator_ms = 0.0;
            app_audio_flush(app);
            QueryPerformanceCounter(&app->last_tick);
        }
        app_audio_service(app);
        return;
    }

    if (app->tape_warp_active)
    {
        app->tape_warp_active = false;
        app->emulation_accumulator_ms = 0.0;
        app_audio_flush(app);
        elapsed_ms = 0.0;
    }

    app_accumulate_emulation_time(app, elapsed_ms, frame_ms);

    app_controller_poll(app);

    if (!app->debug.paused)
    {
        while (app_frame_due(app, frame_ms, &now))
        {
            app_run_autotype(app);
            app_debug_run_frame(app, true);
            (void)app_update_tape_loader_activity(app);
            app_rewind_capture(app);
            app->emulation_accumulator_ms -= frame_ms;
            rendered = true;
            frames_run++;
            if (app->debug.paused)
            {
                app->emulation_accumulator_ms = 0.0;
                break;
            }
        }
        app_note_achieved_speed(app, frames_run, frame_ms, elapsed_ms);
        if (rendered)
        {
            InvalidateRect(app->main_hwnd, NULL, FALSE);
        }
    }
    else
    {
        app->emulation_accumulator_ms = 0.0;
    }
    app_audio_service(app);
}

/* Keeps the emulator ticking while Windows is inside a modal menu or
   move/size loop for any of the app's top-level windows. */
static void app_set_modal_loop_timer(AppState *app, HWND hwnd, bool enabled)
{
    if (app == NULL)
    {
        return;
    }
    if (enabled)
    {
        if (app->modal_loop_timer_active && app->modal_loop_timer_hwnd != hwnd)
        {
            KillTimer(app->modal_loop_timer_hwnd, APP_TIMER_MODAL_LOOP);
            app->modal_loop_timer_active = false;
        }
        if (!app->modal_loop_timer_active)
        {
            SetTimer(hwnd, APP_TIMER_MODAL_LOOP, 20, NULL);
            app->modal_loop_timer_active = true;
            app->modal_loop_timer_hwnd = hwnd;
        }
    }
    else if (app->modal_loop_timer_active)
    {
        /* Kill the timer on its owning window, not whichever HWND the
           caller happened to pass for this disable. */
        KillTimer(app->modal_loop_timer_hwnd != NULL ? app->modal_loop_timer_hwnd : hwnd,
                  APP_TIMER_MODAL_LOOP);
        app->modal_loop_timer_active = false;
        app->modal_loop_timer_hwnd = NULL;
    }
}

/* Prompts for a .tap destination and writes either the current BASIC program
   or a CODE block of the visible 48 KB RAM range at 0x4000-0xFFFF. */
static void app_save_to_tap(HWND hwnd, AppState *app, bool program)
{
    OPENFILENAMEA ofn;
    char path[MAX_PATH];
    char name[11];
    char error_buffer[256];

    if (app == NULL)
    {
        return;
    }
    if (!app->spec.machine_ready)
    {
        app_show_error("No running machine is available to save.");
        return;
    }
    snprintf(name, sizeof(name), "%s", "PROGRAM");
    if (program)
    {
        char tape_name[11];
        if (tape_first_header_name(&app->tape, tape_name, sizeof(tape_name)))
        {
            snprintf(name, sizeof(name), "%s", tape_name);
        }
    }

    path[0] = '\0';
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter =
        "TAP Tapes (*.tap)\0*.tap\0"
        "All Files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags =
        OFN_OVERWRITEPROMPT |
        OFN_PATHMUSTEXIST |
        OFN_NOCHANGEDIR;
    ofn.lpstrDefExt = "tap";

    if (GetSaveFileNameA(&ofn))
    {
        bool saved;
        if (program)
        {
            saved = spectrum_save_program_tap(
                &app->spec,
                path,
                name,
                error_buffer,
                sizeof(error_buffer));
        }
        else
        {
            saved = spectrum_save_ram_tap(
                &app->spec,
                path,
                name,
                0x4000,
                0xC000,
                error_buffer,
                sizeof(error_buffer));
        }
        if (!saved)
        {
            app_show_error(error_buffer);
        }
    }
}

/* Acts as the Win32 window procedure, routing keyboard input, paint events,
   and shutdown messages between the OS and the emulator application state. */
static LRESULT CALLBACK app_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    AppState *app = (AppState *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);

    switch (msg)
    {
    case WM_NCCREATE:
    {
        CREATESTRUCTA *create = (CREATESTRUCTA *)lparam;
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE:
        DragAcceptFiles(hwnd, TRUE);
        return 0;
    case WM_DROPFILES:
    {
        HDROP drop = (HDROP)wparam;
        char path[MAX_PATH];
        char error_buffer[256];
        const UINT file_count = DragQueryFileA(drop, 0xFFFFFFFFu, NULL, 0);
        bool path_ready = false;

        ZeroMemory(path, sizeof(path));
        ZeroMemory(error_buffer, sizeof(error_buffer));
        if (file_count != 1)
        {
            snprintf(
                error_buffer,
                sizeof(error_buffer),
                "Drop one supported media file at a time.");
        }
        else
        {
            const UINT path_length = DragQueryFileA(drop, 0, NULL, 0);
            if (path_length == 0 || path_length >= sizeof(path))
            {
                snprintf(
                    error_buffer,
                    sizeof(error_buffer),
                    "The dropped file path is too long.");
            }
            else if (DragQueryFileA(drop, 0, path, sizeof(path)) == 0)
            {
                snprintf(
                    error_buffer,
                    sizeof(error_buffer),
                    "Could not read the dropped file path.");
            }
            else
            {
                path_ready = true;
            }
        }
        DragFinish(drop);

        if (app != NULL && path_ready)
        {
            const char *extension = strrchr(path, '.');
            const bool wants_128k = extension != NULL &&
                                    (_stricmp(extension, ".tzx") == 0 ||
                                     _stricmp(extension, ".pzx") == 0 ||
                                     _stricmp(extension, ".z80") == 0 ||
                                     _stricmp(extension, ".sna") == 0 ||
                                     _stricmp(extension, ".szx") == 0);
            bool can_load = true;
            if (wants_128k && (app->machine_kind != APP_MACHINE_CLASSIC ||
                               app->spec.model != SPECTRUM_MODEL_PENTAGON))
            {
                /* Treat drag-and-drop TZX/PZX and snapshot media as
                   targeting a 128K Spectrum unless the media loader
                   subsequently requires a specific model. TAP follows
                   the currently selected 48K/128K policy instead. */
                app_switch_model(hwnd, app, SPECTRUM_MODEL_128K);
                can_load = app->spec.model == SPECTRUM_MODEL_128K;
            }
            if (can_load &&
                !app_load_media_path(
                    hwnd,
                    app,
                    path,
                    wants_128k,
                    error_buffer,
                    sizeof(error_buffer)))
            {
                app_show_error(error_buffer);
            }
        }
        else if (error_buffer[0] != '\0')
        {
            app_show_error(error_buffer);
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT)
        {
            SetCursor(LoadCursorA(NULL, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        if (app != NULL &&
            (app->kempston_mouse_enabled || app->amx_mouse_enabled))
        {
            POINT position = {
                (short)LOWORD(lparam),
                (short)HIWORD(lparam)};
            if (app->mouse_tracking)
            {
                const int delta_x = position.x - app->mouse_last_position.x;
                const int delta_y = position.y - app->mouse_last_position.y;
                app->mouse_x = (uint8_t)(app->mouse_x + delta_x);
                app->mouse_y = (uint8_t)(app->mouse_y - delta_y);
                spectrum_set_mouse(
                    &app->spec,
                    app->mouse_x,
                    app->mouse_y,
                    app->mouse_buttons);
                if (app->amx_mouse_enabled)
                {
                    spectrum_move_amx_mouse(&app->spec, delta_x, -delta_y);
                }
                if (app->machine_kind == APP_MACHINE_NEXT && app->kempston_mouse_enabled)
                    next_machine_move_mouse(&app->next, delta_x, -delta_y);
            }
            else
            {
                TRACKMOUSEEVENT tracking = {
                    sizeof(tracking), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tracking);
                app->mouse_tracking = true;
            }
            app->mouse_last_position = position;
        }
        break;
    case WM_MOUSELEAVE:
        if (app != NULL)
        {
            app->mouse_tracking = false;
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (app != NULL && app->machine_kind == APP_MACHINE_NEXT && app->kempston_mouse_enabled)
        {
            app->next_mouse_wheel_delta += GET_WHEEL_DELTA_WPARAM(wparam);
            next_machine_scroll_mouse(&app->next, app->next_mouse_wheel_delta / WHEEL_DELTA);
            app->next_mouse_wheel_delta %= WHEEL_DELTA;
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        if (app != NULL &&
            (app->kempston_mouse_enabled || app->amx_mouse_enabled))
        {
            uint8_t button = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP
                                 ? ZX_MOUSE_LEFT
                                 : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP
                                        ? ZX_MOUSE_RIGHT
                                        : ZX_MOUSE_MIDDLE);
            const bool pressed =
                msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
                msg == WM_MBUTTONDOWN;
            if (pressed)
            {
                app->mouse_buttons |= button;
                SetCapture(hwnd);
            }
            else
            {
                app->mouse_buttons &= (uint8_t)~button;
                if (app->mouse_buttons == 0 && GetCapture() == hwnd)
                {
                    ReleaseCapture();
                }
            }
            spectrum_set_mouse(
                &app->spec,
                app->mouse_x,
                app->mouse_y,
                app->mouse_buttons);
            if (app->machine_kind == APP_MACHINE_NEXT && app->kempston_mouse_enabled)
                next_machine_set_mouse_buttons(&app->next, app->mouse_buttons);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (app != NULL)
        {
            const bool ctrl_down = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift_down = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt_down = (GetKeyState(VK_MENU) & 0x8000) != 0;

            if (app->machine_kind == APP_MACHINE_NEXT &&
                (wparam == VK_F7 || wparam == VK_F8 || (ctrl_down && wparam == VK_BACK)))
            {
                if (!(lparam & (1L << 30)))
                    SendMessageA(hwnd, WM_COMMAND, wparam == VK_F7 ? APP_MENU_QUICK_SAVE :
                        wparam == VK_F8 ? APP_MENU_QUICK_LOAD : APP_MENU_MACHINE_REWIND, 0);
                return 0;
            }
            if (ctrl_down && shift_down)
            {
                switch ((UINT)wparam)
                {
                case 'A':
                    app_open_assembler_window(app);
                    return 0;
                case 'D':
                    app_open_debugger_window(app);
                    return 0;
                case 'G':
                case 'H':
                    if (app->machine_kind == APP_MACHINE_NEXT)
                    {
                        app_open_inspector(app, wparam == 'H');
                        return 0;
                    }
                    break;
                case 'P':
                    if (app->machine_kind == APP_MACHINE_CLASSIC)
                    {
                        app_open_poke_window(app);
                        return 0;
                    }
                    break;
                default:
                    break;
                }
            }
            if (ctrl_down && !shift_down && !alt_down)
            {
                switch ((UINT)wparam)
                {
                case 'M':
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_SOUND_MUTE, 0);
                    return 0;
                case 'O':
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_OPEN_SNAPSHOT, 0);
                    return 0;
                case 'R':
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_RESET, 0);
                    return 0;
                case 'S':
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_SAVE_SNAPSHOT, 0);
                    return 0;
                case '1':
                case VK_NUMPAD1:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_48K, 0);
                    return 0;
                case '2':
                case VK_NUMPAD2:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_128K, 0);
                    return 0;
                case '3':
                case VK_NUMPAD3:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_PLUS3, 0);
                    return 0;
                case '4':
                case VK_NUMPAD4:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_PLUS2, 0);
                    return 0;
                case '5':
                case VK_NUMPAD5:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_PLUS2A, 0);
                    return 0;
                case '6':
                case VK_NUMPAD6:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_NEXT, 0);
                    return 0;
                case '7':
                case VK_NUMPAD7:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_PENTAGON, 0);
                    return 0;
                default:
                    break;
                }
            }
            if (alt_down)
            {
                if ((UINT)wparam == VK_F4)
                {
                    SendMessageA(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }
                if ((UINT)wparam == VK_F5)
                {
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_MULTIFACE_NMI, 0);
                    return 0;
                }
            }
            if (!ctrl_down && !shift_down && !alt_down)
            {
                switch ((UINT)wparam)
                {
                case VK_F3:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_PLAY_TAPE, 0);
                    return 0;
                case VK_F4:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_STOP_TAPE, 0);
                    return 0;
                case VK_F2:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_PAUSE, 0);
                    return 0;
                case VK_F6:
                    if ((lparam & (1u << 30)) == 0)
                    {
                        UINT speed_command = APP_MENU_MACHINE_SPEED_1X;
                        if (app->speed_multiplier == 1)
                        {
                            speed_command = APP_MENU_MACHINE_SPEED_2X;
                        }
                        else if (app->speed_multiplier == 2)
                        {
                            speed_command = APP_MENU_MACHINE_SPEED_4X;
                        }
                        else if (app->speed_multiplier == 4)
                        {
                            speed_command = APP_MENU_MACHINE_SPEED_8X;
                        }
                        SendMessageA(hwnd, WM_COMMAND, speed_command, 0);
                    }
                    return 0;
                case VK_F1:
                    if ((lparam & (1u << 30)) == 0)
                        SendMessageA(hwnd, WM_COMMAND, APP_MENU_HELP_CONTENTS, 0);
                    return 0;
                case VK_F11:
                    SendMessageA(hwnd, WM_COMMAND, APP_MENU_VIEW_FULLSCREEN, 0);
                    return 0;
                case VK_BACK:
                    /* Backspace is the rewind shortcut on classic machines.
                       The Next has no rewind history, so it keeps the normal
                       Spectrum DELETE mapping there. */
                    if (app->machine_kind == APP_MACHINE_CLASSIC)
                    {
                        if ((lparam & (1u << 30)) == 0)
                        {
                            SendMessageA(hwnd, WM_COMMAND, APP_MENU_MACHINE_REWIND, 0);
                        }
                        return 0;
                    }
                    break;
                case VK_ESCAPE:
                    if (app->fullscreen)
                    {
                        app_set_fullscreen(hwnd, app, false);
                        return 0;
                    }
                    break;
                default:
                    break;
                }
            }
            app_handle_key_down(app, wparam, lparam);
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (app != NULL)
        {
            app_handle_key_up(app, wparam);
        }
        return 0;
    case WM_KILLFOCUS:
        if (app != NULL)
        {
            app_release_all_keys(app);
            app->mouse_buttons = 0;
            app->mouse_tracking = false;
            spectrum_set_mouse(
                &app->spec, app->mouse_x, app->mouse_y, 0);
            next_machine_set_mouse_buttons(&app->next, 0);
        }
        return 0;
    case WM_ENTERSIZEMOVE:
        app_set_modal_loop_timer(app, hwnd, true);
        return 0;
    case WM_EXITSIZEMOVE:
        app_set_modal_loop_timer(app, hwnd, false);
        return 0;
    case WM_ENTERMENULOOP:
        app_set_modal_loop_timer(app, hwnd, true);
        return 0;
    case WM_INITMENUPOPUP:
        /* Software can change the Next's CPU speed at any time, so refresh
           the MHz shown beside each speed setting when a menu opens. */
        if (app != NULL)
        {
            app_update_runtime_menu(hwnd, app);
            app_slot_previews(app, (HMENU)wparam);
        }
        break;
    case WM_EXITMENULOOP:
        app_set_modal_loop_timer(app, hwnd, false);
        return 0;
    case WM_TIMER:
        if (app != NULL && wparam == APP_TIMER_MODAL_LOOP)
        {
            app_tick_emulator(app);
            return 0;
        }
        break;
    case APP_MSG_TZX_SELECT_REQUEST:
        if (app != NULL && app->load_shutting_down)
        {
            /* Answer -1 without a popup while the window is being
               destroyed; the worker then cancels the load. */
            return 0;
        }
        if (app != NULL)
        {
            AppTzxSelectRequest *request = (AppTzxSelectRequest *)lparam;
            HMENU choice_menu = CreatePopupMenu();
            if (request != NULL && choice_menu != NULL)
            {
                RECT window_rect;
                UINT command;
                AppendMenuA(
                    choice_menu,
                    MF_STRING | MF_DISABLED,
                    0,
                    "Select tape option");
                AppendMenuA(choice_menu, MF_SEPARATOR, 0, NULL);
                for (size_t index = 0; index < request->count; ++index)
                {
                    const char *description = request->descriptions[index];
                    AppendMenuA(
                        choice_menu,
                        MF_STRING,
                        (UINT_PTR)(index + 1u),
                        description != NULL && description[0] != '\0'
                            ? description
                            : "(unnamed option)");
                }
                GetWindowRect(hwnd, &window_rect);
                SetForegroundWindow(hwnd);
                command = TrackPopupMenu(
                    choice_menu,
                    TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN,
                    (window_rect.left + window_rect.right) / 2,
                    (window_rect.top + window_rect.bottom) / 2,
                    0,
                    hwnd,
                    NULL);
                request->selection = command > 0
                                         ? (int)(command - 1u)
                                         : -1;
            }
            if (choice_menu != NULL)
            {
                DestroyMenu(choice_menu);
            }
            return 0;
        }
        break;
    case APP_MSG_TAPE_LOAD_COMPLETE:
        if (app != NULL)
        {
            AppTapeLoadJob *job = (AppTapeLoadJob *)lparam;
            app->tape_load_in_progress = false;
            if (job != NULL)
            {
                if (!job->ok)
                {
                    app_show_error(job->error);
                }
                else if (!app_apply_loaded_tape(
                             hwnd,
                             app,
                             &job->tape,
                             job->path,
                             job->assume_128k,
                             job->error,
                             sizeof(job->error)))
                {
                    app_show_error(job->error);
                }
                else
                {
                    app_add_recent_media(app, job->source_path);
                    app_rewind_clear(app);
                }
                /* The worker already discarded the media for a failed
                   load; only the success path discards here. */
                if (job->ok)
                {
                    tape_discard(&job->tape);
                }
                free(job);
            }
            return 0;
        }
        break;
    case APP_MSG_SNAPSHOT_LOAD_COMPLETE:
        if (app != NULL)
        {
            AppSnapshotLoadJob *job = (AppSnapshotLoadJob *)lparam;
            app->snapshot_load_in_progress = false;
            if (job != NULL)
            {
                if (!job->ok)
                {
                    app_show_error(job->error);
                }
                else if (!app_apply_loaded_snapshot(hwnd, app, job, job->error, sizeof(job->error)))
                {
                    app_show_error(job->error);
                }
                else
                {
                    app_add_recent_media(app, job->source_path);
                    app_rewind_clear(app);
                }
                /* The worker already freed the buffer for a failed load;
                   only the success path frees it here. */
                if (job->ok)
                {
                    free(job->data);
                }
                free(job);
            }
            return 0;
        }
        break;
    case WM_COMMAND:
        if (app != NULL &&
            app->machine_kind == APP_MACHINE_NEXT &&
            app_command_is_classic_only(LOWORD(wparam)))
        {
            return 0;
        }
        if (app != NULL)
        {
            if (LOWORD(wparam) >= APP_MENU_SLOT && LOWORD(wparam) < APP_MENU_SLOT + 10)
            {
                app->quick_slot = LOWORD(wparam) - APP_MENU_SLOT;
                app_update_runtime_menu(hwnd, app);
                return 0;
            }
            switch (LOWORD(wparam))
            {
            case APP_MENU_GRAPHICS:
            case APP_MENU_HARDWARE:
                app_open_inspector(app, LOWORD(wparam) == APP_MENU_HARDWARE);
                return 0;
            case APP_MENU_QUICK_SAVE:
            case APP_MENU_QUICK_LOAD:
                app_quick_state(hwnd, app, LOWORD(wparam) == APP_MENU_QUICK_SAVE, app->quick_slot);
                return 0;
            case APP_MENU_NEXT_AUTOSAVE:
                app->next_autosave = !app->next_autosave;
                app_save_toggle("next_autosave", app->next_autosave);
                app_update_runtime_menu(hwnd, app);
                return 0;
            case APP_MENU_NEXT_RESUME:
                app_quick_state(hwnd, app, false, 10);
                return 0;
            case APP_MENU_TAPE_OPEN:
            case APP_MENU_FILE_OPEN_SNAPSHOT:
            {
                OPENFILENAMEA ofn;
                char path[MAX_PATH];
                char error_buffer[256];

                ZeroMemory(&ofn, sizeof(ofn));
                ZeroMemory(path, sizeof(path));
                ZeroMemory(error_buffer, sizeof(error_buffer));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter =
                    "ZX Spectrum Files (*.nex;*.snx;*.nstate;*.zip;*.tap;*.tzx;*.pzx;*.mdr;*.rmd;*.dsk;*.mgt;*.img;*.d40;*.d80;*.trd;*.scl;*.sad;*.sdf;*.opd;*.opu;*.fdi;*.udi;*.td0;*.scr;*.z80;*.sna;*.szx)\0*.nex;*.snx;*.nstate;*.zip;*.tap;*.tzx;*.pzx;*.mdr;*.rmd;*.dsk;*.mgt;*.img;*.d40;*.d80;*.trd;*.scl;*.sad;*.sdf;*.opd;*.opu;*.fdi;*.udi;*.td0;*.scr;*.z80;*.sna;*.szx\0"
                    "ZX Spectrum Next Programs (*.nex;*.snx;*.nstate)\0*.nex;*.snx;*.nstate\0"
                    "ZIP Archives (*.zip)\0*.zip\0"
                    "Tape Images (*.tap;*.tzx;*.pzx)\0*.tap;*.tzx;*.pzx\0"
                    "Microdrive Cartridges (*.mdr;*.rmd)\0*.mdr;*.rmd\0"
                    "Spectrum +3 Disks (*.dsk)\0*.dsk\0"
                    "MGT/+D Disk Images (*.mgt)\0*.mgt\0"
                    "MGT/IMG Disk Images (*.img)\0*.img\0"
                    "Didaktik Disk Images (*.d40;*.d80)\0*.d40;*.d80\0"
                    "TR-DOS Disk Images (*.trd)\0*.trd\0"
                    "TR-DOS Archives (*.scl)\0*.scl\0"
                    "SAM Disk Images (*.sad)\0*.sad\0"
                    "SAM Track Images (*.sdf)\0*.sdf\0"
                    "Opus Discovery Images (*.opd;*.opu)\0*.opd;*.opu\0"
                    "FDI Disk Images (*.fdi)\0*.fdi\0"
                    "UDI Disk Images (*.udi)\0*.udi\0"
                    "TeleDisk Images (*.td0)\0*.td0\0"
                    "Spectrum Screens (*.scr)\0*.scr\0"
                    "ZX Spectrum Snapshots (*.z80;*.sna;*.szx)\0*.z80;*.sna;*.szx\0"
                    "All Files (*.*)\0*.*\0";
                if (LOWORD(wparam) == APP_MENU_TAPE_OPEN)
                    ofn.lpstrFilter = "Tape Images (*.tap;*.tzx;*.pzx)\0*.tap;*.tzx;*.pzx\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags =
                    OFN_FILEMUSTEXIST |
                    OFN_PATHMUSTEXIST |
                    OFN_HIDEREADONLY |
                    OFN_NOCHANGEDIR;
                ofn.lpstrDefExt = "tap";

                if (GetOpenFileNameA(&ofn))
                {
                    if (LOWORD(wparam) == APP_MENU_TAPE_OPEN &&
                        !app_is_tape_extension(strrchr(path, '.')))
                    {
                        app_show_error("Choose a TAP, TZX, or PZX tape image.");
                    }
                    else if (!app_load_media_path(
                            hwnd,
                            app,
                            path,
                            false,
                            error_buffer,
                            sizeof(error_buffer)))
                    {
                        app_show_error(error_buffer);
                    }
                }
                return 0;
            }
            case APP_MENU_FILE_SAVE_SNAPSHOT:
            {
                OPENFILENAMEA ofn;
                char path[MAX_PATH] = "snapshot";
                char error_buffer[256];
                ZeroMemory(&ofn, sizeof(ofn));
                ZeroMemory(error_buffer, sizeof(error_buffer));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = app->machine_kind == APP_MACHINE_NEXT ?
                    "Next state (*.nstate)\0*.nstate\0" :
                    "Z80 Snapshots (*.z80)\0*.z80\0"
                    "SNA Snapshots (*.sna)\0*.sna\0"
                    "ZX-State Snapshots (*.szx)\0*.szx\0"
                    "All Files (*.*)\0*.*\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags =
                    OFN_OVERWRITEPROMPT |
                    OFN_PATHMUSTEXIST |
                    OFN_NOCHANGEDIR;
                ofn.lpstrDefExt = app->machine_kind == APP_MACHINE_NEXT ? "nstate" : "z80";
                if (GetSaveFileNameA(&ofn))
                {
                    const char *extension = strrchr(path, '.');
                    bool saved = app->machine_kind == APP_MACHINE_NEXT ?
                        app_save_next_state(app, path, error_buffer, sizeof(error_buffer)) :
                        extension != NULL &&
                                         _stricmp(extension, ".sna") == 0
                                     ? spectrum_save_snapshot_sna_file(
                                           &app->spec, path, error_buffer, sizeof(error_buffer))
                                     : extension != NULL && _stricmp(extension, ".szx") == 0
                                         ? spectrum_save_snapshot_szx_file(
                                               &app->spec, path, error_buffer, sizeof(error_buffer))
                                         : spectrum_save_snapshot_z80_file(
                                           &app->spec, path, error_buffer, sizeof(error_buffer));
                    if (!saved)
                        app_show_error(error_buffer);
                }
                return 0;
            }
            case APP_MENU_FILE_SAVE_SCREEN:
            {
                OPENFILENAMEA ofn;
                char path[MAX_PATH] = "screen.scr";
                char error_buffer[256];
                ZeroMemory(&ofn, sizeof(ofn));
                ZeroMemory(error_buffer, sizeof(error_buffer));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter =
                    "Spectrum Screens (*.scr)\0*.scr\0"
                    "All Files (*.*)\0*.*\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags =
                    OFN_OVERWRITEPROMPT |
                    OFN_PATHMUSTEXIST |
                    OFN_NOCHANGEDIR;
                ofn.lpstrDefExt = "scr";
                if (GetSaveFileNameA(&ofn) &&
                    !spectrum_save_screen_scr_file(
                        &app->spec,
                        path,
                        error_buffer,
                        sizeof(error_buffer)))
                {
                    app_show_error(error_buffer);
                }
                return 0;
            }
            case APP_MENU_FILE_SAVE_PROGRAM_TAPE:
                app_save_to_tap(hwnd, app, true);
                return 0;
            case APP_MENU_FILE_SAVE_RAM_TAPE:
                app_save_to_tap(hwnd, app, false);
                return 0;
            case APP_MENU_DISK_SAVE:
            {
                char error_buffer[256];
                if (!dsk_save_file(
                        &app->disk,
                        error_buffer,
                        sizeof(error_buffer)))
                {
                    app_show_error(error_buffer);
                }
                return 0;
            }
            case APP_MENU_IF1_SERIAL_INPUT:
            case APP_MENU_IF1_SERIAL_OUTPUT:
                if (app->machine_kind == APP_MACHINE_CLASSIC && app->spec.machine.interface1_enabled)
                    app_if1_serial_open(hwnd, app, LOWORD(wparam) == APP_MENU_IF1_SERIAL_OUTPUT);
                else
                    app_show_error("Enable Interface 1 on a 48K, 128K or +2 Spectrum first.");
                return 0;
            case APP_MENU_IF1_SERIAL_CLEAR:
                if (app->if1_serial.input != NULL)
                    fclose(app->if1_serial.input);
                if (app->if1_serial.output != NULL)
                    fclose(app->if1_serial.output);
                app->if1_serial.input = NULL;
                app->if1_serial.output = NULL;
                return 0;
            case APP_MENU_IF1_BAUD_BASE:
            case APP_MENU_IF1_BAUD_BASE + 1:
            case APP_MENU_IF1_BAUD_BASE + 2:
            case APP_MENU_IF1_BAUD_BASE + 3:
            case APP_MENU_IF1_BAUD_BASE + 4:
            {
                static const uint32_t rates[] = {1200, 2400, 4800, 9600, 19200};
                app->if1_serial.baud = rates[LOWORD(wparam) - APP_MENU_IF1_BAUD_BASE];
                app->if1_serial.receiving = false;
                app->if1_serial.transmitting = false;
                CheckMenuRadioItem(app_window_menu(hwnd), APP_MENU_IF1_BAUD_BASE,
                    APP_MENU_IF1_BAUD_BASE + 4, LOWORD(wparam), MF_BYCOMMAND);
                return 0;
            }
            case APP_MENU_DISK_NEW:
            {
                OPENFILENAMEA ofn = {0};
                char path[MAX_PATH] = {0};
                char error_buffer[256] = {0};
                DskImage disk;
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = "Spectrum +3 Disk (*.dsk)\0*.dsk\0";
                ofn.lpstrDefExt = "dsk";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
                if (GetSaveFileNameA(&ofn) &&
                    app_confirm_discard_disk_changes(hwnd, app, "Insert a blank disk"))
                {
                    dsk_init(&disk);
                    if (dsk_create_blank(&disk, error_buffer, sizeof(error_buffer)))
                    {
                        snprintf(disk.path, sizeof(disk.path), "%s", path);
                        if (dsk_save_file(&disk, error_buffer, sizeof(error_buffer)))
                            app_insert_loaded_disk(hwnd, app, &disk, path, error_buffer, sizeof(error_buffer));
                        dsk_discard(&disk);
                    }
                    if (error_buffer[0] != '\0')
                        app_show_error(error_buffer);
                }
                return 0;
            }
            case APP_MENU_NEXT_SD_OPEN:
            case APP_MENU_NEXT_SD2_OPEN:
            {
                OPENFILENAMEA ofn = {0};
                char path[MAX_PATH] = {0};
                char error_buffer[256] = {0};

                if (app->machine_kind != APP_MACHINE_NEXT)
                    return 0;
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = "SD Card Images (*.img)\0*.img\0All Files (*.*)\0*.*\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameA(&ofn))
                {
                    const bool second = LOWORD(wparam) == APP_MENU_NEXT_SD2_OPEN;
                    if (!second && app->next_sd_folder_backed)
                    {
                        app_next_sd_flush_folder(app);
                        app->next_sd_folder_backed = false;
                    }
                    NextSdCard *card = second ? &app->next.sd_card_2 : &app->next.sd_card;
                    if (next_sd_open_image(card, path, true, error_buffer, sizeof(error_buffer)) ||
                        next_sd_open_image(card, path, false, error_buffer, sizeof(error_buffer)))
                    {
                        app_rewind_clear(app);
                        if (second)
                        {
                            next_machine_write_port(&app->next, 0xE7, app->next.sd_chip_select);
                            app_update_runtime_menu(hwnd, app);
                        }
                        else
                        {
                            app->next_sd_override = true;
                            SendMessageA(hwnd, WM_COMMAND, APP_MENU_FILE_RESET, 0);
                        }
                    }
                    else
                    {
                        app_show_error(error_buffer);
                    }
                }
                return 0;
            }
            case APP_MENU_NEXT_SD2_EJECT:
                if (app->machine_kind == APP_MACHINE_NEXT)
                {
                    next_sd_close(&app->next.sd_card_2);
                    app_rewind_clear(app);
                    app_update_runtime_menu(hwnd, app);
                }
                return 0;
            case APP_MENU_DISK_OPEN:
            case APP_MENU_DISK2_OPEN:
            {
                OPENFILENAMEA ofn;
                char path[MAX_PATH];
                char error_buffer[256];
                ZeroMemory(&ofn, sizeof(ofn));
                ZeroMemory(path, sizeof(path));
                ZeroMemory(error_buffer, sizeof(error_buffer));
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = "Disk Images (*.dsk;*.mgt;*.img;*.d40;*.d80;*.trd;*.scl;*.sad;*.sdf;*.opd;*.opu;*.fdi;*.udi;*.td0)\0*.dsk;*.mgt;*.img;*.d40;*.d80;*.trd;*.scl;*.sad;*.sdf;*.opd;*.opu;*.fdi;*.udi;*.td0\0All Files (*.*)\0*.*\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
                if (GetOpenFileNameA(&ofn))
                {
                    if (LOWORD(wparam) == APP_MENU_DISK_OPEN)
                    {
                        if (app_confirm_discard_disk_changes(hwnd, app, "Insert another disk") &&
                            !app_load_disk_file(hwnd, app, path, error_buffer, sizeof(error_buffer)))
                            app_show_error(error_buffer);
                    }
                    else
                    {
                        if (app_confirm_discard_disk2_changes(hwnd, app) &&
                            !app_load_disk2_file(app, path, error_buffer, sizeof(error_buffer)))
                            app_show_error(error_buffer);
                        app_update_disk2_menu(hwnd, &app->disk2);
                    }
                }
                return 0;
            }
            case APP_MENU_DISK2_SAVE:
            {
                char error_buffer[256];
                if (!dsk_save_file(&app->disk2, error_buffer, sizeof(error_buffer)))
                    app_show_error(error_buffer);
                return 0;
            }
            case APP_MENU_DISK2_EJECT:
                dsk_discard(&app->disk2);
                spectrum_notify_disk_changed(&app->spec);
                app_update_disk2_menu(hwnd, &app->disk2);
                return 0;
            case APP_MENU_DISK_EJECT:
                if (app_confirm_discard_disk_changes(hwnd, app, "Eject the disk"))
                {
                    app_eject_disk(hwnd, app);
                }
                return 0;
            case APP_MENU_TAPE_RECORD:
                app_toggle_tape_recording(hwnd, app);
                return 0;
            case APP_MENU_FILE_PLAY_TAPE:
                app_play_tape(app);
                return 0;
            case APP_MENU_FILE_STOP_TAPE:
                app_stop_tape(app);
                return 0;
            case APP_MENU_FILE_AUTOLOAD_TAPES:
                app->tape_autoload_enabled = !app->tape_autoload_enabled;
                app_save_tape_autoload(app->tape_autoload_enabled);
                app_update_tape_menu(
                    hwnd,
                    app->tape_autoload_enabled,
                    app->fast_tape_loading_enabled);
                return 0;
            case APP_MENU_FILE_FAST_TAPE_LOADING:
                app->fast_tape_loading_enabled = !app->fast_tape_loading_enabled;
                app->tape_auto_stop_armed =
                    app->fast_tape_loading_enabled && app->tape.playing;
                app->tape_input_seen = false;
                app->tape_input_reads_this_frame = 0;
                app->tape_loader_idle_frames = 0;
                app_save_fast_tape_loading(app->fast_tape_loading_enabled);
                app_update_tape_menu(
                    hwnd,
                    app->tape_autoload_enabled,
                    app->fast_tape_loading_enabled);
                return 0;
            case APP_MENU_FILE_RESET:
                app_autotype_clear(app);
                app_release_all_keys(app);
                app_audio_flush(app);
                tape_stop(&app->tape);
                if (app->machine_kind == APP_MACHINE_NEXT)
                {
                    next_machine_reset(&app->next);
                    app_rewind_clear(app);
                    tape_rewind(&app->tape, 3500000);
                    app_debug_machine_changed(app);
                }
                else
                {
                    spectrum_reset(&app->spec);
                    app_apply_joystick_mask(app);
                    spectrum_set_mouse(
                        &app->spec,
                        app->mouse_x,
                        app->mouse_y,
                        app->mouse_buttons);
                    tape_rewind(&app->tape, (uint32_t)app->spec.machine.freq_hz);
                    app_rewind_clear(app);
                    app_debug_machine_changed(app);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            case APP_MENU_SOUND_MUTE:
                app->audio.muted = !app->audio.muted;
                app_audio_flush(app);
                app_audio_service(app);
                app_save_sound_muted(app->audio.muted);
                app_update_sound_menu(hwnd, app);
                return 0;
            case APP_MENU_SOUND_FULLER_AY:
                app->fuller_audio_enabled = !app->fuller_audio_enabled;
                spectrum_set_expansion_audio(
                    &app->spec,
                    app->fuller_audio_enabled,
                    app->specdrum_enabled,
                    app->covox_enabled);
                app_save_toggle("fuller_audio", app->fuller_audio_enabled);
                app_rewind_clear(app);
                app_update_sound_menu(hwnd, app);
                return 0;
            case APP_MENU_SOUND_SPECDRUM:
                app->specdrum_enabled = !app->specdrum_enabled;
                spectrum_set_expansion_audio(
                    &app->spec,
                    app->fuller_audio_enabled,
                    app->specdrum_enabled,
                    app->covox_enabled);
                app_save_toggle("specdrum", app->specdrum_enabled);
                app_rewind_clear(app);
                app_update_sound_menu(hwnd, app);
                return 0;
            case APP_MENU_SOUND_COVOX:
                app->covox_enabled = !app->covox_enabled;
                spectrum_set_expansion_audio(
                    &app->spec,
                    app->fuller_audio_enabled,
                    app->specdrum_enabled,
                    app->covox_enabled);
                app_save_toggle("covox", app->covox_enabled);
                app_rewind_clear(app);
                app_update_sound_menu(hwnd, app);
                return 0;
            case APP_MENU_SOUND_USPEECH:
                app->uspeech_enabled = !app->uspeech_enabled;
                spectrum_set_uspeech_enabled(&app->spec, app->uspeech_enabled);
                app_save_toggle("uspeech", app->uspeech_enabled);
                app_rewind_clear(app);
                app_update_sound_menu(hwnd, app);
                return 0;
            case APP_MENU_MACHINE_48K:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_48K);
                return 0;
            case APP_MENU_MACHINE_PENTAGON:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_PENTAGON);
                return 0;
            case APP_MENU_MACHINE_128K:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_128K);
                return 0;
            case APP_MENU_MACHINE_PLUS2:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_PLUS2);
                return 0;
            case APP_MENU_MACHINE_PLUS2A:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_PLUS2A);
                return 0;
            case APP_MENU_MACHINE_PLUS3:
                app_switch_model(hwnd, app, SPECTRUM_MODEL_PLUS3);
                return 0;
            case APP_MENU_MACHINE_NEXT:
            {
                char error_buffer[256];
                if (!app_switch_next(hwnd, app, error_buffer, sizeof(error_buffer)))
                {
                    app_show_error(error_buffer);
                }
                return 0;
            }
            case APP_MENU_MACHINE_PAUSE:
                if (app->debug.paused)
                {
                    app_debug_resume(app);
                }
                else
                {
                    app_debug_pause(app);
                }
                app->emulation_accumulator_ms = 0.0;
                app_audio_flush(app);
                QueryPerformanceCounter(&app->last_tick);
                app_update_runtime_menu(hwnd, app);
                app_debug_refresh_window(app);
                return 0;
            case APP_MENU_MACHINE_SPEED_1X:
            case APP_MENU_MACHINE_SPEED_2X:
            case APP_MENU_MACHINE_SPEED_4X:
            case APP_MENU_MACHINE_SPEED_8X:
                if (LOWORD(wparam) == APP_MENU_MACHINE_SPEED_2X)
                {
                    app->speed_multiplier = 2;
                }
                else if (LOWORD(wparam) == APP_MENU_MACHINE_SPEED_4X)
                {
                    app->speed_multiplier = 4;
                }
                else if (LOWORD(wparam) == APP_MENU_MACHINE_SPEED_8X)
                {
                    app->speed_multiplier = 8;
                }
                else
                {
                    app->speed_multiplier = 1;
                }
                app->emulation_accumulator_ms = 0.0;
                app->achieved_speed = (double)app->speed_multiplier;
                app_audio_flush(app);
                QueryPerformanceCounter(&app->last_tick);
                app_save_speed_multiplier(app->speed_multiplier);
                app_update_runtime_menu(hwnd, app);
                return 0;
            case APP_MENU_MACHINE_REWIND:
                if (!app_rewind_restore_oldest(app))
                {
                    MessageBeep(MB_ICONINFORMATION);
                }
                return 0;
            case APP_MENU_MACHINE_CUSTOM_ROM:
                app_load_custom_rom(hwnd, app);
                return 0;
            case APP_MENU_MACHINE_MULTIFACE:
                if (app->spec.multiface_rom_loaded ||
                    app->spec.machine.multiface_16k_ram_mode)
                {
                    app->multiface_enabled = !app->multiface_enabled;
                    spectrum_set_multiface_enabled(
                        &app->spec, app->multiface_enabled);
                    app_save_toggle("multiface", app->multiface_enabled);
                    app_rewind_clear(app);
                    app_update_runtime_menu(hwnd, app);
                }
                return 0;
            case APP_MENU_MACHINE_MULTIFACE_NMI:
                if (app->multiface_enabled &&
                    (app->spec.multiface_rom_loaded ||
                     app->spec.machine.multiface_16k_ram_mode))
                {
                    spectrum_multiface_nmi(&app->spec);
                    app_rewind_clear(app);
                }
                return 0;
            case APP_MENU_DISK_MGT_PLUSD:
            case APP_MENU_DISK_MGT_DISCIPLE:
                if (app->machine_kind == APP_MACHINE_CLASSIC)
                {
                    const bool disciple = LOWORD(wparam) == APP_MENU_DISK_MGT_DISCIPLE;
                    if ((disciple ? app->spec.disciple_rom_loaded : app->spec.plusd_rom_loaded) &&
                        app->disciple_interface != disciple)
                    {
                        app_autotype_clear(app);
                        app_release_all_keys(app);
                        app_audio_flush(app);
                        app->disciple_interface = disciple;
                        app_save_toggle("disciple_interface", disciple);
                        if (app->disk.inserted &&
                            app->disk.controller == DSK_INTERFACE_MGT)
                        {
                            /* The DOS in RAM belongs to the other interface. */
                            app_select_disk_controller(
                                &app->spec.machine, DSK_INTERFACE_MGT, disciple,
                                app->spec.interface1_rom_loaded);
                            spectrum_notify_disk_changed(&app->spec);
                            spectrum_reset(&app->spec);
                            app_apply_joystick_mask(app);
                            app_rewind_clear(app);
                        }
                        else
                        {
                            app_apply_mgt_interface(app);
                        }
                    }
                }
                app_update_runtime_menu(hwnd, app);
                return 0;
            case APP_MENU_MACHINE_NEXT_NMI:
                if (app->machine_kind == APP_MACHINE_NEXT)
                    next_machine_press_nmi(&app->next);
                return 0;
            case APP_MENU_MACHINE_NEXT_DRIVE:
                if (app->machine_kind == APP_MACHINE_NEXT)
                    next_machine_press_drive(&app->next);
                return 0;
            case APP_MENU_MACHINE_HOST_NETWORKING:
                app->host_networking_enabled = !app->host_networking_enabled;
                next_machine_set_host_networking(
                    &app->next, app->host_networking_enabled);
                app_save_toggle("next_host_networking",
                                app->host_networking_enabled);
                app_update_runtime_menu(hwnd, app);
                return 0;
            case APP_MENU_MACHINE_NEXT_PI_UART:
                if (app->machine_kind == APP_MACHINE_NEXT)
                {
                    const bool enable = !next_wifi_pi_listening(app->next.wifi);
                    if (!next_wifi_set_pi_listener(app->next.wifi, enable, 8765))
                        app_show_error("Unable to open the Pi accelerator UART on 127.0.0.1:8765.");
                    app_update_runtime_menu(hwnd, app);
                }
                return 0;
            case APP_MENU_VIEW_FULLSCREEN:
                app_set_fullscreen(hwnd, app, !app->fullscreen);
                return 0;
            case APP_MENU_VIEW_INTEGER_SCALING:
                app->integer_scaling = !app->integer_scaling;
                app_update_runtime_menu(hwnd, app);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            case APP_MENU_VIEW_SCANLINES:
                app->crt_scanlines = !app->crt_scanlines;
                app_save_toggle("crt_scanlines", app->crt_scanlines);
                app_update_runtime_menu(hwnd, app);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            case APP_MENU_INPUT_JOYSTICK_NONE:
            case APP_MENU_INPUT_JOYSTICK_CURSOR:
            case APP_MENU_INPUT_JOYSTICK_WASD:
            case APP_MENU_INPUT_JOYSTICK_QAOP:
                app_release_all_keys(app);
                app->keyboard_joystick_preset = (KeyboardJoystickPreset)(LOWORD(wparam) - APP_MENU_INPUT_JOYSTICK_NONE);
                app_save_keyboard_joystick(app->keyboard_joystick_preset);
                app_update_input_menu(hwnd, app);
                return 0;
            case APP_MENU_INPUT_PROTOCOL_KEMPSTON:
            case APP_MENU_INPUT_PROTOCOL_SINCLAIR_1:
            case APP_MENU_INPUT_PROTOCOL_SINCLAIR_2:
            case APP_MENU_INPUT_PROTOCOL_CURSOR:
            case APP_MENU_INPUT_PROTOCOL_FULLER:
                app_release_all_keys(app);
                if (LOWORD(wparam) == APP_MENU_INPUT_PROTOCOL_SINCLAIR_1)
                {
                    app->joystick_type = ZX_JOYSTICKTYPE_SINCLAIR_1;
                }
                else if (LOWORD(wparam) == APP_MENU_INPUT_PROTOCOL_SINCLAIR_2)
                {
                    app->joystick_type = ZX_JOYSTICKTYPE_SINCLAIR_2;
                }
                else if (LOWORD(wparam) == APP_MENU_INPUT_PROTOCOL_CURSOR)
                {
                    app->joystick_type = ZX_JOYSTICKTYPE_CURSOR;
                }
                else if (LOWORD(wparam) == APP_MENU_INPUT_PROTOCOL_FULLER)
                {
                    app->joystick_type = ZX_JOYSTICKTYPE_FULLER;
                }
                else
                {
                    app->joystick_type = ZX_JOYSTICKTYPE_KEMPSTON;
                }
                spectrum_set_joystick_type(&app->spec, app->joystick_type);
                app_apply_joystick_mask(app);
                app_rewind_clear(app);
                app_save_joystick_type(app->joystick_type);
                app_update_input_menu(hwnd, app);
                return 0;
            case APP_MENU_INPUT_KEMPSTON_MOUSE:
                app->kempston_mouse_enabled = !app->kempston_mouse_enabled;
                next_machine_set_mouse_buttons(&app->next, 0);
                app->next_mouse_wheel_delta = 0;
                if (app->kempston_mouse_enabled)
                {
                    app->amx_mouse_enabled = false;
                }
                app->mouse_tracking = false;
                if (!app->kempston_mouse_enabled && !app->amx_mouse_enabled)
                {
                    app->mouse_buttons = 0;
                }
                spectrum_set_kempston_mouse_enabled(
                    &app->spec, app->kempston_mouse_enabled);
                spectrum_set_amx_mouse_enabled(
                    &app->spec, app->amx_mouse_enabled);
                spectrum_set_mouse(
                    &app->spec,
                    app->mouse_x,
                    app->mouse_y,
                    app->mouse_buttons);
                app_rewind_clear(app);
                app_save_kempston_mouse_enabled(app->kempston_mouse_enabled);
                app_save_toggle("amx_mouse", app->amx_mouse_enabled);
                app_update_input_menu(hwnd, app);
                return 0;
            case APP_MENU_INPUT_AMX_MOUSE:
                next_machine_set_mouse_buttons(&app->next, 0);
                app->amx_mouse_enabled = !app->amx_mouse_enabled;
                if (app->amx_mouse_enabled)
                {
                    app->kempston_mouse_enabled = false;
                }
                app->mouse_tracking = false;
                if (!app->kempston_mouse_enabled && !app->amx_mouse_enabled)
                {
                    app->mouse_buttons = 0;
                }
                spectrum_set_kempston_mouse_enabled(
                    &app->spec, app->kempston_mouse_enabled);
                spectrum_set_amx_mouse_enabled(
                    &app->spec, app->amx_mouse_enabled);
                spectrum_set_mouse(
                    &app->spec,
                    app->mouse_x,
                    app->mouse_y,
                    app->mouse_buttons);
                app_rewind_clear(app);
                app_save_kempston_mouse_enabled(app->kempston_mouse_enabled);
                app_save_toggle("amx_mouse", app->amx_mouse_enabled);
                app_update_input_menu(hwnd, app);
                return 0;
            case APP_MENU_RECENT_MEDIA_CLEAR:
                ZeroMemory(app->recent_media, sizeof(app->recent_media));
                app->recent_media_count = 0;
                app_save_recent_media(app);
                app_update_recent_menu(hwnd, app);
                return 0;
            case APP_MENU_TOOLS_ASSEMBLER:
                app_open_assembler_window(app);
                return 0;
            case APP_MENU_TOOLS_DEBUGGER:
                app_open_debugger_window(app);
                return 0;
            case APP_MENU_TOOLS_POKE:
                app_open_poke_window(app);
                return 0;
            case APP_MENU_HELP_CONTENTS:
                app_open_help(hwnd, "start.html");
                return 0;
            case APP_MENU_FILE_EXIT:
                SendMessageA(hwnd, WM_CLOSE, 0, 0);
                return 0;
            default:
                if (LOWORD(wparam) >= APP_MENU_RECENT_MEDIA_BASE &&
                    LOWORD(wparam) < APP_MENU_RECENT_MEDIA_BASE + APP_RECENT_MEDIA_COUNT)
                {
                    const size_t index =
                        LOWORD(wparam) - APP_MENU_RECENT_MEDIA_BASE;
                    if (index < app->recent_media_count)
                    {
                        char path[MAX_PATH];
                        char error_buffer[256];
                        snprintf(path, sizeof(path), "%s", app->recent_media[index]);
                        if (!app_load_media_path(
                                hwnd,
                                app,
                                path,
                                false,
                                error_buffer,
                                sizeof(error_buffer)))
                        {
                            app_show_error(error_buffer);
                        }
                    }
                    return 0;
                }
                if (LOWORD(wparam) >= APP_MENU_MICRODRIVE_NEW_BASE &&
                    LOWORD(wparam) < APP_MENU_MICRODRIVE_NEW_BASE + MICRODRIVE_COUNT)
                {
                    OPENFILENAMEA ofn;
                    char path[MAX_PATH];
                    char error_buffer[256];
                    const uint8_t drive = (uint8_t)(LOWORD(wparam) - APP_MENU_MICRODRIVE_NEW_BASE);

                    ZeroMemory(&ofn, sizeof(ofn));
                    ZeroMemory(path, sizeof(path));
                    ZeroMemory(error_buffer, sizeof(error_buffer));
                    snprintf(path, sizeof(path), "microdrive%d", drive + 1);
                    ofn.lStructSize = sizeof(ofn);
                    ofn.hwndOwner = hwnd;
                    ofn.lpstrFilter =
                        "Formatted cartridge (*.mdr)\0*.mdr\0Raw blank cartridge (*.rmd)\0*.rmd\0"
                        "All Files (*.*)\0*.*\0";
                    ofn.lpstrFile = path;
                    ofn.nMaxFile = MAX_PATH;
                    ofn.Flags =
                        OFN_OVERWRITEPROMPT |
                        OFN_PATHMUSTEXIST |
                        OFN_NOCHANGEDIR;
                    ofn.lpstrDefExt = "mdr";
                    if (GetSaveFileNameA(&ofn) &&
                        !app_create_microdrive_file(
                            hwnd,
                            app,
                            path,
                            drive,
                            error_buffer,
                            sizeof(error_buffer)))
                    {
                        app_show_error(error_buffer);
                    }
                    return 0;
                }
                if (LOWORD(wparam) >= APP_MENU_MICRODRIVE_INSERT_BASE &&
                    LOWORD(wparam) < APP_MENU_MICRODRIVE_INSERT_BASE + MICRODRIVE_COUNT)
                {
                    OPENFILENAMEA ofn;
                    char path[MAX_PATH];
                    char error_buffer[256];
                    const int drive =
                        LOWORD(wparam) - APP_MENU_MICRODRIVE_INSERT_BASE;

                    ZeroMemory(&ofn, sizeof(ofn));
                    ZeroMemory(path, sizeof(path));
                    ZeroMemory(error_buffer, sizeof(error_buffer));
                    ofn.lStructSize = sizeof(ofn);
                    ofn.hwndOwner = hwnd;
                    ofn.lpstrFilter =
                        "Microdrive Cartridges (*.mdr;*.rmd)\0*.mdr;*.rmd\0"
                        "All Files (*.*)\0*.*\0";
                    ofn.lpstrFile = path;
                    ofn.nMaxFile = MAX_PATH;
                    ofn.Flags =
                        OFN_FILEMUSTEXIST |
                        OFN_PATHMUSTEXIST |
                        OFN_HIDEREADONLY |
                        OFN_NOCHANGEDIR;
                    ofn.lpstrDefExt = "mdr";
                    if (GetOpenFileNameA(&ofn) &&
                        !app_load_microdrive_file(
                            hwnd,
                            app,
                            path,
                            drive,
                            error_buffer,
                            sizeof(error_buffer)))
                    {
                        app_show_error(error_buffer);
                    }
                    return 0;
                }
                if (LOWORD(wparam) >= APP_MENU_MICRODRIVE_EJECT_BASE &&
                    LOWORD(wparam) < APP_MENU_MICRODRIVE_EJECT_BASE + MICRODRIVE_COUNT)
                {
                    app_eject_microdrive(
                        hwnd,
                        app,
                        (uint8_t)(LOWORD(wparam) - APP_MENU_MICRODRIVE_EJECT_BASE));
                    return 0;
                }
                if (LOWORD(wparam) >= APP_MENU_MICRODRIVE_SAVE_BASE &&
                    LOWORD(wparam) < APP_MENU_MICRODRIVE_SAVE_BASE + MICRODRIVE_COUNT)
                {
                    char error_buffer[256];
                    const uint8_t drive = (uint8_t)(LOWORD(wparam) - APP_MENU_MICRODRIVE_SAVE_BASE);
                    if (!microdrive_save(
                            &app->microdrives,
                            drive,
                            error_buffer,
                            sizeof(error_buffer)))
                    {
                        app_show_error(error_buffer);
                    }
                    return 0;
                }
                if (LOWORD(wparam) >= APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE &&
                    LOWORD(wparam) < APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE + MICRODRIVE_COUNT)
                {
                    const uint8_t drive = (uint8_t)(LOWORD(wparam) - APP_MENU_MICRODRIVE_WRITE_PROTECT_BASE);
                    MicrodriveCartridge *cartridge = &app->microdrives.drives[drive];
                    if (cartridge->inserted && !cartridge->source_read_only)
                    {
                        cartridge->write_protected = !cartridge->write_protected;
                        cartridge->dirty = true;
                        app_update_microdrive_menu(hwnd, app);
                    }
                    return 0;
                }
                break;
            }
        }
        break;
    case WM_ERASEBKGND:
        /* WM_PAINT covers the complete client through an off-screen
           buffer, so a separate background erase would visibly flash. */
        return 1;
    case WM_PAINT:
        if (app != NULL)
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            HDC draw_dc = hdc;
            RECT rect;
            int target_x = 0;
            int target_y = 0;
            int target_width;
            int target_height;
            bool buffered;
            GetClientRect(hwnd, &rect);
            target_width = rect.right - rect.left;
            target_height = rect.bottom - rect.top;
            buffered = app_video_backbuffer_ensure(
                app,
                hdc,
                target_width,
                target_height);
            if (buffered)
            {
                draw_dc = app->video_backbuffer.dc;
            }
            PatBlt(draw_dc, 0, 0, target_width, target_height, BLACKNESS);
            const uint32_t *render_pixels = app_crt_apply_effects(app);
            const int source_width = app->machine_kind == APP_MACHINE_NEXT
                                         ? app->next.framebuffer_width
                                         : spectrum_framebuffer_width(&app->spec);
            if (app->integer_scaling)
            {
                /* A wide framebuffer doubles horizontal samples within
                   the same display area. Size the output in display pixels. */
                int scale_x = target_width / ZX_SCREEN_WIDTH;
                int scale_y = target_height / ZX_SCREEN_HEIGHT;
                int scale = min(scale_x, scale_y);
                if (scale > 0)
                {
                    target_width = ZX_SCREEN_WIDTH * scale;
                    target_height = ZX_SCREEN_HEIGHT * scale;
                }
                else
                {
                    double fit_x = (double)target_width / ZX_SCREEN_WIDTH;
                    double fit_y = (double)target_height / ZX_SCREEN_HEIGHT;
                    double fit = fit_x < fit_y ? fit_x : fit_y;
                    target_width = (int)(ZX_SCREEN_WIDTH * fit);
                    target_height = (int)(ZX_SCREEN_HEIGHT * fit);
                }
                target_x = (rect.right - target_width) / 2;
                target_y = (rect.bottom - target_height) / 2;
            }
            app->bitmap_info.bmiHeader.biWidth = source_width;
            StretchDIBits(
                draw_dc,
                target_x,
                target_y,
                target_width,
                target_height,
                0,
                0,
                source_width,
                ZX_SCREEN_HEIGHT,
                render_pixels,
                &app->bitmap_info,
                DIB_RGB_COLORS,
                SRCCOPY);
            if (buffered)
            {
                BitBlt(
                    hdc,
                    0,
                    0,
                    rect.right - rect.left,
                    rect.bottom - rect.top,
                    draw_dc,
                    0,
                    0,
                    SRCCOPY);
            }
            EndPaint(hwnd, &ps);
        }
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        if (app != NULL && !app_confirm_discard_disk_changes(hwnd, app, "Exit the emulator"))
        {
            return 0;
        }
        if (app != NULL &&
            !app_confirm_all_microdrive_changes(hwnd, app, "exiting the emulator"))
        {
            return 0;
        }
        if (app != NULL && app->debug.assembler_hwnd != NULL)
        {
            HWND assembler_hwnd = app->debug.assembler_hwnd;
            SendMessageA(assembler_hwnd, WM_CLOSE, 0, 0);
            if (app->debug.assembler_hwnd == assembler_hwnd)
            {
                return 0;
            }
        }
        if (app && app->next_autosave && app->machine_kind == APP_MACHINE_NEXT)
        {
            char path[MAX_PATH], error[512] = "Cannot locate the Next exit save.";
            if (!app_slot_path(10, path, sizeof(path)) ||
                !app_save_next_state(app, path, error, sizeof(error)))
            {
                char prompt[640];
                snprintf(prompt, sizeof(prompt), "%s\n\nExit without saving?", error);
                if (MessageBoxA(hwnd, prompt, "Next exit save", MB_YESNO | MB_DEFBUTTON2 |
                                MB_ICONWARNING) != IDYES) return 0;
            }
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        DragAcceptFiles(hwnd, FALSE);
        if (app != NULL)
        {
            app->load_shutting_down = true;
            app_video_backbuffer_discard(app);
            app_set_modal_loop_timer(app, hwnd, false);
            /* Drain completion messages while the window is still alive so
               the handlers free their jobs and clear the in-flight flags
               before the queue dies with the teardown. */
            app_drain_load_completions(app);
            if (app->debug.debugger_hwnd != NULL)
            {
                DestroyWindow(app->debug.debugger_hwnd);
            }
            if (app->debug.assembler_hwnd != NULL)
            {
                DestroyWindow(app->debug.assembler_hwnd);
            }
            if (app->debug.poke_hwnd != NULL)
            {
                DestroyWindow(app->debug.poke_hwnd);
            }
            app->running = false;
        }
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wparam, lparam);
    }

    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

/* Parses an optional model flag, explicit ROM paths, and one startup media
   path supplied by Explorer file associations. */
static bool app_parse_args(
    int argc,
    char **argv,
    SpectrumModel *model,
    bool *model_explicit,
    const char **rom_a,
    const char **rom_b,
    const char **media_path,
    const char **media_path2,
    bool *disciple_interface,
    bool *disciple_explicit)
{
    *model = SPECTRUM_MODEL_48K;
    *model_explicit = false;
    *rom_a = NULL;
    *rom_b = NULL;
    *media_path = NULL;
    *media_path2 = NULL;
    *disciple_interface = false;
    *disciple_explicit = false;

    for (int i = 1; i < argc; ++i)
    {
        const char *extension;

        if (strncmp(argv[i], "--disk2=", 8) == 0 && argv[i][8] != '\0')
        {
            *media_path2 = argv[i] + 8;
            continue;
        }

        if (strcmp(argv[i], "--pentagon") == 0)
        {
            *model = SPECTRUM_MODEL_PENTAGON;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--128") == 0)
        {
            *model = SPECTRUM_MODEL_128K;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--plus2") == 0 || strcmp(argv[i], "--2") == 0)
        {
            *model = SPECTRUM_MODEL_PLUS2;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--plus2a") == 0 || strcmp(argv[i], "--2a") == 0)
        {
            *model = SPECTRUM_MODEL_PLUS2A;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--plus3") == 0 || strcmp(argv[i], "--3") == 0)
        {
            *model = SPECTRUM_MODEL_PLUS3;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--48") == 0)
        {
            *model = SPECTRUM_MODEL_48K;
            *model_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--disciple") == 0)
        {
            *disciple_interface = true;
            *disciple_explicit = true;
            continue;
        }
        if (strcmp(argv[i], "--plusd") == 0)
        {
            *disciple_interface = false;
            *disciple_explicit = true;
            continue;
        }
        extension = strrchr(argv[i], '.');
        if (app_is_supported_media_name(argv[i]) || (extension && _stricmp(extension, ".nstate") == 0) ||
            (extension != NULL && _stricmp(extension, ".zip") == 0))
        {
            if (*media_path != NULL)
            {
                return false;
            }
            *media_path = argv[i];
            continue;
        }
        if (*rom_a == NULL)
        {
            *rom_a = argv[i];
        }
        else if (*rom_b == NULL)
        {
            *rom_b = argv[i];
        }
        else
        {
            return false;
        }
    }

    return true;
}

/* Validates an explicitly supplied ROM path before it is copied into the
   model selection.  This keeps a typo from being reported later as a generic
   "no compatible ROM" startup failure. */
static bool app_validate_rom_path(
    const char *path,
    char *error_buffer,
    size_t error_buffer_size)
{
    DWORD attributes;
    HANDLE file;

    if (path == NULL || path[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "ROM path is empty.");
        return false;
    }

    attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        snprintf(error_buffer, error_buffer_size,
                 "ROM file was not found:\n%s", path);
        return false;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        snprintf(error_buffer, error_buffer_size,
                 "ROM path is a directory, not a file:\n%s", path);
        return false;
    }

    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        snprintf(error_buffer, error_buffer_size,
                 "ROM file could not be opened for reading:\n%s", path);
        return false;
    }
    CloseHandle(file);
    return true;
}

/* Prints the supported command line forms and the default ROM autodetection
   behavior used when the emulator is started without arguments. */
static void app_print_usage(void)
{
    fprintf(stderr, "Usage:\n");
    fprintf(stderr, "  zx-spectrum.exe --48  <48k.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe --128 <128k-0.rom> <128k-1.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe --128 <128k-combined-32k.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe --pentagon [<128p-0.rom> <128p-1.rom>]\n");
    fprintf(stderr, "  zx-spectrum.exe --plus2 <plus2-combined-32k.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe --plus2a <plus2a-combined-64k.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe --plus3 <plus3-combined-64k.rom>\n");
    fprintf(stderr, "  zx-spectrum.exe <media-file>\n");
    fprintf(stderr, "  zx-spectrum.exe --disk2=<media-file>\n");
    fprintf(stderr, "  zx-spectrum.exe --plusd|--disciple\n");
    fprintf(stderr, "  zx-spectrum.exe\n");
    fprintf(stderr, "\nAutodetects ROM images in the roms folder.\n");
}

/* Copies the module file path only when it fits the buffer without
   truncation. GetModuleFileNameA leaves the buffer unterminated when it
   truncates, so a full-length return must be rejected before the string is
   used. */
static bool app_get_module_file_name(char *out, size_t out_size)
{
    DWORD length;

    if (out == NULL || out_size == 0 || out_size > (size_t)MAX_PATH)
    {
        return false;
    }
    length = GetModuleFileNameA(NULL, out, (DWORD)out_size);
    return length > 0 && length < (DWORD)out_size;
}

/* Resolves the persisted settings file path, preferring `%APPDATA%` so the
   user's selected model survives rebuilds and different working folders. */
static bool app_settings_path(char *out_path, size_t out_size)
{
    char appdata[MAX_PATH];
    DWORD len = GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    if (len > 0 && len < MAX_PATH)
    {
        int written = snprintf(out_path, out_size, "%s\\zxspecemu.ini", appdata);
        return written > 0 && (size_t)written < out_size;
    }

    if (!app_get_module_file_name(appdata, sizeof(appdata)))
    {
        return false;
    }
    if (!app_parent_dir(appdata))
    {
        return false;
    }

    {
        int written = snprintf(out_path, out_size, "%s\\zxspecemu.ini", appdata);
        return written > 0 && (size_t)written < out_size;
    }
}

/* Reports whether the ZX Spectrum Next was the active machine when the
   emulator last ran. The Sinclair model is kept separately under "model" so
   switching back from the Next restores the last classic choice. */
static bool app_load_saved_machine_is_next(void)
{
    char path[MAX_PATH];
    char value[16];

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }

    GetPrivateProfileStringA("emulator", "machine", "", value, sizeof(value), path);
    return strcmp(value, "next") == 0;
}

/* Reads the user's preferred startup machine model from the persisted INI
   file, returning false when no valid selection has been stored yet. */
static bool app_load_saved_model(SpectrumModel *model)
{
    char path[MAX_PATH];
    char value[16];

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }

    GetPrivateProfileStringA("emulator", "model", "", value, sizeof(value), path);
    if (strcmp(value, "plus2a") == 0)
    {
        *model = SPECTRUM_MODEL_PLUS2A;
        return true;
    }
    if (strcmp(value, "plus2") == 0)
    {
        *model = SPECTRUM_MODEL_PLUS2;
        return true;
    }
    if (strcmp(value, "plus3") == 0)
    {
        *model = SPECTRUM_MODEL_PLUS3;
        return true;
    }
    if (strcmp(value, "pentagon") == 0)
    {
        *model = SPECTRUM_MODEL_PENTAGON;
        return true;
    }
    if (strcmp(value, "128") == 0)
    {
        *model = SPECTRUM_MODEL_128K;
        return true;
    }
    if (strcmp(value, "48") == 0)
    {
        *model = SPECTRUM_MODEL_48K;
        return true;
    }
    return false;
}

/* Reads the persisted tape auto-load setting, defaulting to enabled when
   the user has not explicitly chosen otherwise yet. */
static bool app_load_saved_tape_autoload(bool *enabled)
{
    char path[MAX_PATH];
    char value[16];

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }

    GetPrivateProfileStringA("emulator", "tape_autoload", "", value, sizeof(value), path);
    if (strcmp(value, "1") == 0)
    {
        *enabled = true;
        return true;
    }
    if (strcmp(value, "0") == 0)
    {
        *enabled = false;
        return true;
    }
    return false;
}

static bool app_load_saved_toggle(const char *key, bool *enabled)
{
    char path[MAX_PATH];
    char value[16];
    if (key == NULL || enabled == NULL || !app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA("emulator", key, "", value, sizeof(value), path);
    if (strcmp(value, "1") == 0)
    {
        *enabled = true;
        return true;
    }
    if (strcmp(value, "0") == 0)
    {
        *enabled = false;
        return true;
    }
    return false;
}

static void app_save_toggle(const char *key, bool enabled)
{
    char path[MAX_PATH];
    if (key != NULL && app_settings_path(path, sizeof(path)))
    {
        WritePrivateProfileStringA("emulator", key, enabled ? "1" : "0", path);
    }
}

static bool app_load_saved_keyboard_joystick(KeyboardJoystickPreset *preset)
{
    char path[MAX_PATH];
    char value[16];
    int parsed;
    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA(
        "emulator",
        "keyboard_joystick",
        "",
        value,
        sizeof(value),
        path);
    parsed = atoi(value);
    if (parsed < APP_KEYBOARD_JOYSTICK_NONE ||
        parsed > APP_KEYBOARD_JOYSTICK_QAOP)
    {
        return false;
    }
    *preset = (KeyboardJoystickPreset)parsed;
    return value[0] != '\0';
}

static bool app_load_saved_joystick_type(zx_joystick_type_t *type)
{
    char path[MAX_PATH];
    char value[16];
    int parsed;
    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA(
        "emulator", "joystick_type", "", value, sizeof(value), path);
    parsed = atoi(value);
    if (value[0] == '\0' || parsed < ZX_JOYSTICKTYPE_KEMPSTON ||
        parsed > ZX_JOYSTICKTYPE_FULLER)
    {
        return false;
    }
    *type = (zx_joystick_type_t)parsed;
    return true;
}

static bool app_load_saved_kempston_mouse_enabled(bool *enabled)
{
    char path[MAX_PATH];
    char value[16];
    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA(
        "emulator", "kempston_mouse", "", value, sizeof(value), path);
    if (strcmp(value, "1") == 0)
    {
        *enabled = true;
        return true;
    }
    if (strcmp(value, "0") == 0)
    {
        *enabled = false;
        return true;
    }
    return false;
}

static void app_load_recent_media(AppState *app)
{
    char settings_path[MAX_PATH];
    if (app == NULL || !app_settings_path(settings_path, sizeof(settings_path)))
    {
        return;
    }
    for (int i = 0; i < APP_RECENT_MEDIA_COUNT; ++i)
    {
        char key[16];
        char media_path[MAX_PATH];
        snprintf(key, sizeof(key), "item%d", i);
        GetPrivateProfileStringA(
            "recent",
            key,
            "",
            media_path,
            sizeof(media_path),
            settings_path);
        if (media_path[0] != '\0' && app_file_exists(media_path))
        {
            snprintf(
                app->recent_media[app->recent_media_count],
                MAX_PATH,
                "%s",
                media_path);
            app->recent_media_count++;
        }
    }
}

static bool app_load_saved_fast_tape_loading(bool *enabled)
{
    char path[MAX_PATH];
    char value[16];

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA("emulator", "fast_tape_loading", "", value, sizeof(value), path);
    if (strcmp(value, "1") == 0)
    {
        *enabled = true;
        return true;
    }
    if (strcmp(value, "0") == 0)
    {
        *enabled = false;
        return true;
    }
    return false;
}

/* Reads the persisted sound mute state, defaulting to audible output. */
static bool app_load_saved_sound_muted(bool *muted)
{
    char path[MAX_PATH];
    char value[16];

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA("emulator", "sound_muted", "", value, sizeof(value), path);
    if (strcmp(value, "1") == 0)
    {
        *muted = true;
        return true;
    }
    if (strcmp(value, "0") == 0)
    {
        *muted = false;
        return true;
    }
    return false;
}

static bool app_load_saved_speed_multiplier(unsigned *multiplier)
{
    char path[MAX_PATH];
    char value[16];
    unsigned parsed;

    if (!app_settings_path(path, sizeof(path)))
    {
        return false;
    }
    GetPrivateProfileStringA(
        "emulator", "speed_multiplier", "", value, sizeof(value), path);
    parsed = (unsigned)strtoul(value, NULL, 10);
    if (parsed != 1 && parsed != 2 && parsed != 4 && parsed != 8)
    {
        return false;
    }
    *multiplier = parsed;
    return true;
}

/* Persists the user's menu-selected machine preference so future launches
   start with the same Spectrum model when its ROM is available. */
static void app_save_model(SpectrumModel model)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA(
        "emulator",
        "model",
        app_model_settings_value(model),
        path);
    app_save_machine_is_next(false);
}

/* Persists whether the Next or a Sinclair model is the active machine. */
static void app_save_machine_is_next(bool next)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA("emulator", "machine", next ? "next" : "classic", path);
}

/* Persists whether opening a tape should immediately begin the standard ROM
   loading flow or simply insert the image for manual control. */
static void app_save_tape_autoload(bool enabled)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA(
        "emulator",
        "tape_autoload",
        app_tape_autoload_settings_value(enabled),
        path);
}

static void app_save_fast_tape_loading(bool enabled)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA(
        "emulator",
        "fast_tape_loading",
        enabled ? "1" : "0",
        path);
}

/* Persists the Sound menu mute option between emulator launches. */
static void app_save_sound_muted(bool muted)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA(
        "emulator",
        "sound_muted",
        muted ? "1" : "0",
        path);
}

static void app_save_speed_multiplier(unsigned multiplier)
{
    char path[MAX_PATH];
    char value[16];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    snprintf(value, sizeof(value), "%u", multiplier);
    WritePrivateProfileStringA(
        "emulator",
        "speed_multiplier",
        value,
        path);
}

static void app_save_keyboard_joystick(KeyboardJoystickPreset preset)
{
    char path[MAX_PATH];
    char value[16];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    snprintf(value, sizeof(value), "%d", (int)preset);
    WritePrivateProfileStringA(
        "emulator",
        "keyboard_joystick",
        value,
        path);
}

static void app_save_joystick_type(zx_joystick_type_t type)
{
    char path[MAX_PATH];
    char value[16];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    snprintf(value, sizeof(value), "%d", (int)type);
    WritePrivateProfileStringA("emulator", "joystick_type", value, path);
}

static void app_save_kempston_mouse_enabled(bool enabled)
{
    char path[MAX_PATH];
    if (!app_settings_path(path, sizeof(path)))
    {
        return;
    }
    WritePrivateProfileStringA(
        "emulator", "kempston_mouse", enabled ? "1" : "0", path);
}

static void app_save_recent_media(const AppState *app)
{
    char path[MAX_PATH];
    if (app == NULL || !app_settings_path(path, sizeof(path)))
    {
        return;
    }
    for (int i = 0; i < APP_RECENT_MEDIA_COUNT; ++i)
    {
        char key[16];
        snprintf(key, sizeof(key), "item%d", i);
        WritePrivateProfileStringA(
            "recent",
            key,
            (size_t)i < app->recent_media_count ? app->recent_media[i] : NULL,
            path);
    }
}

/* Loads the persisted last-used assembler source path from the settings file. */
static bool app_find_rom(char *out_path, size_t out_size, const char *filename)
{
    char module_path[MAX_PATH];
    char module_dir[MAX_PATH];
    char parent_dir[MAX_PATH];
    char rom_dir[MAX_PATH];

    if (app_join_path(rom_dir, sizeof(rom_dir), "roms", filename) &&
        app_file_exists(rom_dir))
    {
        snprintf(out_path, out_size, "%s", rom_dir);
        return true;
    }

    if (!app_get_module_file_name(module_path, sizeof(module_path)))
    {
        return false;
    }

    snprintf(module_dir, sizeof(module_dir), "%s", module_path);
    if (!app_parent_dir(module_dir))
    {
        return false;
    }

    if (app_join_path(rom_dir, sizeof(rom_dir), module_dir, "roms") &&
        app_join_path(out_path, out_size, rom_dir, filename) &&
        app_file_exists(out_path))
    {
        return true;
    }

    snprintf(parent_dir, sizeof(parent_dir), "%s", module_dir);
    if (app_parent_dir(parent_dir))
    {
        if (app_join_path(rom_dir, sizeof(rom_dir), parent_dir, "roms") &&
            app_join_path(out_path, out_size, rom_dir, filename) &&
            app_file_exists(out_path))
        {
            return true;
        }
    }

    return false;
}

/* Returns the ROM bundle tracked for one Spectrum model inside the startup
   selection catalog and later machine-switch state. */
static RomSet *app_rom_set_for_model(RomSelection *selection, SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PLUS3:
        return &selection->rom_plus3;
    case SPECTRUM_MODEL_PLUS2A:
        return &selection->rom_plus2a;
    case SPECTRUM_MODEL_PLUS2:
        return &selection->rom_plus2;
    case SPECTRUM_MODEL_PENTAGON:
        return &selection->rom_pentagon;
    case SPECTRUM_MODEL_128K:
        return &selection->rom_128k;
    case SPECTRUM_MODEL_48K:
    default:
        return &selection->rom_48k;
    }
}

/* Const-qualified companion used by code paths that only need to inspect the
   resolved ROM catalog without mutating it. */
static const RomSet *app_rom_set_for_model_const(const RomSelection *selection, SpectrumModel model)
{
    switch (model)
    {
    case SPECTRUM_MODEL_PLUS3:
        return &selection->rom_plus3;
    case SPECTRUM_MODEL_PLUS2A:
        return &selection->rom_plus2a;
    case SPECTRUM_MODEL_PLUS2:
        return &selection->rom_plus2;
    case SPECTRUM_MODEL_PENTAGON:
        return &selection->rom_pentagon;
    case SPECTRUM_MODEL_128K:
        return &selection->rom_128k;
    case SPECTRUM_MODEL_48K:
    default:
        return &selection->rom_48k;
    }
}

/* Treats any ROM set with a primary image path as a loadable machine target. */
static bool app_rom_set_is_available(const RomSet *set)
{
    return set != NULL && set->has_rom_a;
}

/* Stores one or two ROM paths into a model-specific bundle, clearing the
   record first so stale secondary paths cannot leak between models. */
static void app_rom_set_set_paths(RomSet *set, const char *rom_a, const char *rom_b)
{
    char absolute_path[MAX_PATH];
    DWORD path_length;

    ZeroMemory(set, sizeof(*set));
    if (rom_a != NULL && rom_a[0] != '\0')
    {
        path_length = GetFullPathNameA(
            rom_a,
            (DWORD)sizeof(absolute_path),
            absolute_path,
            NULL);
        snprintf(
            set->rom_a,
            sizeof(set->rom_a),
            "%s",
            path_length > 0 && path_length < sizeof(absolute_path)
                ? absolute_path
                : rom_a);
        set->has_rom_a = true;
    }
    if (rom_b != NULL && rom_b[0] != '\0')
    {
        path_length = GetFullPathNameA(
            rom_b,
            (DWORD)sizeof(absolute_path),
            absolute_path,
            NULL);
        snprintf(
            set->rom_b,
            sizeof(set->rom_b),
            "%s",
            path_length > 0 && path_length < sizeof(absolute_path)
                ? absolute_path
                : rom_b);
        set->has_rom_b = true;
    }
}

static const char *app_multiface_rom_for_model(
    const RomSelection *selection,
    SpectrumModel model)
{
    if (selection == NULL)
        return NULL;
    if (model == SPECTRUM_MODEL_48K)
    {
        return selection->has_multiface1_rom ? selection->multiface1_rom : NULL;
    }
    if (model == SPECTRUM_MODEL_128K || model == SPECTRUM_MODEL_PENTAGON || model == SPECTRUM_MODEL_PLUS2)
    {
        return selection->has_multiface128_rom ? selection->multiface128_rom : NULL;
    }
    return selection->has_multiface3_rom ? selection->multiface3_rom : NULL;
}

/* Rebuilds the wrapped Spectrum from the ROM files assigned to the requested
   model so each machine variant boots from its own supplied images. */
static bool app_load_model_roms(
    AppState *app,
    SpectrumModel model,
    const RomSet *set,
    char *error_buffer,
    size_t error_buffer_size)
{
    Spectrum *previous_spec;
    chips_audio_callback_t audio_callback;
    int sample_rate = app->spec.audio_sample_rate > 0 ? app->spec.audio_sample_rate : APP_AUDIO_SAMPLE_RATE;
    int num_samples = app->spec.audio_num_samples > 0 ? app->spec.audio_num_samples : APP_AUDIO_CALLBACK_SAMPLES;
    float beeper_volume = app->spec.beeper_volume > 0.0f ? app->spec.beeper_volume : 0.35f;
    float ay_volume = app->spec.ay_volume > 0.0f ? app->spec.ay_volume : 0.20f;

    if (!app_rom_set_is_available(set))
    {
        snprintf(error_buffer, error_buffer_size, "No ROM configured for %s mode.", app_model_name(model));
        return false;
    }

    /* Spectrum embeds the emulated RAM and framebuffer, so the rollback copy
       must live on the heap rather than the thread stack. */
    previous_spec = (Spectrum *)malloc(sizeof(*previous_spec));
    if (previous_spec == NULL)
    {
        snprintf(
            error_buffer,
            error_buffer_size,
            "Out of memory while preparing %s mode.",
            app_model_name(model));
        return false;
    }
    *previous_spec = app->spec;

    ZeroMemory(&audio_callback, sizeof(audio_callback));
    audio_callback.func = app_audio_callback;
    audio_callback.user_data = app;

    spectrum_init(&app->spec, model);
    spectrum_configure_audio(
        &app->spec,
        audio_callback,
        sample_rate,
        num_samples,
        beeper_volume,
        ay_volume);
    spectrum_configure_tape_input(&app->spec, app_tape_input_callback, app);
    spectrum_configure_tape_load_trap(&app->spec, app_tape_fast_load_trap, app);
    spectrum_configure_disk(
        &app->spec,
        app_disk_ready,
        app_disk_read,
        app_disk_write,
        app_disk_sector_id,
        app_disk_write_track,
        app);
    spectrum_configure_interface1(
        &app->spec,
        microdrive_ready,
        microdrive_write_protected,
        microdrive_length,
        microdrive_read_byte,
        microdrive_write_byte,
        &app->microdrives);
    if (!spectrum_load_interface1_rom(
            &app->spec,
            app->roms.has_interface1_rom ? app->roms.interface1_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_multiface_rom(
            &app->spec,
            app_multiface_rom_for_model(&app->roms, model),
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_plusd_rom(
            &app->spec,
            app->roms.has_plusd_rom ? app->roms.plusd_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_disciple_rom(
            &app->spec,
            app->roms.has_disciple_rom ? app->roms.disciple_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_beta_rom(
            &app->spec,
            app->roms.has_beta_rom ? app->roms.beta_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_didaktik_rom(
            &app->spec,
            app->roms.has_didaktik_rom ? app->roms.didaktik_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_opus_rom(
            &app->spec,
            app->roms.has_opus_rom ? app->roms.opus_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_uspeech_rom(
            &app->spec,
            app->roms.has_uspeech_rom ? app->roms.uspeech_rom : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }
    if (!spectrum_load_roms(
            &app->spec,
            set->rom_a,
            set->has_rom_b ? set->rom_b : NULL,
            error_buffer,
            error_buffer_size))
    {
        app->spec = *previous_spec;
        free(previous_spec);
        return false;
    }

    app_apply_mgt_interface(app);
    app->spec.machine.disk_format_track = app_disk_format_track;
    app->spec.machine.tape_output = app_tape_record_edge;
    app->spec.machine.microdrive_raw_flags = microdrive_raw_flags;
    app->spec.machine.microdrive_raw_write = microdrive_raw_write;
    app->spec.machine.interface1_link_read = app_if1_serial_read;
    app->spec.machine.interface1_link_write = app_if1_serial_write;
    app->spec.machine.interface1_link_data = app;
    spectrum_set_joystick_type(&app->spec, app->joystick_type);
    spectrum_set_kempston_mouse_enabled(
        &app->spec, app->kempston_mouse_enabled);
    spectrum_set_amx_mouse_enabled(
        &app->spec, app->amx_mouse_enabled);
    spectrum_set_expansion_audio(
        &app->spec,
        app->fuller_audio_enabled,
        app->specdrum_enabled,
        app->covox_enabled);
    spectrum_set_multiface_enabled(&app->spec, app->multiface_enabled);
    spectrum_set_uspeech_enabled(&app->spec, app->uspeech_enabled);
    spectrum_set_mouse(
        &app->spec, app->mouse_x, app->mouse_y, app->mouse_buttons);
    app_apply_joystick_mask(app);
    free(previous_spec);
    return true;
}

/* Loads any available XInput runtime lazily so Xbox-compatible controllers can
   drive the Kempston port without adding a hard DLL dependency. */
static void app_controller_init(AppState *app)
{
    static const char *const dll_names[] = {
        "xinput1_4.dll",
        "xinput9_1_0.dll",
        "xinput1_3.dll"};
    ControllerState *controller = &app->controller;

    for (size_t i = 0; i < sizeof(dll_names) / sizeof(dll_names[0]); ++i)
    {
        FARPROC proc;

        controller->xinput_module = LoadLibraryA(dll_names[i]);
        if (controller->xinput_module != NULL)
        {
            proc = GetProcAddress(controller->xinput_module, "XInputGetState");
            controller->xinput_get_state = NULL;
            if (proc != NULL)
            {
                memcpy(&controller->xinput_get_state, &proc, sizeof(proc));
            }
            if (controller->xinput_get_state != NULL)
            {
                controller->available = true;
                controller->active_user_index = 0;
                return;
            }
            FreeLibrary(controller->xinput_module);
            controller->xinput_module = NULL;
        }
    }
}

/* Releases the optional controller runtime on shutdown and clears the cached
   joystick state so later runs always start from a clean baseline. */
static void app_controller_shutdown(AppState *app)
{
    ControllerState *controller = &app->controller;

    controller->joystick_mask = 0;
    controller->connected = false;
    controller->available = false;
    controller->xinput_get_state = NULL;
    if (controller->xinput_module != NULL)
    {
        FreeLibrary(controller->xinput_module);
        controller->xinput_module = NULL;
    }
}

static uint8_t app_controller_directions(const XINPUT_GAMEPAD *pad)
{
    uint8_t mask = 0;
    if ((pad->wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0 ||
        pad->sThumbLX <= -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE)
        mask |= ZX_JOYSTICK_LEFT;
    if ((pad->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0 ||
        pad->sThumbLX >= XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE)
        mask |= ZX_JOYSTICK_RIGHT;
    if ((pad->wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0 ||
        pad->sThumbLY <= -XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE)
        mask |= ZX_JOYSTICK_DOWN;
    if ((pad->wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0 ||
        pad->sThumbLY >= XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE)
        mask |= ZX_JOYSTICK_UP;
    return mask;
}

static uint16_t app_next_controller_mask(const XINPUT_GAMEPAD *pad)
{
    static const WORD buttons[] = {
        XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_START,
        XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_BACK
    };
    uint16_t mask = app_controller_directions(pad);
    for (unsigned index = 0; index < sizeof(buttons) / sizeof(buttons[0]); ++index)
        if ((pad->wButtons & buttons[index]) != 0)
            mask |= (uint16_t)(1u << (index + 4));
    return mask;
}

static void app_controller_poll(AppState *app)
{
    ControllerState *controller = &app->controller;
    if (!controller->available || controller->xinput_get_state == NULL)
        return;

    XINPUT_STATE state = {0};
    controller->connected = controller->xinput_get_state(
        controller->active_user_index, &state) == ERROR_SUCCESS;
    if (!controller->connected)
    {
        for (DWORD index = 0; index < XUSER_MAX_COUNT; ++index)
        {
            if (controller->xinput_get_state(index, &state) == ERROR_SUCCESS)
            {
                controller->active_user_index = index;
                controller->connected = true;
                break;
            }
        }
        if (!controller->connected)
            ZeroMemory(&state, sizeof(state));
    }

    uint8_t mask = app_controller_directions(&state.Gamepad);
    if ((state.Gamepad.wButtons & (XINPUT_GAMEPAD_A |
                                   XINPUT_GAMEPAD_B |
                                   XINPUT_GAMEPAD_X |
                                   XINPUT_GAMEPAD_Y |
                                   XINPUT_GAMEPAD_LEFT_SHOULDER |
                                   XINPUT_GAMEPAD_RIGHT_SHOULDER)) != 0 ||
        state.Gamepad.bLeftTrigger >= XINPUT_GAMEPAD_TRIGGER_THRESHOLD ||
        state.Gamepad.bRightTrigger >= XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
    {
        mask |= ZX_JOYSTICK_BTN;
    }

    const uint16_t first = app_next_controller_mask(&state.Gamepad);
    uint16_t second = 0;
    if (controller->connected && app->machine_kind == APP_MACHINE_NEXT)
    {
        for (DWORD index = 0; index < XUSER_MAX_COUNT; ++index)
        {
            if (index != controller->active_user_index &&
                controller->xinput_get_state(index, &state) == ERROR_SUCCESS)
            {
                second = app_next_controller_mask(&state.Gamepad);
                break;
            }
        }
    }
    if (mask != controller->joystick_mask || first != controller->next_joystick_mask[0] ||
        second != controller->next_joystick_mask[1])
    {
        controller->joystick_mask = mask;
        controller->next_joystick_mask[0] = first;
        controller->next_joystick_mask[1] = second;
        app_apply_joystick_mask(app);
    }
}

/* Reads an entire file into a heap buffer so background loader workers can
   validate and apply media without blocking the window thread on file I/O. */
static bool app_read_file_all(
    const char *path,
    uint8_t **buffer,
    size_t *size,
    char *error_buffer,
    size_t error_buffer_size,
    const char *kind)
{
    FILE *file = fopen(path, "rb");
    uint8_t *data = NULL;
    int64_t file_size;

    if (file == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Could not read %s file: %s", kind, path);
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not size %s file: %s", kind, path);
        return false;
    }
    file_size = _ftelli64(file);
    if (file_size <= 0)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "%s file is empty: %s", kind, path);
        return false;
    }
    if ((uint64_t)file_size > APP_MEDIA_FILE_MAX_SIZE)
    {
        fclose(file);
        snprintf(
            error_buffer,
            error_buffer_size,
            "%s file exceeds the 128 MB safety limit: %s",
            kind,
            path);
        return false;
    }
    rewind(file);

    data = (uint8_t *)malloc((size_t)file_size);
    if (data == NULL)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Out of memory while reading %s file: %s", kind, path);
        return false;
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size)
    {
        free(data);
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not read %s file: %s", kind, path);
        return false;
    }
    fclose(file);

    *buffer = data;
    *size = (size_t)file_size;
    return true;
}

/* Combines command line parsing with ROM autodetection so startup always ends
   with a complete machine selection and at least one resolved ROM path. */
static bool app_resolve_roms(
    int argc,
    char **argv,
    bool has_saved_model,
    SpectrumModel saved_model,
    RomSelection *selection,
    const char **media_path,
    const char **media_path2,
    char *error_buffer,
    size_t error_buffer_size)
{
    SpectrumModel model;
    bool model_explicit;
    bool disciple_interface;
    bool disciple_explicit;
    const char *rom_a = NULL;
    const char *rom_b = NULL;
    RomSet *target_set;
    char rom_path[MAX_PATH];

    if (!app_parse_args(
            argc,
            argv,
            &model,
            &model_explicit,
            &rom_a,
            &rom_b,
            media_path,
            media_path2,
            &disciple_interface,
            &disciple_explicit))
    {
        snprintf(error_buffer, error_buffer_size,
                 "Invalid command line. Use --help for supported ROM and media forms.");
        return false;
    }
    if ((rom_a != NULL && !app_validate_rom_path(rom_a, error_buffer, error_buffer_size)) ||
        (rom_b != NULL && !app_validate_rom_path(rom_b, error_buffer, error_buffer_size)))
    {
        return false;
    }
    if (!model_explicit && rom_a == NULL && has_saved_model)
    {
        model = saved_model;
    }

    ZeroMemory(selection, sizeof(*selection));
    selection->model = model;
    selection->mgt_interface = disciple_explicit ? (disciple_interface ? 1 : 0) : -1;
    if (app_find_rom(rom_path, sizeof(rom_path), "Interface1-v2.rom"))
    {
        snprintf(selection->interface1_rom, sizeof(selection->interface1_rom), "%s", rom_path);
        selection->has_interface1_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "multiface1.rom"))
    {
        snprintf(selection->multiface1_rom, sizeof(selection->multiface1_rom), "%s", rom_path);
        selection->has_multiface1_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "multiface128.rom"))
    {
        snprintf(selection->multiface128_rom, sizeof(selection->multiface128_rom), "%s", rom_path);
        selection->has_multiface128_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "multiface3.rom"))
    {
        snprintf(selection->multiface3_rom, sizeof(selection->multiface3_rom), "%s", rom_path);
        selection->has_multiface3_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "plusd.rom"))
    {
        snprintf(selection->plusd_rom, sizeof(selection->plusd_rom), "%s", rom_path);
        selection->has_plusd_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "disciple.rom"))
    {
        snprintf(selection->disciple_rom, sizeof(selection->disciple_rom), "%s", rom_path);
        selection->has_disciple_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "trdos.rom"))
    {
        snprintf(selection->beta_rom, sizeof(selection->beta_rom), "%s", rom_path);
        selection->has_beta_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "didaktik80.rom"))
    {
        snprintf(selection->didaktik_rom, sizeof(selection->didaktik_rom), "%s", rom_path);
        selection->has_didaktik_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "opus.rom"))
    {
        snprintf(selection->opus_rom, sizeof(selection->opus_rom), "%s", rom_path);
        selection->has_opus_rom = true;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "uspeech.rom") ||
        app_find_rom(rom_path, sizeof(rom_path), "currah.rom"))
    {
        snprintf(selection->uspeech_rom, sizeof(selection->uspeech_rom), "%s", rom_path);
        selection->has_uspeech_rom = true;
    }
    if (rom_a != NULL)
    {
        target_set = app_rom_set_for_model(selection, model);
        app_rom_set_set_paths(target_set, rom_a, rom_b);
        selection->model = model;
        return true;
    }

    if (app_find_rom(rom_path, sizeof(rom_path), "48.rom"))
    {
        app_rom_set_set_paths(&selection->rom_48k, rom_path, NULL);
    }
    else if (app_find_rom(rom_path, sizeof(rom_path), "128.rom"))
    {
        app_rom_set_set_paths(&selection->rom_48k, rom_path, NULL);
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "128.rom"))
    {
        app_rom_set_set_paths(&selection->rom_128k, rom_path, NULL);
    }
    char pentagon_basic[MAX_PATH];
    if (app_find_rom(rom_path, sizeof(rom_path), "128p-0.rom") &&
        app_find_rom(pentagon_basic, sizeof(pentagon_basic), "128p-1.rom"))
    {
        app_rom_set_set_paths(&selection->rom_pentagon, rom_path, pentagon_basic);
    }
    else
    {
        selection->rom_pentagon = selection->rom_128k;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "plus2.rom"))
    {
        app_rom_set_set_paths(&selection->rom_plus2, rom_path, NULL);
    }
    else if (selection->rom_128k.has_rom_a)
    {
        selection->rom_plus2 = selection->rom_128k;
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "plus2a.rom"))
    {
        app_rom_set_set_paths(&selection->rom_plus2a, rom_path, NULL);
    }
    if (app_find_rom(rom_path, sizeof(rom_path), "plus3.rom"))
    {
        app_rom_set_set_paths(&selection->rom_plus3, rom_path, NULL);
    }
    if (!selection->rom_plus2a.has_rom_a && selection->rom_plus3.has_rom_a)
    {
        selection->rom_plus2a = selection->rom_plus3;
    }

    if (model_explicit)
    {
        return app_rom_set_is_available(app_rom_set_for_model_const(selection, model));
    }

    /* A .tap opened from Explorer starts on the 128K so its Tape Loader can
       run it; the saved model is left as the user chose it. */
    if (*media_path != NULL && app_rom_set_is_available(&selection->rom_128k))
    {
        const char *extension = strrchr(*media_path, '.');
        if (extension != NULL && _stricmp(extension, ".tap") == 0)
        {
            selection->model = SPECTRUM_MODEL_128K;
            return true;
        }
    }

    if (has_saved_model && app_rom_set_is_available(app_rom_set_for_model_const(selection, saved_model)))
    {
        selection->model = saved_model;
        return true;
    }

    if (app_rom_set_is_available(&selection->rom_plus3))
    {
        selection->model = SPECTRUM_MODEL_PLUS3;
        return true;
    }
    if (app_rom_set_is_available(&selection->rom_128k))
    {
        selection->model = SPECTRUM_MODEL_128K;
        return true;
    }
    if (app_rom_set_is_available(&selection->rom_48k))
    {
        selection->model = SPECTRUM_MODEL_48K;
        return true;
    }
    return false;
}

/* Displays a blocking Windows error dialog for startup failures that would
   otherwise be easy to miss when the EXE is launched from Explorer. */
static void app_show_error(const char *message)
{
    MessageBoxA(NULL, message, "ZX Spectrum Emulator", MB_OK | MB_ICONERROR);
}

/* Initializes the frontend, resolves ROM files, creates the window, and then
   drives the emulator at the active model's native PAL frame rate. */
int main(int argc, char **argv)
{
    RomSelection selection;
    const char *startup_media_path = NULL;
    const char *startup_media_path2 = NULL;
    SpectrumModel saved_model = SPECTRUM_MODEL_48K;
    bool saved_tape_autoload = true;
    bool saved_fast_tape_loading = true;
    bool saved_sound_muted = false;
    unsigned saved_speed_multiplier = 1;
    KeyboardJoystickPreset saved_keyboard_joystick = APP_KEYBOARD_JOYSTICK_NONE;
    zx_joystick_type_t saved_joystick_type = ZX_JOYSTICKTYPE_KEMPSTON;
    bool saved_kempston_mouse_enabled = false;
    bool saved_amx_mouse_enabled = false;
    bool saved_fuller_audio_enabled = false;
    bool saved_specdrum_enabled = false;
    bool saved_covox_enabled = false;
    bool saved_uspeech_enabled = false;
    bool saved_multiface_enabled = false;
    bool saved_disciple_interface = false;
    bool has_saved_model;
    bool has_saved_tape_autoload;
    bool has_saved_fast_tape_loading;
    bool has_saved_sound_muted;
    bool has_saved_speed_multiplier;
    bool has_saved_keyboard_joystick;
    bool has_saved_joystick_type;
    bool has_saved_kempston_mouse_enabled;
    bool has_saved_amx_mouse_enabled;
    bool has_saved_fuller_audio_enabled;
    bool has_saved_specdrum_enabled;
    bool has_saved_covox_enabled;
    bool has_saved_uspeech_enabled;
    bool has_saved_multiface_enabled;
    bool has_saved_disciple_interface;
    char rom_error[512] = {0};
    INITCOMMONCONTROLSEX common_controls;
    ZeroMemory(&selection, sizeof(selection));
    has_saved_model = app_load_saved_model(&saved_model);
    has_saved_tape_autoload = app_load_saved_tape_autoload(&saved_tape_autoload);
    has_saved_fast_tape_loading = app_load_saved_fast_tape_loading(&saved_fast_tape_loading);
    has_saved_sound_muted = app_load_saved_sound_muted(&saved_sound_muted);
    has_saved_speed_multiplier =
        app_load_saved_speed_multiplier(&saved_speed_multiplier);
    has_saved_keyboard_joystick =
        app_load_saved_keyboard_joystick(&saved_keyboard_joystick);
    has_saved_joystick_type = app_load_saved_joystick_type(&saved_joystick_type);
    has_saved_kempston_mouse_enabled =
        app_load_saved_kempston_mouse_enabled(&saved_kempston_mouse_enabled);
    has_saved_amx_mouse_enabled =
        app_load_saved_toggle("amx_mouse", &saved_amx_mouse_enabled);
    has_saved_fuller_audio_enabled =
        app_load_saved_toggle("fuller_audio", &saved_fuller_audio_enabled);
    has_saved_specdrum_enabled =
        app_load_saved_toggle("specdrum", &saved_specdrum_enabled);
    has_saved_covox_enabled =
        app_load_saved_toggle("covox", &saved_covox_enabled);
    has_saved_uspeech_enabled =
        app_load_saved_toggle("uspeech", &saved_uspeech_enabled);
    has_saved_multiface_enabled =
        app_load_saved_toggle("multiface", &saved_multiface_enabled);
    has_saved_disciple_interface =
        app_load_saved_toggle("disciple_interface", &saved_disciple_interface);
    if (!app_resolve_roms(
            argc,
            argv,
            has_saved_model,
            saved_model,
            &selection,
            &startup_media_path,
            &startup_media_path2,
            rom_error,
            sizeof(rom_error)))
    {
        app_print_usage();
        app_show_error(rom_error[0] != '\0'
                           ? rom_error
                           : "No compatible ROM found. Place a supported 48K, 128K, +2, +2A, or +3 ROM in the roms folder.");
        return 1;
    }

    static AppState app;
    ZeroMemory(&app, sizeof(app));
    app.roms = selection;
    app.tape_autoload_enabled = has_saved_tape_autoload ? saved_tape_autoload : true;
    app.fast_tape_loading_enabled =
        has_saved_fast_tape_loading ? saved_fast_tape_loading : true;
    app.audio.muted = has_saved_sound_muted ? saved_sound_muted : false;
    app.speed_multiplier = has_saved_speed_multiplier
                               ? saved_speed_multiplier
                               : 1;
    app.achieved_speed = (double)app.speed_multiplier;
    app.keyboard_joystick_preset = has_saved_keyboard_joystick
                                       ? saved_keyboard_joystick
                                       : APP_KEYBOARD_JOYSTICK_NONE;
    app.joystick_type = has_saved_joystick_type
                            ? saved_joystick_type
                            : ZX_JOYSTICKTYPE_KEMPSTON;
    app.kempston_mouse_enabled = has_saved_kempston_mouse_enabled
                                     ? saved_kempston_mouse_enabled
                                     : false;
    app.amx_mouse_enabled = has_saved_amx_mouse_enabled
                                ? saved_amx_mouse_enabled
                                : false;
    if (app.amx_mouse_enabled)
    {
        app.kempston_mouse_enabled = false;
    }
    app.fuller_audio_enabled = has_saved_fuller_audio_enabled
                                   ? saved_fuller_audio_enabled
                                   : false;
    app.specdrum_enabled = has_saved_specdrum_enabled
                               ? saved_specdrum_enabled
                               : false;
    app.covox_enabled = has_saved_covox_enabled
                            ? saved_covox_enabled
                            : false;
    app.uspeech_enabled = has_saved_uspeech_enabled
                              ? saved_uspeech_enabled
                              : false;
    app.multiface_enabled = has_saved_multiface_enabled
                                ? saved_multiface_enabled
                                : false;
    app.disciple_interface = selection.mgt_interface >= 0
                                 ? selection.mgt_interface == 1
                                 : (has_saved_disciple_interface
                                        ? saved_disciple_interface
                                        : false);
    app.host_networking_enabled = false;
    app_load_saved_toggle("next_host_networking",
                          &app.host_networking_enabled);
    app.mouse_x = 128;
    app.mouse_y = 96;
    app.integer_scaling = true;
    app.crt_scanlines = false;
    app_load_saved_toggle("crt_scanlines", &app.crt_scanlines);
    app.crt_framebuffer = (uint32_t *)malloc(
        (size_t)ZX_SCREEN_MAX_WIDTH * (size_t)ZX_SCREEN_HEIGHT * sizeof(uint32_t));
    app_load_recent_media(&app);
    tape_init(&app.tape);
    dsk_init(&app.disk);
    dsk_init(&app.disk2);
    microdrive_bank_init(&app.microdrives);
    app_audio_init(&app);
    app_controller_init(&app);

    char error_buffer[256];
    if (!app_load_model_roms(
            &app,
            selection.model,
            app_rom_set_for_model_const(&app.roms, selection.model),
            error_buffer,
            sizeof(error_buffer)))
    {
        fprintf(stderr, "%s\n", error_buffer);
        app_show_error(error_buffer);
        app_controller_shutdown(&app);
        app_audio_shutdown(&app);
        tape_discard(&app.tape);
        return 1;
    }
    app_sync_tape_stop_mode(&app);

    app.bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    app.bitmap_info.bmiHeader.biWidth = ZX_SCREEN_WIDTH;
    app.bitmap_info.bmiHeader.biHeight = -ZX_SCREEN_HEIGHT;
    app.bitmap_info.bmiHeader.biPlanes = 1;
    app.bitmap_info.bmiHeader.biBitCount = 32;
    app.bitmap_info.bmiHeader.biCompression = BI_RGB;

    ZeroMemory(&common_controls, sizeof(common_controls));
    common_controls.dwSize = sizeof(common_controls);
    common_controls.dwICC = ICC_BAR_CLASSES;
    InitCommonControlsEx(&common_controls);

    /* 1 ms timer resolution lets the idle loop's short waits wake on time
       instead of the default ~15.6 ms, giving even frame pacing. */
    timeBeginPeriod(1);
    QueryPerformanceFrequency(&app.perf_freq);
    QueryPerformanceCounter(&app.last_tick);

    HINSTANCE instance = GetModuleHandleA(NULL);
    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = app_wndproc;
    wc.hInstance = instance;
    wc.lpszClassName = "ZXSpecEmuWindow";
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (RegisterClassA(&wc) == 0)
    {
        fprintf(stderr, "RegisterClass failed.\n");
        app_show_error("RegisterClass failed.");
        app_controller_shutdown(&app);
        app_audio_shutdown(&app);
        tape_discard(&app.tape);
        return 1;
    }
    if (!app_register_tool_window_classes(instance))
    {
        fprintf(stderr, "Tool window registration failed.\n");
        app_show_error("Tool window registration failed.");
        app_controller_shutdown(&app);
        app_audio_shutdown(&app);
        tape_discard(&app.tape);
        return 1;
    }

    HMENU menu = app_create_menu();
    if (menu == NULL)
    {
        fprintf(stderr, "CreateMenu failed.\n");
        app_show_error("CreateMenu failed.");
        app_controller_shutdown(&app);
        app_audio_shutdown(&app);
        tape_discard(&app.tape);
        return 1;
    }

    RECT desired = {0, 0, ZX_SCREEN_WIDTH * 2, ZX_SCREEN_HEIGHT * 2};
    AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, TRUE);
    HWND hwnd = CreateWindowExA(
        0,
        wc.lpszClassName,
        "ZX Spectrum Emulator",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        desired.right - desired.left,
        desired.bottom - desired.top,
        NULL,
        menu,
        instance,
        &app);
    app_apply_window_icons(hwnd);
    if (hwnd == NULL)
    {
        fprintf(stderr, "CreateWindowEx failed.\n");
        app_show_error("CreateWindowEx failed.");
        app_controller_shutdown(&app);
        app_audio_shutdown(&app);
        tape_discard(&app.tape);
        return 1;
    }

    app.main_hwnd = hwnd;
    app.main_menu = menu;
    app_load_saved_toggle("next_autosave", &app.next_autosave);
    app.debug.step_over_loops = true;
    app.debug.step_out_to_return = true;
    app.debug.break_on_invalid_condition = true;
    app_load_saved_toggle("debug_step_over_loops", &app.debug.step_over_loops);
    app_load_saved_toggle("debug_step_out_return", &app.debug.step_out_to_return);
    app_load_saved_toggle("debug_break_invalid_condition", &app.debug.break_on_invalid_condition);
    (void)app_rewind_init(&app);
    app_rewind_capture(&app);
    app_update_title(hwnd, &app.spec);
    app_update_model_menu(hwnd, app.spec.model);
    app_update_microdrive_menu(hwnd, &app);
    app_update_sound_menu(hwnd, &app);
    app_update_disk_menu(hwnd, app.disk.inserted, !app.disk.source_read_only);
    app_update_disk2_menu(hwnd, &app.disk2);
    app_update_runtime_menu(hwnd, &app);
    app_update_input_menu(hwnd, &app);
    app_update_recent_menu(hwnd, &app);
    app_update_tape_menu(
        hwnd,
        app.tape_autoload_enabled,
        app.fast_tape_loading_enabled);
    app.running = true;
    app_debug_load_points(&app);
    /* A plain launch returns to the Next if it was the last machine used.
       Command-line models, ROMs, and media choose the machine themselves. */
    if (argc <= 1 && app_load_saved_machine_is_next() &&
        !app_switch_next(hwnd, &app, error_buffer, sizeof(error_buffer)))
    {
        app_save_machine_is_next(false);
    }
    app_debug_machine_changed(&app);
    if (startup_media_path != NULL &&
        !app_load_media_path(
            hwnd,
            &app,
            startup_media_path,
            app.spec.model != SPECTRUM_MODEL_48K,
            error_buffer,
            sizeof(error_buffer)))
    {
        app_show_error(error_buffer);
    }
    if (startup_media_path2 != NULL)
    {
        if (!app_load_disk2_file(&app, startup_media_path2, error_buffer, sizeof(error_buffer)))
            app_show_error(error_buffer);
        app_update_disk2_menu(hwnd, &app.disk2);
    }

    /* The shell keeps the Working in Background cursor active until a GUI
       process makes its first GetMessage call. The emulator normally uses
       PeekMessage so it can keep stepping frames while the queue is empty;
       retrieve one harmless posted message here to complete that startup
       handshake without changing the non-blocking main loop. */
    {
        MSG startup_message;
        if (PostMessageA(hwnd, WM_NULL, 0, 0) &&
            GetMessageA(&startup_message, NULL, 0, 0) > 0)
        {
            TranslateMessage(&startup_message);
            DispatchMessageA(&startup_message);
        }
    }
    QueryPerformanceCounter(&app.last_tick);

    while (app.running)
    {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (app.debug.assembler_find_dialog != NULL &&
                IsDialogMessageA(app.debug.assembler_find_dialog, &msg))
            {
                continue;
            }
            if (app.debug.debugger_hwnd != NULL &&
                app.debug.debugger_accel != NULL &&
                (msg.hwnd == app.debug.debugger_hwnd || IsChild(app.debug.debugger_hwnd, msg.hwnd)) &&
                TranslateAcceleratorA(app.debug.debugger_hwnd, app.debug.debugger_accel, &msg))
            {
                continue;
            }
            if (app.debug.debugger_hwnd != NULL &&
                app.debug.debugger_panel != NULL &&
                (msg.hwnd == app.debug.debugger_panel || IsChild(app.debug.debugger_panel, msg.hwnd)) &&
                msg.message == WM_KEYDOWN &&
                msg.wParam == VK_TAB &&
                IsDialogMessageA(app.debug.debugger_panel, &msg))
            {
                continue;
            }
            if (app.debug.poke_hwnd != NULL &&
                app.debug.poke_panel != NULL &&
                (msg.hwnd == app.debug.poke_panel || IsChild(app.debug.poke_panel, msg.hwnd)) &&
                msg.message == WM_KEYDOWN &&
                msg.wParam == VK_TAB &&
                IsDialogMessageA(app.debug.poke_panel, &msg))
            {
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        app_tick_emulator(&app);
        /* Yield to Windows between timing slices, but wake immediately when
           input or window work arrives instead of polling at full speed. */
        MsgWaitForMultipleObjectsEx(0, NULL, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    /* A tape/snapshot worker may have posted a completion message without the
       handler running yet. Drain remaining completion messages and clear any
       in-flight flags a worker that could not post left set, so a load cannot
       wedge a later launch path. The WM_DESTROY drain already ran the handlers
       while the window was alive; this is the belt-and-braces pass. */
    app_drain_load_completions(&app);
    timeEndPeriod(1);
    /* Media opened from the command line can change machine without a menu
       choice, so record whichever machine was running at exit. */
    free(app.tape_recording.pulses);
    if (app.if1_serial.input != NULL)
        fclose(app.if1_serial.input);
    if (app.if1_serial.output != NULL)
        fclose(app.if1_serial.output);
    app_save_machine_is_next(app.machine_kind == APP_MACHINE_NEXT);

    /* The menu bar is normally destroyed with the window, but destroy it here
       too if it is still alive so the handle never leaks at exit. */
    if (app.main_menu != NULL && IsMenu(app.main_menu))
    {
        DestroyMenu(app.main_menu);
        app.main_menu = NULL;
    }

    app_controller_shutdown(&app);
    app_audio_shutdown(&app);
    tape_discard(&app.tape);
    dsk_discard(&app.disk);
    dsk_discard(&app.disk2);
    microdrive_bank_discard(&app.microdrives);
    app_next_sd_flush_folder(&app);
    next_machine_discard(&app.next);
    for (unsigned i = 0; i < 10; ++i)
        if (app.slot_images[i]) DeleteObject(app.slot_images[i]);
    app_rewind_discard(&app);
    app_debug_free_storage(&app);
    free(app.crt_framebuffer);
    return 0;
}
