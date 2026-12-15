#pragma once
/*#
    # zx.h

    A ZX Spectrum 48K / 128 emulator in a C header.

    Do this:
    ~~~C
    #define CHIPS_IMPL
    ~~~
    before you include this file in *one* C or C++ file to create the
    implementation.

    Optionally provide the following macros with your own implementation

    ~~~C
    CHIPS_ASSERT(c)
    ~~~
        your own assert macro (default: assert(c))

    You need to include the following headers before including zx.h:

    - chips/chips_common.h
    - chips/z80.h
    - chips/beeper.h
    - chips/ay38910.h
    - chips/sp0256.h
    - chips/mem.h
    - chips/kbd.h
    - chips/clk.h

    ## The ZX Spectrum 48K

    TODO!

    ## The ZX Spectrum 128

    TODO!

    ## TODO:
    - reads from port 0xFF must return 'current VRAM bytes
    - video decoding only has scanline accuracy, not pixel accuracy

    ## zlib/libpng license

    Copyright (c) 2018 Andre Weissflog
    This software is provided 'as-is', without any express or implied warranty.
    In no event will the authors be held liable for any damages arising from the
    use of this software.
    Permission is granted to anyone to use this software for any purpose,
    including commercial applications, and to alter it and redistribute it
    freely, subject to the following restrictions:
        1. The origin of this software must not be misrepresented; you must not
        claim that you wrote the original software. If you use this software in a
        product, an acknowledgment in the product documentation would be
        appreciated but is not required.
        2. Altered source versions must be plainly marked as such, and must not
        be misrepresented as being the original software.
        3. This notice may not be removed or altered from any source
        distribution.
#*/
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdalign.h>
#include <math.h>
#include "chips/sp0256.h"

#ifdef __cplusplus
extern "C" {
#endif

// bump this whenever the zx_t struct layout changes
#define ZX_SNAPSHOT_VERSION (0x0014)

#define ZX_MAX_AUDIO_SAMPLES (1024)      // max number of audio samples in internal sample buffer
#define ZX_DEFAULT_AUDIO_SAMPLES (128)   // default number of samples in internal sample buffer
#define ZX_FRAMEBUFFER_WIDTH (640)
#define ZX_FRAMEBUFFER_HEIGHT (256)
#define ZX_FRAMEBUFFER_SIZE_BYTES (ZX_FRAMEBUFFER_WIDTH * ZX_FRAMEBUFFER_HEIGHT)
#define ZX_DISPLAY_WIDTH (320)
#define ZX_HIRES_DISPLAY_WIDTH (640)
#define ZX_DISPLAY_HEIGHT (256)
#define ZX_PLUS3_MAX_SECTOR_SIZE (8192)
#define ZX_ULAPLUS_PALETTE_SIZE (64)
#define ZX_ULAPLUS_MAX_SCANLINE_EVENTS (64)
#define ZX_INTERFACE1_ROM_SIZE (0x2000)
#define ZX_AMX_MOUSE_QUEUE_SIZE (256)
#define ZX_MULTIFACE_ROM_SIZE (0x2000)
#define ZX_MULTIFACE_RAM_SIZE (0x4000)
#define ZX_MICRODRIVE_COUNT (2)

// ZX Spectrum models
typedef enum {
    ZX_TYPE_48K,
    ZX_TYPE_128,
    ZX_TYPE_PLUS2A,
    ZX_TYPE_PLUS3,
} zx_type_t;

/* Ferranti ULA fetch phase. Measured states are baseline (14335/14338,
   the wiki's "early timing", which STANDARD already is) and late (+1).
   EARLY is kept for ABI compatibility and behaves exactly as STANDARD:
   no hardware state sits one T-state earlier. Gate-array machines do
   not drift at all. */
typedef enum {
    ZX_ULA_TIMING_STANDARD,
    ZX_ULA_TIMING_EARLY,
    ZX_ULA_TIMING_LATE,
} zx_ula_timing_t;

// ZX Spectrum joystick types
typedef enum {
    ZX_JOYSTICKTYPE_NONE,
    ZX_JOYSTICKTYPE_KEMPSTON,
    ZX_JOYSTICKTYPE_SINCLAIR_1,
    ZX_JOYSTICKTYPE_SINCLAIR_2,
    ZX_JOYSTICKTYPE_CURSOR,
    ZX_JOYSTICKTYPE_FULLER,
} zx_joystick_type_t;

// joystick mask bits
#define ZX_JOYSTICK_RIGHT   (1<<0)
#define ZX_JOYSTICK_LEFT    (1<<1)
#define ZX_JOYSTICK_DOWN    (1<<2)
#define ZX_JOYSTICK_UP      (1<<3)
#define ZX_JOYSTICK_BTN     (1<<4)

#define ZX_MOUSE_RIGHT      (1<<0)
#define ZX_MOUSE_LEFT       (1<<1)
#define ZX_MOUSE_MIDDLE     (1<<2)

typedef bool (*zx_tape_input_callback_t)(void *user_data, uint64_t tick_count);
typedef bool (*zx_tape_load_trap_callback_t)(void *user_data, void *machine);
typedef bool (*zx_disk_ready_callback_t)(void *user_data, uint8_t drive);
typedef bool (*zx_disk_read_sector_callback_t)(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t r,
    uint8_t n,
    uint8_t *buffer,
    uint32_t buffer_size,
    uint32_t *data_size,
    uint8_t *st1,
    uint8_t *st2);
typedef bool (*zx_disk_write_sector_callback_t)(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t r,
    uint8_t n,
    const uint8_t *buffer,
    uint32_t data_size);
typedef bool (*zx_disk_sector_id_callback_t)(
    void *user_data,
    uint8_t drive,
    uint8_t c,
    uint8_t h,
    uint8_t index,
    uint8_t *out_c,
    uint8_t *out_h,
    uint8_t *out_r,
    uint8_t *out_n,
    uint8_t *st1,
    uint8_t *st2);
typedef bool (*zx_microdrive_ready_callback_t)(void *user_data, uint8_t drive);
typedef bool (*zx_microdrive_write_protected_callback_t)(void *user_data, uint8_t drive);
typedef uint32_t (*zx_microdrive_length_callback_t)(void *user_data, uint8_t drive);
typedef uint8_t (*zx_microdrive_read_callback_t)(void *user_data, uint8_t drive, uint32_t offset);
typedef void (*zx_microdrive_write_callback_t)(
    void *user_data,
    uint8_t drive,
    uint32_t offset,
    uint8_t value);
typedef uint8_t (*zx_expansion_port_in_callback_t)(void *user_data, uint16_t port);
typedef void (*zx_expansion_port_out_callback_t)(void *user_data, uint16_t port, uint8_t value);
typedef void (*zx_printer_write_callback_t)(void *user_data, uint8_t value);
typedef uint8_t (*zx_expansion_memory_read_callback_t)(void *user_data, uint16_t address, bool *handled);
typedef void (*zx_expansion_memory_write_callback_t)(void *user_data, uint16_t address, uint8_t value, bool *handled);

// config parameters for zx_init()
typedef struct {
    bool pentagon;                     // Pentagon 128 timing with the 128K memory map
    zx_type_t type;                     // default is ZX_TYPE_48K
    zx_ula_timing_t ula_timing;         // standard, early, or late fetch phase
    zx_joystick_type_t joystick_type;   // what joystick to emulate, default is ZX_JOYSTICK_NONE
    chips_debug_t debug;                // optional debugger hook
    struct {
        chips_audio_callback_t callback;
        int num_samples;
        int sample_rate;
        float beeper_volume;
        float ay_volume;
    } audio;
    struct {
        zx_tape_input_callback_t callback;
        zx_tape_load_trap_callback_t load_trap;
        void *user_data;
    } tape;
    struct {
        zx_disk_ready_callback_t ready;
        zx_disk_read_sector_callback_t read_sector;
        zx_disk_write_sector_callback_t write_sector;
        zx_disk_sector_id_callback_t sector_id;
        void *user_data;
    } disk;
    struct {
        bool enabled;
        chips_range_t rom;
        zx_microdrive_ready_callback_t ready;
        zx_microdrive_write_protected_callback_t write_protected;
        zx_microdrive_length_callback_t length;
        zx_microdrive_read_callback_t read;
        zx_microdrive_write_callback_t write;
        void *user_data;
    } interface1;
    struct {
        bool fuller_audio;
        bool specdrum;
        bool covox;
        bool multiface_enabled;
        chips_range_t multiface_rom;
        bool plusd_enabled;
        chips_range_t plusd_rom;
        chips_range_t plusd_ram;
        zx_expansion_port_in_callback_t plusd_port_in;
        zx_expansion_port_out_callback_t plusd_port_out;
        void *plusd_user_data;
        zx_printer_write_callback_t plusd_printer_write;
        bool disciple_enabled;
        chips_range_t disciple_rom;
        chips_range_t disciple_ram;
        zx_expansion_port_in_callback_t disciple_port_in;
        zx_expansion_port_out_callback_t disciple_port_out;
        void *disciple_user_data;
        zx_printer_write_callback_t disciple_printer_write;
        bool beta_enabled;
        chips_range_t beta_rom;
        zx_expansion_port_in_callback_t beta_port_in;
        zx_expansion_port_out_callback_t beta_port_out;
        void *beta_user_data;
        bool didaktik_enabled;
        chips_range_t didaktik_rom;
        chips_range_t didaktik_ram;
        zx_expansion_port_in_callback_t didaktik_port_in;
        zx_expansion_port_out_callback_t didaktik_port_out;
        void *didaktik_user_data;
        bool opus_enabled;
        chips_range_t opus_rom;
        chips_range_t opus_ram;
        zx_expansion_memory_read_callback_t opus_memory_read;
        zx_expansion_memory_write_callback_t opus_memory_write;
        void *opus_user_data;
        bool uspeech_enabled;            // Currah uSpeech (SP0256-AL2) attached
        chips_range_t uspeech_rom;       // 2 KB BIOS ROM (copied if >= 0x800)
        zx_printer_write_callback_t printer_write; // +3 Centronics strobe output
        void *printer_user_data;
    } expansion;
    // ROM images
    struct {
        // ZX Spectrum 48K
        chips_range_t zx48k;
        // ZX Spectrum 128
        chips_range_t zx128_0;
        chips_range_t zx128_1;
        // ZX Spectrum +3
        chips_range_t zxplus3_0;
        chips_range_t zxplus3_1;
        chips_range_t zxplus3_2;
        chips_range_t zxplus3_3;
    } roms;
} zx_desc_t;

// ZX emulator state
typedef struct {
    z80_t cpu;
    beeper_t beeper;
    ay38910_t ay;
    bool pentagon;                     // Pentagon 128 timing with the 128K memory map
    zx_type_t type;
    zx_ula_timing_t ula_timing;
    zx_joystick_type_t joystick_type;
    bool memory_paging_disabled;
    uint8_t kbd_joymask;        // joystick mask from keyboard joystick emulation
    uint8_t joy_joymask;        // joystick mask from zx_joystick()
    uint8_t mouse_x;
    uint8_t mouse_y;
    uint8_t mouse_buttons;
    bool kempston_mouse_enabled;
    // AMX Z80 PIO vectors, direction inputs, and pending movement interrupts
    bool amx_mouse_enabled;
    uint8_t amx_vector_x;
    uint8_t amx_vector_y;
    uint8_t amx_data_x;
    uint8_t amx_data_y;
    bool amx_interrupt_enabled_x;
    bool amx_interrupt_enabled_y;
    bool amx_interrupt_active;
    bool amx_interrupt_ack_active;
    uint8_t amx_interrupt_vector;
    uint8_t amx_event_queue[ZX_AMX_MOUSE_QUEUE_SIZE];
    uint16_t amx_event_head;
    uint16_t amx_event_tail;
    uint16_t amx_event_count;
    bool fuller_audio_enabled;
    bool specdrum_enabled;
    bool covox_enabled;
    uint8_t specdrum_value;
    uint8_t covox_value;
    zx_printer_write_callback_t printer_write;
    void *printer_user_data;
    uint8_t printer_data_byte;
    bool printer_strobe;
    /* Currah uSpeech: SP0256-AL2 speech processor behind a 2 KB BIOS ROM
       toggled by any access to 0038h. */
    bool uspeech_enabled;
    bool uspeech_paged;
    uint8_t uspeech_rom[0x800];
    sp0256_t speech;
    uint32_t speech_step_accum;
    float speech_level_sum;
    uint32_t speech_level_count;
    float speech_last_level; /* last 10 kHz SP0256 level, held between steps */
    float beeper_dc;        /* long-window DC follower for the beeper mix */
    uint32_t ay_clock_accum; /* fractional AY clock accumulator (Fuller) */
    uint32_t tick_count;
    uint8_t asic_bus_latch;
    uint32_t frame_tstate;
    uint8_t last_mem_config;    // last out to 0x7FFD
    uint8_t last_plus3_mem_config; // last out to 0x1FFD
    uint8_t last_fe_out;        // last out value to 0xFE port
    uint8_t blink_counter;      // incremented on each vblank
    uint8_t border_color;
    uint8_t ulaplus_register;
    uint8_t ulaplus_mode;
    uint8_t timex_video_mode;
    uint8_t ulaplus_palette[ZX_ULAPLUS_PALETTE_SIZE];
    uint32_t ulaplus_colors[256];
    bool ulaplus_enabled;
    uint8_t ulaplus_line_palette[ZX_ULAPLUS_PALETTE_SIZE];
    bool ulaplus_line_enabled;
    uint8_t line_border_color;
    uint8_t line_border_mode;
    uint16_t line_left_border[16];
    uint16_t next_left_border[16];
    bool line_left_ulaplus;
    bool next_left_ulaplus;
    uint8_t line_bitmap[32];
    uint8_t line_attributes[32];
    uint8_t line_video_mode[32];
    uint32_t line_bitmap_valid;
    uint32_t line_attributes_valid;
    bool ulaplus_scanline_enabled[ZX_FRAMEBUFFER_HEIGHT];
    bool hires_scanline[ZX_FRAMEBUFFER_HEIGHT];
    struct {
        uint16_t tstate;
        uint8_t register_index;
        uint8_t value;
    } ulaplus_line_events[ZX_ULAPLUS_MAX_SCANLINE_EVENTS];
    uint8_t ulaplus_line_event_count;
    bool contention_cycle_active;
    uint8_t contention_wait_remaining;
    int frame_scan_lines;
    int top_border_scanlines;
    int scanline_period;
    int scanline_counter;
    int scanline_y;
    int int_counter;
    uint32_t display_ram_bank;
    kbd_t kbd;
    mem_t mem;
    uint64_t pins;
    uint64_t freq_hz;
    bool valid;
    chips_debug_t debug;
    zx_tape_input_callback_t tape_callback;
    zx_tape_load_trap_callback_t tape_load_trap;
    void *tape_user_data;
    zx_disk_ready_callback_t disk_ready;
    zx_disk_read_sector_callback_t disk_read_sector;
    zx_disk_write_sector_callback_t disk_write_sector;
    zx_disk_sector_id_callback_t disk_sector_id;
    bool (*disk_format_track)(void *, uint8_t, uint8_t, uint8_t,
                              const uint8_t *, uint8_t, uint8_t);
    void (*tape_output)(void *, bool, uint64_t);
    void *disk_user_data;
    bool interface1_enabled;
    bool interface1_paged;
    uint8_t interface1_rom[ZX_INTERFACE1_ROM_SIZE];
    bool multiface_enabled;
    bool multiface_paged;
    bool multiface_software_lockout;
    bool multiface_red_button_disabled;
    bool multiface_16k_ram_mode;
    uint8_t multiface_nmi_ticks;
    uint8_t multiface_rom[ZX_MULTIFACE_ROM_SIZE];
    bool plusd_enabled;
    bool plusd_paged;
    uint8_t *plusd_rom;
    uint8_t *plusd_ram;
    zx_expansion_port_in_callback_t plusd_port_in;
    zx_expansion_port_out_callback_t plusd_port_out;
    void *plusd_user_data;
    zx_printer_write_callback_t plusd_printer_write;
    bool disciple_enabled;
    bool disciple_paged;
    bool disciple_swapped;
    uint32_t disciple_reset_delay;
    uint8_t *disciple_rom;
    uint8_t *disciple_ram;
    zx_expansion_port_in_callback_t disciple_port_in;
    zx_expansion_port_out_callback_t disciple_port_out;
    void *disciple_user_data;
    zx_printer_write_callback_t disciple_printer_write;
    bool beta_enabled;
    bool beta_paged;
    uint8_t *beta_rom;
    zx_expansion_port_in_callback_t beta_port_in;
    zx_expansion_port_out_callback_t beta_port_out;
    void *beta_user_data;
    bool didaktik_enabled;
    bool didaktik_paged;
    uint8_t *didaktik_rom;
    uint8_t *didaktik_ram;
    zx_expansion_port_in_callback_t didaktik_port_in;
    zx_expansion_port_out_callback_t didaktik_port_out;
    void *didaktik_user_data;
    bool opus_enabled;
    bool opus_paged;
    uint8_t *opus_rom;
    uint8_t *opus_ram;
    zx_expansion_memory_read_callback_t opus_memory_read;
    zx_expansion_memory_write_callback_t opus_memory_write;
    void *opus_user_data;
    uint8_t multiface_ram[ZX_MULTIFACE_RAM_SIZE];
    zx_microdrive_ready_callback_t microdrive_ready;
    zx_microdrive_write_protected_callback_t microdrive_write_protected;
    zx_microdrive_length_callback_t microdrive_length;
    zx_microdrive_read_callback_t microdrive_read;
    zx_microdrive_write_callback_t microdrive_write;
    void *microdrive_user_data;
    uint8_t interface1_comms_clock;
    uint8_t interface1_control;
    uint8_t (*interface1_link_read)(void *, uint8_t, bool, uint32_t);
    void (*interface1_link_write)(void *, uint8_t, uint8_t, uint32_t);
    void *interface1_link_data;
    uint16_t interface1_wait;
    uint8_t (*microdrive_raw_flags)(void *, uint8_t, uint32_t);
    void (*microdrive_raw_write)(void *, uint8_t, uint32_t, uint8_t, bool);
    struct {
        uint32_t head_pos;
        uint16_t transferred;
        uint16_t max_bytes;
        uint8_t last;
        uint8_t gap;
        uint8_t sync;
        bool motor_on;
    } microdrive[ZX_MICRODRIVE_COUNT];
    struct {
        chips_audio_callback_t callback;
        int num_samples;
        int sample_pos;
        float sample_buffer[ZX_MAX_AUDIO_SAMPLES];
    } audio;
    struct {
        uint8_t command;
        uint8_t params[8];
        uint8_t results[7];
        uint8_t param_count;
        uint8_t param_expected;
        uint8_t result_count;
        uint8_t result_index;
        uint8_t last_drive;
        uint8_t cylinder[4];
        uint8_t id_index[4][2];
        uint8_t transfer_mode;
        uint8_t transfer_c;
        uint8_t transfer_h;
        uint8_t transfer_r;
        uint8_t transfer_n;
        uint8_t transfer_eot;
        uint8_t transfer_st1;
        uint8_t transfer_st2;
        uint8_t last_bad_c;
        uint8_t last_bad_h;
        uint8_t last_bad_r;
        uint8_t last_bad_n;
        uint8_t bad_sector_repeats;
        uint32_t transfer_size;
        uint32_t transfer_pos;
        uint32_t data_ready_tick;
        uint8_t transfer[ZX_PLUS3_MAX_SECTOR_SIZE];
        bool interrupt_pending;
    } plus3_fdc;
    uint8_t ram[8][0x4000];
    uint8_t rom[4][0x4000];
    uint8_t junk[0x4000];
    alignas(64) uint8_t fb[ZX_FRAMEBUFFER_SIZE_BYTES];
} zx_t;

// initialize a new ZX Spectrum instance
void zx_init(zx_t* sys, const zx_desc_t* desc);
// discard a ZX Spectrum instance
void zx_discard(zx_t* sys);
// reset a ZX Spectrum instance
void zx_reset(zx_t* sys);
// query information about display requirements, can be called with nullptr
chips_display_info_t zx_display_info(zx_t* sys);
// resolve one indexed framebuffer pixel to the colour active on its scanline
uint32_t zx_display_color(const zx_t* sys, int y, uint8_t color_index);
// query the active source width (standard/hi-colour or Timex hi-resolution)
int zx_display_width(const zx_t* sys);
/* Redraw the display from current memory without advancing the machine. */
void zx_refresh_display(zx_t* sys);
// run ZX Spectrum instance for a given number of microseconds, return number of ticks
uint32_t zx_exec(zx_t* sys, uint32_t micro_seconds);
// run ZX Spectrum instance for an exact number of CPU T-states
uint32_t zx_exec_ticks(zx_t* sys, uint32_t num_ticks);
// send a key-down event
void zx_key_down(zx_t* sys, int key_code);
// send a key-up event
void zx_key_up(zx_t* sys, int key_code);
// enable/disable joystick emulation
void zx_set_joystick_type(zx_t* sys, zx_joystick_type_t type);
// get current joystick emulation type
zx_joystick_type_t zx_joystick_type(zx_t* sys);
// set joystick mask (combination of ZX_JOYSTICK_*)
void zx_joystick(zx_t* sys, uint8_t mask);
// enable or disable the Kempston mouse ports
void zx_set_kempston_mouse_enabled(zx_t* sys, bool enabled);
// enable or disable AMX PIO ports 1F/3F/5F/7F, button port DF, and IM2 movement
void zx_set_amx_mouse_enabled(zx_t* sys, bool enabled);
// update Kempston counters and the active-high button mask shared with AMX
void zx_mouse(zx_t* sys, uint8_t x, uint8_t y, uint8_t buttons);
// queue one AMX PIO interrupt per movement step, with positive Y moving upwards
void zx_amx_mouse_move(zx_t* sys, int delta_x, int delta_y);
// configure optional audio peripherals
void zx_set_expansion_audio(zx_t* sys, bool fuller_audio, bool specdrum, bool covox);
// attach or detach the Currah uSpeech speech synthesiser (SP0256-AL2)
void zx_set_uspeech_enabled(zx_t* sys, bool enabled);
// enable/disable an already configured Multiface and press its red NMI button
void zx_set_multiface_enabled(zx_t* sys, bool enabled);
// page out the Multiface and Interface 1 ROMs (used before restoring a snapshot)
void zx_unpage_peripherals(zx_t* sys);
void zx_multiface_nmi(zx_t* sys);
// set a callback used for EAR/tape input sampling during ULA reads
void zx_set_tape_input(zx_t* sys, zx_tape_input_callback_t callback, void *user_data);
// set a callback used to fast-trap the ROM tape loader for standard blocks
void zx_set_tape_load_trap(zx_t* sys, zx_tape_load_trap_callback_t callback, void *user_data);
// set callbacks used by the Spectrum +3 floppy controller
void zx_set_disk_callbacks(
    zx_t* sys,
    zx_disk_ready_callback_t ready,
    zx_disk_read_sector_callback_t read_sector,
    zx_disk_write_sector_callback_t write_sector,
    zx_disk_sector_id_callback_t sector_id,
    void *user_data);
// notify the +3 controller that media was inserted or ejected
void zx_notify_disk_changed(zx_t* sys);
// load a ZX Z80 file into the emulator
bool zx_quickload(zx_t* sys, chips_range_t data);
// save a snapshot, patches any pointers to zero, returns a snapshot version
uint32_t zx_save_snapshot(zx_t* sys, zx_t* dst);
// load a snapshot, returns false if snapshot version doesn't match
bool zx_load_snapshot(zx_t* sys, uint32_t version, zx_t* src);

#ifdef __cplusplus
} // extern "C"
#endif

/*-- IMPLEMENTATION ----------------------------------------------------------*/
#ifdef CHIPS_IMPL
#include <string.h>
#ifndef CHIPS_ASSERT
    #include <assert.h>
    #define CHIPS_ASSERT(c) assert(c)
#endif

static void _zx_init_memory_map(zx_t* sys);
static void _zx_init_keyboard_matrix(zx_t* sys);
static uint8_t _zx_contention_delay_at(const zx_t* sys, uint32_t tstate);
static uint8_t _zx_contention_delay(const zx_t* sys);
static uint8_t _zx_io_contention_delay(const zx_t* sys, uint16_t port);
static void _zx_multiface_page(zx_t* sys);
static bool _zx_is_contended_addr(zx_t* sys, uint16_t addr);
static bool _zx_should_apply_memory_contention(zx_t* sys, uint64_t pins);
static void _zx_interface1_reset(zx_t* sys);
static void _zx_interface1_page(zx_t* sys);
static void _zx_interface1_unpage(zx_t* sys);
static uint8_t _zx_interface1_port_in(zx_t* sys, uint16_t port);
static void _zx_interface1_port_out(zx_t* sys, uint16_t port, uint8_t value);
static void _zx_plusd_page(zx_t* sys);
static void _zx_plusd_unpage(zx_t* sys);
static void _zx_disciple_page(zx_t* sys);
static void _zx_disciple_unpage(zx_t* sys);
static void _zx_beta_page(zx_t* sys);
static void _zx_beta_unpage(zx_t* sys);
static void _zx_didaktik_page(zx_t* sys);
static void _zx_didaktik_unpage(zx_t* sys);
static void _zx_opus_page(zx_t* sys);
static void _zx_opus_unpage(zx_t* sys);
static void _zx_update_memory_map_plus3(zx_t* sys);
static void _zx_reapply_paged_overlays(zx_t* sys);
static void _zx_uspeech_page(zx_t* sys);

#define _ZX_DEFAULT(val,def) (((val) != 0) ? (val) : (def))

#define _ZX_48K_FREQUENCY (3500000)
#define _ZX_128_FREQUENCY (3546894)

static const uint32_t _zx_standard_palette[16] = {
    0xFF000000,     // std black
    0xFFD70000,     // std blue
    0xFF0000D7,     // std red
    0xFFD700D7,     // std magenta
    0xFF00D700,     // std green
    0xFFD7D700,     // std cyan
    0xFF00D7D7,     // std yellow
    0xFFD7D7D7,     // std white
    0xFF000000,     // bright black
    0xFFFF0000,     // bright blue
    0xFF0000FF,     // bright red
    0xFFFF00FF,     // bright magenta
    0xFF00FF00,     // bright green
    0xFFFFFF00,     // bright cyan
    0xFF00FFFF,     // bright yellow
    0xFFFFFFFF,     // bright white
};

/* The standard Spectrum colours expressed in the official ULAplus G3R3B2
   format. Keeping a useful reset palette avoids a black display if software
   enables palette mode before replacing every entry. */
static const uint8_t _zx_ulaplus_default_palette[ZX_ULAPLUS_PALETTE_SIZE] = {
    0x00, 0x02, 0x18, 0x1B, 0xC0, 0xC3, 0xD8, 0xDB,
    0x00, 0x02, 0x18, 0x1B, 0xC0, 0xC3, 0xD8, 0xDB,
    0x00, 0x03, 0x1C, 0x1F, 0xE0, 0xE3, 0xFC, 0xFF,
    0x00, 0x03, 0x1C, 0x1F, 0xE0, 0xE3, 0xFC, 0xFF,
    0xDB, 0xD8, 0xC3, 0xC0, 0x1B, 0x18, 0x02, 0x00,
    0xDB, 0xD8, 0xC3, 0xC0, 0x1B, 0x18, 0x02, 0x00,
    0xFF, 0xFC, 0xE3, 0xE0, 0x1F, 0x1C, 0x03, 0x00,
    0xFF, 0xFC, 0xE3, 0xE0, 0x1F, 0x1C, 0x03, 0x00,
};

static uint32_t _zx_ulaplus_decode_color(uint8_t color) {
    const uint8_t green3 = color >> 5;
    const uint8_t red3 = (color >> 2) & 7;
    const uint8_t blue2 = color & 3;
    const uint8_t blue3 = (uint8_t)((blue2 << 1) | ((blue2 >> 1) | (blue2 & 1)));
    const uint8_t red8 = (uint8_t)((red3 << 5) | (red3 << 2) | (red3 >> 1));
    const uint8_t green8 = (uint8_t)((green3 << 5) | (green3 << 2) | (green3 >> 1));
    const uint8_t blue8 = (uint8_t)((blue3 << 5) | (blue3 << 2) | (blue3 >> 1));
    return 0xFF000000u |
        ((uint32_t)blue8 << 16) |
        ((uint32_t)green8 << 8) |
        red8;
}

static void _zx_ulaplus_begin_scanline(zx_t* sys) {
    memcpy(
        sys->ulaplus_line_palette,
        sys->ulaplus_palette,
        sizeof(sys->ulaplus_line_palette));
    sys->ulaplus_line_enabled = sys->ulaplus_enabled;
    sys->line_border_color = sys->border_color;
    sys->line_border_mode = sys->timex_video_mode;
    memcpy(sys->line_left_border, sys->next_left_border, sizeof(sys->line_left_border));
    sys->line_left_ulaplus = sys->next_left_ulaplus;
    sys->next_left_ulaplus = false;
    sys->line_bitmap_valid = 0;
    sys->line_attributes_valid = 0;
    sys->ulaplus_line_event_count = 0;
}

static void _zx_ulaplus_reset(zx_t* sys) {
    sys->ulaplus_register = 0;
    sys->ulaplus_mode = 0;
    sys->ulaplus_enabled = false;
    sys->timex_video_mode = 0;
    for (unsigned i = 0; i < 16; ++i)
        sys->next_left_border[i] = (uint16_t)(sys->border_color |
            (_zx_ulaplus_default_palette[sys->border_color] << 8));
    sys->next_left_ulaplus = false;
    memcpy(
        sys->ulaplus_palette,
        _zx_ulaplus_default_palette,
        sizeof(sys->ulaplus_palette));
    memset(
        sys->ulaplus_scanline_enabled,
        0,
        sizeof(sys->ulaplus_scanline_enabled));
    _zx_ulaplus_begin_scanline(sys);
}

/* The register port only selects an ULAplus palette or mode register. Timex
   video mode remains controlled independently through port FF. */
static void _zx_ulaplus_select_register(zx_t* sys, uint8_t data) {
    sys->ulaplus_register = data;
}

static void _zx_ulaplus_record_event(
    zx_t* sys,
    uint8_t register_index,
    uint8_t value)
{
    uint16_t line_tstate = 0;
    if (sys->scanline_period > 0) {
        int elapsed = sys->scanline_period - sys->scanline_counter;
        if (elapsed < 0) {
            elapsed = 0;
        }
        else if (elapsed >= sys->scanline_period) {
            elapsed = sys->scanline_period - 1;
        }
        line_tstate = (uint16_t)elapsed;
    }

    if (sys->ulaplus_line_event_count > 0) {
        const uint8_t previous = (uint8_t)(sys->ulaplus_line_event_count - 1);
        if ((sys->ulaplus_line_events[previous].register_index == register_index) &&
            (sys->ulaplus_line_events[previous].value == value)) {
            return;
        }
    }
    if (sys->ulaplus_line_event_count < ZX_ULAPLUS_MAX_SCANLINE_EVENTS) {
        const uint8_t event = sys->ulaplus_line_event_count++;
        sys->ulaplus_line_events[event].tstate = line_tstate;
        sys->ulaplus_line_events[event].register_index = register_index;
        sys->ulaplus_line_events[event].value = value;
    }
}

static void _zx_ulaplus_write_data(zx_t* sys, uint8_t data) {
    const uint8_t group = sys->ulaplus_register >> 6;
    if (group == 0) {
        const uint8_t palette_index = sys->ulaplus_register & 0x3F;
        _zx_ulaplus_record_event(sys, palette_index, data);
        sys->ulaplus_palette[palette_index] = data;
    }
    else if (group == 1) {
        _zx_ulaplus_record_event(sys, ZX_ULAPLUS_PALETTE_SIZE, data);
        sys->ulaplus_mode = data;
        sys->ulaplus_enabled = (data & 1) != 0;
    }
}

static uint8_t _zx_ulaplus_read_data(const zx_t* sys) {
    const uint8_t group = sys->ulaplus_register >> 6;
    if (group == 0) {
        return sys->ulaplus_palette[sys->ulaplus_register & 0x3F];
    }
    if (group == 1) {
        return sys->ulaplus_mode;
    }
    return 0xFF;
}

enum {
    _ZX_AMX_X_RIGHT = 0,
    _ZX_AMX_X_LEFT,
    _ZX_AMX_Y_UP,
    _ZX_AMX_Y_DOWN
};

static void _zx_amx_reset(zx_t* sys) {
    sys->amx_vector_x = 0;
    sys->amx_vector_y = 0;
    sys->amx_data_x = 0xFF;
    sys->amx_data_y = 0xFF;
    sys->amx_interrupt_enabled_x = false;
    sys->amx_interrupt_enabled_y = false;
    sys->amx_interrupt_active = false;
    sys->amx_interrupt_ack_active = false;
    sys->amx_interrupt_vector = 0;
    sys->amx_event_head = 0;
    sys->amx_event_tail = 0;
    sys->amx_event_count = 0;
}

static bool _zx_amx_queue_event(zx_t* sys, uint8_t event) {
    if (sys->amx_event_count >= ZX_AMX_MOUSE_QUEUE_SIZE) {
        return false;
    }
    sys->amx_event_queue[sys->amx_event_tail] = event;
    sys->amx_event_tail =
        (uint16_t)((sys->amx_event_tail + 1) % ZX_AMX_MOUSE_QUEUE_SIZE);
    sys->amx_event_count++;
    return true;
}

static void _zx_amx_start_interrupt(zx_t* sys) {
    while (!sys->amx_interrupt_active && sys->amx_event_count > 0) {
        const uint8_t event = sys->amx_event_queue[sys->amx_event_head];
        sys->amx_event_head =
            (uint16_t)((sys->amx_event_head + 1) % ZX_AMX_MOUSE_QUEUE_SIZE);
        sys->amx_event_count--;
        if (event == _ZX_AMX_X_RIGHT || event == _ZX_AMX_X_LEFT) {
            if (!sys->amx_interrupt_enabled_x) {
                continue;
            }
            sys->amx_data_x = event == _ZX_AMX_X_RIGHT ? 0x00 : 0xFF;
            sys->amx_interrupt_vector = sys->amx_vector_x;
        }
        else {
            if (!sys->amx_interrupt_enabled_y) {
                continue;
            }
            sys->amx_data_y = event == _ZX_AMX_Y_UP ? 0x00 : 0xFF;
            sys->amx_interrupt_vector = sys->amx_vector_y;
        }
        sys->amx_interrupt_active = true;
    }
}

static void _zx_amx_control(zx_t* sys, bool x_axis, uint8_t data) {
    uint8_t* vector = x_axis ? &sys->amx_vector_x : &sys->amx_vector_y;
    bool* interrupt_enabled = x_axis
        ? &sys->amx_interrupt_enabled_x
        : &sys->amx_interrupt_enabled_y;

    /* Z80 PIO vector words have bit 0 clear. Interrupt-control words end in
       7h, with bit 7 selecting whether interrupts are enabled. Other PIO
       commands (including the 4Fh input-mode command) need no extra state. */
    if ((data & 1) == 0) {
        *vector = data;
    }
    else if ((data & 0x0F) == 0x07) {
        *interrupt_enabled = (data & 0x80) != 0;
    }
}

/* AY I/O port pin strapping on the Sinclair 128K-family boards: port A
   bit 6 (RS232 DTR) is held low so serial output is always allowed, all
   other inputs idle high (Fuse ay.c port_input 0xBF). The 48K has no
   such socket (pull-ups only), and the Next FPGA ties its AY port
   inputs high, so this callback is classic-128-only. */
static uint8_t _zx_ay_io_in(int port_id, void* user_data) {
    (void)user_data;
    return port_id == AY38910_PORT_A ? 0xBF : 0xFF;
}

void zx_init(zx_t* sys, const zx_desc_t* desc) {
    CHIPS_ASSERT(sys && desc);
    if (desc->debug.callback.func) { CHIPS_ASSERT(desc->debug.stopped); }

    memset(sys, 0, sizeof(zx_t));
    sys->valid = true;
    sys->type = desc->type;
    sys->pentagon = desc->pentagon && sys->type == ZX_TYPE_128;
    sys->ula_timing = desc->ula_timing <= ZX_ULA_TIMING_LATE
        ? desc->ula_timing : ZX_ULA_TIMING_STANDARD;
    sys->joystick_type = desc->joystick_type;
    sys->freq_hz = (sys->type == ZX_TYPE_48K || sys->pentagon) ? _ZX_48K_FREQUENCY : _ZX_128_FREQUENCY;
    sys->audio.callback = desc->audio.callback;
    /* Clamp rather than assert: in release builds the assert is compiled
       out and an out-of-range count would overrun sample_buffer. */
    sys->audio.num_samples = desc->audio.num_samples;
    if (sys->audio.num_samples < 1 || sys->audio.num_samples > ZX_MAX_AUDIO_SAMPLES) {
        sys->audio.num_samples = ZX_DEFAULT_AUDIO_SAMPLES;
    }
    sys->debug = desc->debug;
    sys->tape_callback = desc->tape.callback;
    sys->tape_load_trap = desc->tape.load_trap;
    sys->tape_user_data = desc->tape.user_data;
    sys->disk_ready = desc->disk.ready;
    sys->disk_read_sector = desc->disk.read_sector;
    sys->disk_write_sector = desc->disk.write_sector;
    sys->disk_sector_id = desc->disk.sector_id;
    sys->disk_user_data = desc->disk.user_data;
    sys->interface1_enabled =
        desc->interface1.enabled &&
        desc->type != ZX_TYPE_PLUS2A &&
        desc->type != ZX_TYPE_PLUS3 &&
        desc->interface1.rom.ptr != NULL &&
        desc->interface1.rom.size == ZX_INTERFACE1_ROM_SIZE;
    sys->microdrive_ready = desc->interface1.ready;
    sys->microdrive_write_protected = desc->interface1.write_protected;
    sys->microdrive_length = desc->interface1.length;
    sys->microdrive_read = desc->interface1.read;
    sys->microdrive_write = desc->interface1.write;
    sys->microdrive_user_data = desc->interface1.user_data;
    if (sys->interface1_enabled) {
        memcpy(
            sys->interface1_rom,
            desc->interface1.rom.ptr,
            ZX_INTERFACE1_ROM_SIZE);
    }
    sys->fuller_audio_enabled = desc->expansion.fuller_audio;
    sys->specdrum_enabled = desc->expansion.specdrum;
    sys->covox_enabled = desc->expansion.covox;
    sys->plusd_enabled = desc->expansion.plusd_enabled &&
        desc->expansion.plusd_rom.ptr != NULL &&
        desc->expansion.plusd_rom.size == 0x2000 &&
        desc->expansion.plusd_ram.ptr != NULL &&
        desc->expansion.plusd_ram.size == 0x2000 &&
        desc->type != ZX_TYPE_PLUS2A && desc->type != ZX_TYPE_PLUS3;
    if (sys->plusd_enabled) {
        sys->plusd_rom = (uint8_t *)desc->expansion.plusd_rom.ptr;
        sys->plusd_ram = (uint8_t *)desc->expansion.plusd_ram.ptr;
        sys->plusd_port_in = desc->expansion.plusd_port_in;
        sys->plusd_port_out = desc->expansion.plusd_port_out;
        sys->plusd_user_data = desc->expansion.plusd_user_data;
        sys->plusd_printer_write = desc->expansion.plusd_printer_write;
    }
    sys->disciple_enabled = desc->expansion.disciple_enabled &&
        desc->expansion.disciple_rom.ptr != NULL &&
        desc->expansion.disciple_rom.size == 0x2000 &&
        desc->expansion.disciple_ram.ptr != NULL &&
        desc->expansion.disciple_ram.size == 0x2000 &&
        desc->type != ZX_TYPE_PLUS2A && desc->type != ZX_TYPE_PLUS3;
    if (sys->disciple_enabled) {
        sys->disciple_rom = (uint8_t *)desc->expansion.disciple_rom.ptr;
        sys->disciple_ram = (uint8_t *)desc->expansion.disciple_ram.ptr;
        sys->disciple_port_in = desc->expansion.disciple_port_in;
        sys->disciple_port_out = desc->expansion.disciple_port_out;
        sys->disciple_user_data = desc->expansion.disciple_user_data;
        sys->disciple_printer_write = desc->expansion.disciple_printer_write;
    }
    sys->beta_enabled = desc->expansion.beta_enabled &&
        desc->expansion.beta_rom.ptr != NULL &&
        desc->expansion.beta_rom.size == 0x4000 &&
        desc->type != ZX_TYPE_PLUS2A && desc->type != ZX_TYPE_PLUS3;
    if (sys->beta_enabled) {
        sys->beta_rom = (uint8_t *)desc->expansion.beta_rom.ptr;
        sys->beta_port_in = desc->expansion.beta_port_in;
        sys->beta_port_out = desc->expansion.beta_port_out;
        sys->beta_user_data = desc->expansion.beta_user_data;
    }
    sys->didaktik_enabled = desc->expansion.didaktik_enabled &&
        desc->expansion.didaktik_rom.ptr != NULL &&
        (desc->expansion.didaktik_rom.size == 0x3800 || desc->expansion.didaktik_rom.size == 0x4000) &&
        desc->expansion.didaktik_ram.ptr != NULL && desc->expansion.didaktik_ram.size == 0x800;
    if (sys->didaktik_enabled) {
        sys->didaktik_rom = (uint8_t *)desc->expansion.didaktik_rom.ptr;
        sys->didaktik_ram = (uint8_t *)desc->expansion.didaktik_ram.ptr;
        sys->didaktik_port_in = desc->expansion.didaktik_port_in;
        sys->didaktik_port_out = desc->expansion.didaktik_port_out;
        sys->didaktik_user_data = desc->expansion.didaktik_user_data;
    }
    sys->opus_enabled = desc->expansion.opus_enabled &&
        desc->expansion.opus_rom.ptr != NULL && desc->expansion.opus_rom.size == 0x2000 &&
        desc->expansion.opus_ram.ptr != NULL && desc->expansion.opus_ram.size == 0x0800;
    if (sys->opus_enabled) {
        sys->opus_rom = (uint8_t *)desc->expansion.opus_rom.ptr;
        sys->opus_ram = (uint8_t *)desc->expansion.opus_ram.ptr;
        sys->opus_memory_read = desc->expansion.opus_memory_read;
        sys->opus_memory_write = desc->expansion.opus_memory_write;
        sys->opus_user_data = desc->expansion.opus_user_data;
    }
    sys->uspeech_enabled = desc->expansion.uspeech_enabled;
    sys->uspeech_paged = false;
    memset(sys->uspeech_rom, 0, sizeof(sys->uspeech_rom));
    if (desc->expansion.uspeech_rom.ptr != NULL && desc->expansion.uspeech_rom.size >= 0x800) {
        memcpy(sys->uspeech_rom, desc->expansion.uspeech_rom.ptr, 0x800);
    }
    sp0256_init(&sys->speech);
    sys->printer_write = desc->expansion.printer_write;
    sys->printer_user_data = desc->expansion.printer_user_data;
    sys->printer_data_byte = 0;
    sys->printer_strobe = false;
    sys->asic_bus_latch = 0xFF;
    sys->specdrum_value = 0;
    sys->covox_value = 0x80;
    sys->multiface_enabled =
        desc->expansion.multiface_enabled &&
        desc->expansion.multiface_rom.ptr != NULL &&
        desc->expansion.multiface_rom.size == ZX_MULTIFACE_ROM_SIZE;
    if (sys->multiface_enabled) {
        memcpy(
            sys->multiface_rom,
            desc->expansion.multiface_rom.ptr,
            ZX_MULTIFACE_ROM_SIZE);
    }

    // initalize the hardware
    sys->border_color = 0;
    for (unsigned color = 0; color < 256; color++) {
        sys->ulaplus_colors[color] = _zx_ulaplus_decode_color((uint8_t)color);
    }
    _zx_ulaplus_reset(sys);
    _zx_amx_reset(sys);
    if (ZX_TYPE_128 == sys->type) {
        CHIPS_ASSERT(desc->roms.zx128_0.ptr && (desc->roms.zx128_0.size == 0x4000));
        CHIPS_ASSERT(desc->roms.zx128_1.ptr && (desc->roms.zx128_1.size == 0x4000));
        memcpy(sys->rom[0], desc->roms.zx128_0.ptr, 0x4000);
        memcpy(sys->rom[1], desc->roms.zx128_1.ptr, 0x4000);
        sys->display_ram_bank = 5;
        sys->frame_scan_lines = sys->pentagon ? 320 : 311;
        sys->top_border_scanlines = sys->pentagon ? 80 : 63;
        sys->scanline_period = sys->pentagon ? 224 : 228;
    }
    else if (ZX_TYPE_PLUS2A == sys->type || ZX_TYPE_PLUS3 == sys->type) {
        CHIPS_ASSERT(desc->roms.zxplus3_0.ptr && (desc->roms.zxplus3_0.size == 0x4000));
        CHIPS_ASSERT(desc->roms.zxplus3_1.ptr && (desc->roms.zxplus3_1.size == 0x4000));
        CHIPS_ASSERT(desc->roms.zxplus3_2.ptr && (desc->roms.zxplus3_2.size == 0x4000));
        CHIPS_ASSERT(desc->roms.zxplus3_3.ptr && (desc->roms.zxplus3_3.size == 0x4000));
        memcpy(sys->rom[0], desc->roms.zxplus3_0.ptr, 0x4000);
        memcpy(sys->rom[1], desc->roms.zxplus3_1.ptr, 0x4000);
        memcpy(sys->rom[2], desc->roms.zxplus3_2.ptr, 0x4000);
        memcpy(sys->rom[3], desc->roms.zxplus3_3.ptr, 0x4000);
        sys->display_ram_bank = 5;
        sys->frame_scan_lines = 311;
        sys->top_border_scanlines = 63;
        sys->scanline_period = 228;
    }
    else {
        CHIPS_ASSERT(desc->roms.zx48k.ptr && (desc->roms.zx48k.size == 0x4000));
        memcpy(sys->rom[0], desc->roms.zx48k.ptr, 0x4000);
        sys->display_ram_bank = 0;
        sys->frame_scan_lines = 312;
        sys->top_border_scanlines = 64;
        sys->scanline_period = 224;
    }
    sys->scanline_counter = sys->scanline_period;

    sys->pins = z80_init(&sys->cpu);

    const int audio_hz = _ZX_DEFAULT(desc->audio.sample_rate, 44100);
    beeper_init(&sys->beeper, &(beeper_desc_t){
        .tick_hz = (int)sys->freq_hz,
        .sound_hz = audio_hz,
        .base_volume = _ZX_DEFAULT(desc->audio.beeper_volume, 0.25f),
    });
    ay38910_init(&sys->ay, &(ay38910_desc_t){
        .type = AY38910_TYPE_8912,
        /* Built-in AYs run at half the CPU clock; the Fuller Box AY on a
           48K has its own measured 1.63819 MHz oscillator. */
        .tick_hz = (sys->type == ZX_TYPE_48K && sys->fuller_audio_enabled)
            ? 1638190 : (int)sys->freq_hz / 2,
        .sound_hz = audio_hz,
        .magnitude = _ZX_DEFAULT(desc->audio.ay_volume, 0.5f),
        .in_cb = (sys->type != ZX_TYPE_48K && !sys->pentagon) ? _zx_ay_io_in : NULL
    });
    _zx_init_memory_map(sys);
    _zx_interface1_reset(sys);
    _zx_init_keyboard_matrix(sys);
}

void zx_discard(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->valid = false;
}

void zx_reset(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->pins = z80_reset(&sys->cpu);
    beeper_reset(&sys->beeper);
    ay38910_reset(&sys->ay);
    sys->audio.sample_pos = 0;
    sys->memory_paging_disabled = false;
    sys->kbd_joymask = 0;
    sys->joy_joymask = 0;
    sys->frame_tstate = 0;
    sys->last_mem_config = 0;
    sys->last_plus3_mem_config = 0;
    sys->last_fe_out = 0;
    sys->asic_bus_latch = 0xFF;
    sys->specdrum_value = 0;
    sys->covox_value = 0x80;
    sys->uspeech_paged = false;
    sp0256_reset(&sys->speech);
    sys->speech_step_accum = 0;
    sys->speech_level_sum = 0.0f;
    sys->speech_level_count = 0;
    sys->speech_last_level = 0.0f;
    sys->beeper_dc = 0.0f;
    sys->ay_clock_accum = 0;
    sys->multiface_paged = false;
    sys->multiface_software_lockout = false;
    sys->multiface_nmi_ticks = 0;
    sys->plusd_paged = false;
    sys->disciple_paged = false;
    sys->disciple_swapped = false;
    sys->disciple_reset_delay = 64;
    sys->beta_paged = false;
    sys->didaktik_paged = false;
    sys->opus_paged = sys->opus_enabled;
    sys->contention_cycle_active = false;
    sys->contention_wait_remaining = 0;
    sys->scanline_counter = sys->scanline_period;
    sys->scanline_y = 0;
    sys->int_counter = 0;
    sys->blink_counter = 0;
    _zx_ulaplus_reset(sys);
    _zx_amx_reset(sys);
    if (sys->type == ZX_TYPE_48K) {
        sys->display_ram_bank = 0;
    }
    else {
        sys->display_ram_bank = 5;
    }
    if (sys->type == ZX_TYPE_PLUS3) {
        memset(&sys->plus3_fdc, 0, sizeof(sys->plus3_fdc));
    }
    _zx_init_memory_map(sys);
    _zx_interface1_reset(sys);
}

static uint8_t _zx_border_index(uint8_t mode, uint8_t color, bool ulaplus) {
    if ((mode & 7) == 6) {
        const uint8_t paper = (uint8_t)(7 - ((mode >> 3) & 7));
        return (uint8_t)((ulaplus ? 24 : 8) + paper);
    }
    return (uint8_t)((ulaplus ? 8 : 0) + color);
}

static void _zx_render_scanline(zx_t* sys, uint16_t y, bool live) {
    /* this is called by the timer callback for every PAL line, controlling
        the vidmem decoding and vblank interrupt

        detailed information about frame timings is here:
        for 48K:    http://rk.nvg.ntnu.no/sinclair/faq/tech_48.html#48K
        for 128K:   http://rk.nvg.ntnu.no/sinclair/faq/tech_128.html

        one PAL line takes 224 T-states on 48K, and 228 T-states on 128K
        one PAL frame is 312 lines on 48K, and 311 lines on 128K

        decode the next videomem line into the emulator framebuffer,
        the border area of a real Spectrum is bigger than the emulator
        (the emu has 32 pixels border on each side, the hardware has:

        63 or 64 lines top border
        56 border lines bottom border
        48 pixels on each side horizontal border
    */
    {
        uint8_t video_mode = sys->timex_video_mode & 7;
        const uint8_t* vidmem_bank = sys->ram[sys->display_ram_bank];
        const bool blink = 0 != (sys->blink_counter & 0x10);
        uint8_t line_palette[ZX_ULAPLUS_PALETTE_SIZE];
        uint8_t event_index = 0;
        const uint8_t event_count = live ? sys->ulaplus_line_event_count : 0;
        bool palette_enabled = live ? sys->ulaplus_line_enabled : sys->ulaplus_enabled;
        bool resolved_color_line = palette_enabled || (live && sys->line_left_ulaplus);
        bool hires;
        int display_width;
        int border_width;
        uint8_t border_color = live ? sys->line_border_color : sys->border_color;
        uint8_t border_mode = live ? sys->line_border_mode : sys->timex_video_mode;
        uint8_t border_standard = _zx_border_index(border_mode, border_color, false);
        uint8_t border_ulaplus = _zx_border_index(border_mode, border_color, true);
        uint8_t* dst = &sys->fb[y * ZX_FRAMEBUFFER_WIDTH];

        /* The SCLD mode bits decode combinationally: bit 0 selects the
           second display file, bit 1 the 8x1 hi-colour attributes from
           it, bit 2 the 512-wide hi-res fetch. Modes 3/4/5/7 are the
           reserved combinations of those bits and compose the same way
           (hi-res paper is black, not complementary, outside mode 6). */
        const bool hires_border = (video_mode & 4) != 0;
        hires = hires_border;
        if (live && !hires) {
            for (unsigned column = 0; column < 32; ++column) {
                if ((sys->line_bitmap_valid & (UINT32_C(1) << column)) &&
                    (sys->line_video_mode[column] & 4) != 0) {
                    hires = true;
                    break;
                }
            }
        }
        sys->hires_scanline[y] = hires;
        display_width = hires ? ZX_HIRES_DISPLAY_WIDTH : ZX_DISPLAY_WIDTH;
        border_width = hires ? 64 : 32;
        memcpy(line_palette, live ? sys->ulaplus_line_palette : sys->ulaplus_palette, sizeof(line_palette));
        for (uint8_t event = 0; event < event_count; event++) {
            if (sys->ulaplus_line_events[event].register_index == ZX_ULAPLUS_PALETTE_SIZE) {
                resolved_color_line = true;
                break;
            }
        }
        sys->ulaplus_scanline_enabled[y] = resolved_color_line;
        /* Without ULAplus on this line every pixel is its standard index, so
           the per-pixel palette event handling below can be skipped. */
        /* Pentagon paper begins 68 clocks into the current line. */
        const int paper_clock = sys->pentagon ? 68 : 0;
        const bool plain_line =
            !resolved_color_line && event_count == 0;

#define _ZX_APPLY_ULAPLUS_EVENTS(tstate_) do { \
            while ((event_index < event_count) && \
                   (sys->ulaplus_line_events[event_index].tstate <= paper_clock + (tstate_))) { \
                const uint8_t event_register = \
                    sys->ulaplus_line_events[event_index].register_index; \
                const uint8_t event_value = \
                    sys->ulaplus_line_events[event_index].value; \
                if (event_register < ZX_ULAPLUS_PALETTE_SIZE) { \
                    line_palette[event_register] = event_value; \
                } \
                else if (event_register == ZX_ULAPLUS_PALETTE_SIZE) { \
                    palette_enabled = (event_value & 1) != 0; \
                } \
                else { \
                    if (event_register == ZX_ULAPLUS_PALETTE_SIZE + 1) \
                        border_color = event_value; \
                    else \
                        border_mode = event_value; \
                    border_standard = _zx_border_index(border_mode, border_color, false); \
                    border_ulaplus = _zx_border_index(border_mode, border_color, true); \
                } \
                event_index++; \
            } \
        } while (0)

#define _ZX_RESOLVE_PIXEL(std_index_, ulaplus_index_) \
            (resolved_color_line \
                ? (palette_enabled \
                    ? line_palette[(ulaplus_index_) & 0x3F] \
                    : _zx_ulaplus_default_palette[(std_index_) & 0x0F]) \
                : (std_index_))

        if (live) {
            for (int x = 0; x < border_width; x++) {
                if (sys->pentagon) {
                    _ZX_APPLY_ULAPLUS_EVENTS((hires ? x >> 2 : x >> 1) - 16);
                    *dst++ = _ZX_RESOLVE_PIXEL(border_standard, border_ulaplus);
                    continue;
                }
                const uint16_t sample = sys->line_left_border[hires ? x >> 2 : x >> 1];
                *dst++ = (uint8_t)(resolved_color_line ? sample >> 8 : sample);
            }
        }
        if (plain_line && ((y < 32) || (y >= 224))) {
            memset(dst, border_standard, (size_t)(display_width - (live ? border_width : 0)));
        }
        else if ((y < 32) || (y >= 224)) {
            // upper/lower border
            for (int x = live ? border_width : 0; x < display_width; x++) {
                const uint16_t tstate = (uint16_t)(hires ? x >> 2 : x >> 1);
                /* The first sixteen t-states of the crop were emitted
                   at the end of the preceding hardware line. */
                const uint16_t line_clock = tstate >= 16 ? tstate - 16 : 0;
                _ZX_APPLY_ULAPLUS_EVENTS(line_clock);
                *dst++ = _ZX_RESOLVE_PIXEL(border_standard, border_ulaplus);
            }
        }
        else {
            /* The two Timex display files occupy the first and second 8 KB
               halves of the selected 16 KB Spectrum display bank. */
            const uint16_t yy = y - 32;
            const uint16_t y_offset = (uint16_t)(
                ((yy & 0xC0) << 5) | ((yy & 0x07) << 8) | ((yy & 0x38) << 2));

            // left border
            if (!live) {
                for (int x = 0; x < border_width; x++) {
                    *dst++ = _ZX_RESOLVE_PIXEL(border_standard, border_ulaplus);
                }
            }

            for (unsigned x = 0; x < 32; ++x) {
                const uint32_t mask = UINT32_C(1) << x;
                const bool latched = live && (sys->line_bitmap_valid & mask);
                const uint8_t mode_register = latched
                    ? sys->line_video_mode[x] : sys->timex_video_mode;
                const unsigned mode = mode_register & 7;
                const unsigned screen_base = (mode & 1) != 0 && (mode & 4) == 0 ? 0x2000 : 0;
                const unsigned bitmap_addr = screen_base + y_offset + x;
                const unsigned second_addr = (mode & 2) != 0 || (mode & 4) != 0
                    ? 0x2000u + y_offset + x
                    : screen_base + 0x1800u + (((yy & ~7u) << 2) | x);
                const uint8_t bitmap = latched ? sys->line_bitmap[x] : vidmem_bank[bitmap_addr];
                const uint8_t second = live && (sys->line_attributes_valid & mask)
                    ? sys->line_attributes[x] : vidmem_bank[second_addr];

                if ((mode & 4) != 0) {
                    const uint8_t ink = (mode_register >> 3) & 7;
                    const uint8_t paper = mode == 6 ? (uint8_t)(7 - ink) : 0;
                    const uint16_t pixels = (uint16_t)((bitmap << 8) | second);
                    for (unsigned pixel = 0; pixel < 16; ++pixel) {
                        _ZX_APPLY_ULAPLUS_EVENTS((uint16_t)(4 * x + (pixel >> 2)));
                        const uint8_t color = (pixels & (0x8000u >> pixel)) ? ink : paper;
                        *dst++ = _ZX_RESOLVE_PIXEL((uint8_t)(8 | color), (uint8_t)(24 + color));
                    }
                    continue;
                }

                const uint8_t bright = (second & 0x40) >> 3;
                const uint8_t ink = second & 7;
                const uint8_t paper = (second >> 3) & 7;
                const bool flash = (second & 0x80) != 0 && blink;
                const uint8_t std_fg = (flash ? paper : ink) | bright;
                const uint8_t std_bg = (flash ? ink : paper) | bright;
                const uint8_t clut = (uint8_t)((second >> 6) * 16);
                for (unsigned pixel = 0; pixel < 8; ++pixel) {
                    _ZX_APPLY_ULAPLUS_EVENTS((uint16_t)(4 * x + (pixel >> 1)));
                    const uint8_t color = (bitmap & (0x80u >> pixel))
                        ? _ZX_RESOLVE_PIXEL(std_fg, (uint8_t)(clut | ink))
                        : _ZX_RESOLVE_PIXEL(std_bg, (uint8_t)(clut | 8 | paper));
                    *dst++ = color;
                    if (hires) *dst++ = color;
                }
            }

            // right border
            if (plain_line) {
                memset(dst, border_standard, (size_t)border_width);
                dst += border_width;
            }
            else {
                for (int x = 0; x < border_width; x++) {
                    _ZX_APPLY_ULAPLUS_EVENTS(
                        (uint16_t)(128 + (hires ? (x >> 2) : (x >> 1))));
                    *dst++ = _ZX_RESOLVE_PIXEL(border_standard, border_ulaplus);
                }
            }
        }

#undef _ZX_RESOLVE_PIXEL
#undef _ZX_APPLY_ULAPLUS_EVENTS
    }
}

void zx_refresh_display(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    for (uint16_t y = 0; y < ZX_DISPLAY_HEIGHT; ++y) {
        _zx_render_scanline(sys, y, false);
    }
}

static bool _zx_decode_scanline(zx_t* sys) {
    const int y = sys->scanline_y - (sys->top_border_scanlines - 32);
    if (y >= 0 && y < ZX_DISPLAY_HEIGHT) {
        _zx_render_scanline(sys, (uint16_t)y, true);
    }
    _zx_ulaplus_begin_scanline(sys);
    if (++sys->scanline_y >= sys->frame_scan_lines) {
        // start new frame, request vblank interrupt
        sys->scanline_y = 0;
        sys->blink_counter++;
        return true;
    }
    else {
        return false;
    }
}

/* The Currah uSpeech ROM (2 KB) is toggled by any access to 0038h: the
   Spectrum's frame interrupt handler fetches there, so the uSpeech BIOS
   runs in place of the normal handler and toggles back out on its final
   fetch of 0038h. While paged, the BIOS replaces 0000h-07FFh only. */
static void _zx_uspeech_page(zx_t* sys) {
    if (!sys->uspeech_enabled) {
        return;
    }
    sys->uspeech_paged = true;
    /* The 2 KB ROM is mirrored at 0800h-0FFFh (only A11 decodes). */
    mem_map_rom(&sys->mem, 0, 0x0000, 0x0800, sys->uspeech_rom);
    mem_map_rom(&sys->mem, 0, 0x0800, 0x0800, sys->uspeech_rom);
}

static void _zx_uspeech_unpage(zx_t* sys) {
    sys->uspeech_paged = false;
    /* Rebuild through the common mapper so every other paged overlay
       (PlusD/Disciple/Beta/Didaktik/Multiface/IF1) is reapplied. */
    _zx_init_memory_map(sys);
}

static void _zx_uspeech_toggle(zx_t* sys) {
    if (!sys->uspeech_enabled) {
        return;
    }
    if (sys->uspeech_paged) {
        _zx_uspeech_unpage(sys);
    }
    else {
        _zx_uspeech_page(sys);
    }
}

static void _zx_multiface_page(zx_t* sys) {
    if (!sys->multiface_enabled) {
        return;
    }
    sys->multiface_paged = true;
    if (sys->multiface_16k_ram_mode) {
        /* Some compatible devices expose a full 16KB RAM window. */
        mem_map_ram(
            &sys->mem, 0, 0x0000, ZX_MULTIFACE_RAM_SIZE, sys->multiface_ram);
    }
    else {
        /* Original Multifaces overlay an 8KB ROM and 8KB writable workspace
           on top of the Spectrum's normal 0000h-3FFFh mapping. */
        mem_map_rom(
            &sys->mem, 0, 0x0000, ZX_MULTIFACE_ROM_SIZE, sys->multiface_rom);
        mem_map_ram(
            &sys->mem, 0, 0x2000, ZX_MULTIFACE_ROM_SIZE, sys->multiface_ram);
    }
}

// ZX128 memory mapping
static void _zx_update_memory_map_zx128(zx_t* sys, uint8_t data) {
    if (!sys->memory_paging_disabled) {
        sys->last_mem_config = data;
        // bit 3 defines the video scanout memory bank (5 or 7)
        sys->display_ram_bank = (data & (1<<3)) ? 7 : 5;
        // only last memory bank is mappable
        mem_map_ram(&sys->mem, 0, 0xC000, 0x4000, sys->ram[data & 0x7]);

        // ROM0 or ROM1
        if (data & (1<<4)) {
            // bit 4 set: ROM1
            mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[1]);
        }
        else {
            // bit 4 clear: ROM0
            mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[0]);
        }
    }
    if (data & (1<<5)) {
        /* bit 5 prevents further changes to memory pages
            until computer is reset, this is used when switching
            to the 48k ROM
        */
        sys->memory_paging_disabled = true;
    }
    _zx_reapply_paged_overlays(sys);
}

/* Applies the +3's normal four-ROM layout or one of its four all-RAM maps
   from the values last written to ports 7FFD and 1FFD. */
static void _zx_update_memory_map_plus3(zx_t* sys) {
    static const uint8_t all_ram_banks[4][4] = {
        { 0, 1, 2, 3 },
        { 4, 5, 6, 7 },
        { 4, 5, 6, 3 },
        { 4, 7, 6, 3 },
    };

    if (sys->last_plus3_mem_config & 1) {
        const uint8_t config = (sys->last_plus3_mem_config >> 1) & 3;
        for (uint8_t slot = 0; slot < 4; ++slot) {
            mem_map_ram(
                &sys->mem,
                0,
                (uint16_t)(slot * 0x4000),
                0x4000,
                sys->ram[all_ram_banks[config][slot]]);
        }
    }
    else {
        const uint8_t rom_index =
            (uint8_t)(((sys->last_plus3_mem_config & (1<<2)) >> 1) |
                      ((sys->last_mem_config & (1<<4)) >> 4));
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[rom_index]);
        mem_map_ram(&sys->mem, 0, 0x4000, 0x4000, sys->ram[5]);
        mem_map_ram(&sys->mem, 0, 0x8000, 0x4000, sys->ram[2]);
        mem_map_ram(
            &sys->mem,
            0,
            0xC000,
            0x4000,
            sys->ram[sys->last_mem_config & 0x7]);
    }
    _zx_reapply_paged_overlays(sys);
}

static void _zx_multiface_unpage(zx_t* sys) {
    if (!sys->multiface_enabled) {
        return;
    }
    sys->multiface_paged = false;
    if (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) {
        _zx_update_memory_map_plus3(sys);
    }
    else if (sys->type == ZX_TYPE_128) {
        const uint8_t rom_index = (sys->last_mem_config >> 4) & 1;
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[rom_index]);
    }
    else {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[0]);
    }
    _zx_reapply_paged_overlays(sys);
}

static void _zx_write_memory_control_plus3(zx_t* sys, uint16_t addr, uint8_t data) {
    /* Centronics strobe (1FFD bit 4) works even while paging is locked:
       the printer driver runs with the lock set. Fire on the rising edge. */
    if ((addr & 0xF002) == 0x1000) {
        const bool strobe = (data & 0x10) != 0;
        if (strobe && !sys->printer_strobe && sys->printer_write != NULL) {
            sys->printer_write(sys->printer_user_data, sys->printer_data_byte);
        }
        sys->printer_strobe = strobe;
    }
    if (sys->memory_paging_disabled) {
        return;
    }

    if ((addr & 0xF002) == 0x1000) {
        sys->last_plus3_mem_config = data;
        _zx_update_memory_map_plus3(sys);
    }
    else if ((addr & 0xC002) == 0x4000) {
        sys->last_mem_config = data;
        sys->display_ram_bank = (data & (1<<3)) ? 7 : 5;
        _zx_update_memory_map_plus3(sys);
        if (data & (1<<5)) {
            sys->memory_paging_disabled = true;
        }
    }
}

enum {
    _ZX_PLUS3_FDC_TRANSFER_NONE,
    _ZX_PLUS3_FDC_TRANSFER_READ,
    _ZX_PLUS3_FDC_TRANSFER_WRITE
};

static bool _zx_plus3_disk_ready(const zx_t* sys, uint8_t drive) {
    return sys->disk_ready != 0 && sys->disk_ready(sys->disk_user_data, drive);
}

static bool _zx_plus3_fdc_data_ready(const zx_t* sys) {
    return (int32_t)(sys->tick_count - sys->plus3_fdc.data_ready_tick) >= 0;
}

static uint32_t _zx_plus3_fdc_byte_ticks(const zx_t* sys) {
    const uint32_t ticks = (uint32_t)(sys->freq_hz / 31250);
    return ticks != 0 ? ticks : 1;
}

/* Reports the uPD765 phase through RQM, DIO, non-DMA, and busy bits. */
static uint8_t _zx_plus3_fdc_status(const zx_t* sys) {
    if (sys->plus3_fdc.result_index < sys->plus3_fdc.result_count) {
        return 0xD0; /* RQM | DIO | controller busy */
    }
    if (sys->plus3_fdc.transfer_mode == _ZX_PLUS3_FDC_TRANSFER_READ) {
        return (uint8_t)(_zx_plus3_fdc_data_ready(sys) ? 0xF0 : 0x70);
    }
    if (sys->plus3_fdc.transfer_mode == _ZX_PLUS3_FDC_TRANSFER_WRITE) {
        return (uint8_t)(_zx_plus3_fdc_data_ready(sys) ? 0xB0 : 0x30);
    }
    if (sys->plus3_fdc.param_count < sys->plus3_fdc.param_expected) {
        return 0x90; /* RQM | controller busy */
    }
    return 0x80; /* ready to accept a command */
}

static void _zx_plus3_fdc_set_results(
    zx_t* sys,
    const uint8_t* results,
    uint8_t count)
{
    CHIPS_ASSERT(count <= sizeof(sys->plus3_fdc.results));
    memcpy(sys->plus3_fdc.results, results, count);
    sys->plus3_fdc.result_count = count;
    sys->plus3_fdc.result_index = 0;
    sys->plus3_fdc.param_count = 0;
    sys->plus3_fdc.param_expected = 0;
    sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_NONE;
    sys->plus3_fdc.transfer_pos = 0;
    sys->plus3_fdc.transfer_size = 0;
}

/*
    Enumerate a track in descriptor order.  dsk_get_sector_id() returns false
    at the index hole, allowing the controller to keep Read ID and data
    commands on one shared rotational position.
*/
static uint8_t _zx_plus3_fdc_sector_count(
    zx_t* sys,
    uint8_t drive,
    uint8_t cylinder,
    uint8_t head)
{
    uint8_t count = 0;
    if (sys->disk_sector_id == 0) {
        return 0;
    }
    while (count != 0xFF &&
           sys->disk_sector_id(
               sys->disk_user_data, drive, cylinder, head, count,
               0, 0, 0, 0, 0, 0)) {
        count++;
    }
    return count;
}

static bool _zx_plus3_fdc_next_id(
    zx_t* sys,
    uint8_t drive,
    uint8_t cylinder,
    uint8_t head,
    uint8_t* c,
    uint8_t* h,
    uint8_t* r,
    uint8_t* n,
    uint8_t* st1,
    uint8_t* st2)
{
    const uint8_t count =
        _zx_plus3_fdc_sector_count(sys, drive, cylinder, head);
    if (count == 0) {
        return false;
    }
    uint8_t index = sys->plus3_fdc.id_index[drive][head];
    if (index >= count) {
        index = 0;
    }
    if (!sys->disk_sector_id(
            sys->disk_user_data, drive, cylinder, head, index,
            c, h, r, n, st1, st2)) {
        return false;
    }
    sys->plus3_fdc.id_index[drive][head] =
        (uint8_t)((index + 1) < count ? index + 1 : 0);
    return true;
}

/* Physical head selected by the HD bit of the current command. */
static uint8_t _zx_plus3_fdc_head(const zx_t* sys) {
    return (uint8_t)((sys->plus3_fdc.params[0] >> 2) & 1);
}

/*
    Search the physical track from the current rotational position for an ID
    field matching the command's full C/H/R/N, as a real uPD765 does.
*/
static bool _zx_plus3_fdc_find_sector(
    zx_t* sys,
    uint8_t drive,
    uint8_t cylinder,
    uint8_t head)
{
    const uint8_t count =
        _zx_plus3_fdc_sector_count(sys, drive, cylinder, head);
    if (count == 0) {
        return false;
    }
    uint8_t start = sys->plus3_fdc.id_index[drive][head];
    if (start >= count) {
        start = 0;
    }
    for (uint8_t offset = 0; offset < count; offset++) {
        const uint8_t index = (uint8_t)((start + offset) % count);
        uint8_t id_c = 0;
        uint8_t id_h = 0;
        uint8_t id_r = 0;
        uint8_t id_n = 0;
        if (sys->disk_sector_id(
                sys->disk_user_data, drive, cylinder, head, index,
                &id_c, &id_h, &id_r, &id_n, 0, 0) &&
            id_c == sys->plus3_fdc.transfer_c &&
            id_h == sys->plus3_fdc.transfer_h &&
            id_r == sys->plus3_fdc.transfer_r &&
            id_n == sys->plus3_fdc.transfer_n) {
            sys->plus3_fdc.id_index[drive][head] =
                (uint8_t)((index + 1) < count ? index + 1 : 0);
            return true;
        }
    }
    return false;
}

static void _zx_plus3_fdc_finish_data(zx_t* sys, uint8_t st0, uint8_t st1, uint8_t st2) {
    uint8_t results[7] = {0};
    results[0] = st0;
    results[1] = st1;
    results[2] = st2;
    results[3] = sys->plus3_fdc.transfer_c;
    results[4] = sys->plus3_fdc.transfer_h;
    results[5] = sys->plus3_fdc.transfer_r;
    results[6] = sys->plus3_fdc.transfer_n;
    _zx_plus3_fdc_set_results(sys, results, 7);
}

static bool _zx_plus3_fdc_load_read_sector(zx_t* sys) {
    uint32_t data_size = 0;
    uint8_t st1 = 0;
    uint8_t st2 = 0;
    const uint8_t drive = sys->plus3_fdc.last_drive;
    const uint8_t head = _zx_plus3_fdc_head(sys);
    const uint8_t cylinder = sys->plus3_fdc.cylinder[drive];
    const uint8_t head_drive = (uint8_t)(drive | (head << 2));

    if (!_zx_plus3_disk_ready(sys, drive)) {
        _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x48 | head_drive), 0, 0);
        return false;
    }
    if (sys->disk_read_sector == 0 ||
        !_zx_plus3_fdc_find_sector(sys, drive, cylinder, head) ||
        !sys->disk_read_sector(
            sys->disk_user_data,
            drive,
            cylinder,
            head,
            sys->plus3_fdc.transfer_r,
            sys->plus3_fdc.transfer_n,
            sys->plus3_fdc.transfer,
            sizeof(sys->plus3_fdc.transfer),
            &data_size,
            &st1,
            &st2) ||
        data_size == 0 ||
        data_size > sizeof(sys->plus3_fdc.transfer)) {
        _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x04, 0);
        return false;
    }

    const bool sector_deleted = (st2 & 0x40) != 0;
    const bool wants_deleted = (sys->plus3_fdc.command & 0x1F) == 0x0C;
    if (sector_deleted == wants_deleted) {
        /* A matching data-address mark is not an error for this command. */
        st2 &= (uint8_t)~0x40;
    }
    else {
        /* Control Mark: Read Data and Read Deleted Data saw the other mark. */
        st2 |= 0x40;
    }

    /*
        A bad data CRC can be the on-disk representation of weak bits.  EDSK
        has no weak-bit encoding for a normal-sized sector, so vary repeated
        reads in the same deterministic pattern used by established +3
        emulators.  Speedlock loaders depend on the read not being identical.
    */
    if ((st1 & 0x20) != 0 && (st2 & 0x20) != 0) {
        if (sys->plus3_fdc.last_bad_c == sys->plus3_fdc.transfer_c &&
            sys->plus3_fdc.last_bad_h == sys->plus3_fdc.transfer_h &&
            sys->plus3_fdc.last_bad_r == sys->plus3_fdc.transfer_r &&
            sys->plus3_fdc.last_bad_n == sys->plus3_fdc.transfer_n) {
            if (sys->plus3_fdc.bad_sector_repeats != 0xFF) {
                sys->plus3_fdc.bad_sector_repeats++;
            }
        }
        else {
            sys->plus3_fdc.last_bad_c = sys->plus3_fdc.transfer_c;
            sys->plus3_fdc.last_bad_h = sys->plus3_fdc.transfer_h;
            sys->plus3_fdc.last_bad_r = sys->plus3_fdc.transfer_r;
            sys->plus3_fdc.last_bad_n = sys->plus3_fdc.transfer_n;
            sys->plus3_fdc.bad_sector_repeats = 0;
        }
        if (sys->plus3_fdc.bad_sector_repeats != 0) {
            for (uint32_t offset = 28; offset < data_size; offset += 29) {
                sys->plus3_fdc.transfer[offset] ^= (uint8_t)(offset + 1);
            }
        }
    }

    sys->plus3_fdc.transfer_st1 = st1;
    sys->plus3_fdc.transfer_st2 = st2;
    sys->plus3_fdc.transfer_size = data_size;
    sys->plus3_fdc.transfer_pos = 0;
    sys->plus3_fdc.data_ready_tick =
        sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
    sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_READ;
    return true;
}

static void _zx_plus3_fdc_complete_sector(zx_t* sys, bool writing) {
    const uint8_t drive = sys->plus3_fdc.last_drive;
    const uint8_t head = _zx_plus3_fdc_head(sys);
    const uint8_t cylinder = sys->plus3_fdc.cylinder[drive];
    const uint8_t head_drive = (uint8_t)(drive | (head << 2));

    if (writing) {
        /* Bit 7 of the drive argument requests a deleted data mark. */
        const uint8_t deleted =
            (uint8_t)((sys->plus3_fdc.command & 0x1F) == 0x09 ? 0x80 : 0);
        uint32_t size = sys->plus3_fdc.transfer_size;
        if (sys->disk_write_sector == 0) {
            _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x08, 0); /* ST1 write-protect */

            return;
        }
        if (sys->plus3_fdc.transfer_n == 0 && size < 128) {
            /* N=0 with a short DTL writes the rest of the sector as zeros. */
            memset(sys->plus3_fdc.transfer + size, 0, 128 - size);
            size = 128;
        }
        if (!_zx_plus3_fdc_find_sector(sys, drive, cylinder, head) ||
            !sys->disk_write_sector(
                sys->disk_user_data,
                (uint8_t)(drive | deleted),
                cylinder,
                head,
                sys->plus3_fdc.transfer_r,
                sys->plus3_fdc.transfer_n,
                sys->plus3_fdc.transfer,
                size)) {
            _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x04, 0);
            return;
        }
    }

    /*
        CRC, missing-address-mark, and control-mark conditions terminate after
        the affected sector has been transferred.  Continuing silently into
        the next sector loses the protection status Batman deliberately uses.
    */
    if ((sys->plus3_fdc.transfer_st1 | sys->plus3_fdc.transfer_st2) != 0) {
        _zx_plus3_fdc_finish_data(
            sys,
            (uint8_t)(0x40 | head_drive),
            sys->plus3_fdc.transfer_st1,
            sys->plus3_fdc.transfer_st2);
        return;
    }

    if (sys->plus3_fdc.transfer_r < sys->plus3_fdc.transfer_eot) {
        sys->plus3_fdc.transfer_r++;
        if (writing) {
            sys->plus3_fdc.transfer_pos = 0;
            sys->plus3_fdc.data_ready_tick =
                sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
            sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_WRITE;
        }
        else {
            _zx_plus3_fdc_load_read_sector(sys);
        }
        return;
    }

    if ((sys->plus3_fdc.command & 0x80) != 0 && head == 0) {
        /* Multi-track continues on side 1 from its first sector
           (not necessarily sector 1 on skewed/non-consecutive tracks). */
        uint8_t first_r = 1;
        if (sys->disk_sector_id != 0) {
            uint8_t id_r = 0;
            if (sys->disk_sector_id(sys->disk_user_data, drive, cylinder, 1, 0,
                    0, 0, &id_r, 0, 0, 0)) {
                first_r = id_r;
            }
        }
        sys->plus3_fdc.params[0] |= 0x04;
        sys->plus3_fdc.transfer_h = 1;
        sys->plus3_fdc.transfer_r = first_r;
        if (writing) {
            sys->plus3_fdc.transfer_pos = 0;
            sys->plus3_fdc.data_ready_tick =
                sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
            sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_WRITE;
        }
        else {
            _zx_plus3_fdc_load_read_sector(sys);
        }
        return;
    }

    /*
        Reaching EOT without a terminal-count input ends a non-DMA +3
        transfer with End Of Cylinder, as on a real uPD765.
    */
    _zx_plus3_fdc_finish_data(
        sys, (uint8_t)(0x40 | head_drive), 0x80, 0);
}

static uint32_t _zx_plus3_fdc_requested_size(const zx_t* sys) {
    const uint8_t n = sys->plus3_fdc.params[4];
    if (n == 0 && sys->plus3_fdc.params[7] != 0) {
        return sys->plus3_fdc.params[7];
    }
    if (n > 6) {
        return 0;
    }
    return 128u << n;
}

static void _zx_plus3_fdc_begin_data(zx_t* sys, bool writing) {
    const uint8_t drive = sys->plus3_fdc.params[0] & 3;
    const uint8_t head_drive = sys->plus3_fdc.params[0] & 7;
    sys->plus3_fdc.last_drive = drive;
    sys->plus3_fdc.transfer_c = sys->plus3_fdc.params[1];
    sys->plus3_fdc.transfer_h = sys->plus3_fdc.params[2];
    sys->plus3_fdc.transfer_r = sys->plus3_fdc.params[3];
    sys->plus3_fdc.transfer_n = sys->plus3_fdc.params[4];
    sys->plus3_fdc.transfer_eot = sys->plus3_fdc.params[5];
    sys->plus3_fdc.transfer_st1 = 0;
    sys->plus3_fdc.transfer_st2 = 0;

    if (!_zx_plus3_disk_ready(sys, drive)) {
        _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x48 | head_drive), 0, 0);
        return;
    }
    if (writing) {
        const uint32_t size = _zx_plus3_fdc_requested_size(sys);
        /* A NULL, zero-length write asks whether the disk is writable. */
        if (sys->disk_write_sector == 0 ||
            !sys->disk_write_sector(
                sys->disk_user_data, drive, 0, 0, 0, 0, 0, 0)) {
            _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x08, 0); /* ST1 write-protect */

            return;
        }
        if (size == 0 || size > sizeof(sys->plus3_fdc.transfer)) {
            _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x04, 0);
            return;
        }
        sys->plus3_fdc.transfer_size = size;
        sys->plus3_fdc.transfer_pos = 0;
        sys->plus3_fdc.data_ready_tick =
            sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
        sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_WRITE;
    }
    else {
        _zx_plus3_fdc_load_read_sector(sys);
    }
}

static void _zx_plus3_fdc_execute(zx_t* sys) {
    const uint8_t operation = sys->plus3_fdc.command & 0x1F;
    const uint8_t drive = sys->plus3_fdc.param_count > 0
        ? sys->plus3_fdc.params[0] & 3
        : sys->plus3_fdc.last_drive;
    const uint8_t head_drive = sys->plus3_fdc.param_count > 0
        ? sys->plus3_fdc.params[0] & 7
        : drive;
    uint8_t results[7] = {0};

    sys->plus3_fdc.last_drive = drive;
    switch (operation) {
        case 0x03: /* Specify */
            sys->plus3_fdc.param_count = 0;
            sys->plus3_fdc.param_expected = 0;
            break;
        case 0x04: { /* Sense Drive Status */
            const bool ready = _zx_plus3_disk_ready(sys, drive);
            const bool write_protected = ready &&
                (sys->disk_write_sector == 0 ||
                 !sys->disk_write_sector(
                     sys->disk_user_data, drive, 0, 0, 0, 0, 0, 0));
            bool double_sided = false;
            if (ready && sys->disk_sector_id != 0) {
                double_sided = sys->disk_sector_id(
                    sys->disk_user_data,
                    drive,
                    sys->plus3_fdc.cylinder[drive],
                    1,
                    0,
                    0, 0, 0, 0, 0, 0);
            }
            results[0] = (uint8_t)(
                head_drive |
                (sys->plus3_fdc.cylinder[drive] == 0 ? 0x10 : 0) |
                (ready ? 0x20 : 0) |
                (write_protected ? 0x40 : 0) |
                (double_sided ? 0x08 : 0));
            _zx_plus3_fdc_set_results(sys, results, 1);
            break;
        }
        case 0x07: /* Recalibrate */
            sys->plus3_fdc.cylinder[drive] = 0;
            sys->plus3_fdc.interrupt_pending = true;
            sys->plus3_fdc.param_count = 0;
            sys->plus3_fdc.param_expected = 0;
            break;
        case 0x08: /* Sense Interrupt Status */
            if (sys->plus3_fdc.interrupt_pending) {
                results[0] = (uint8_t)(
                    (_zx_plus3_disk_ready(sys, sys->plus3_fdc.last_drive) ? 0x20 : 0x48) |
                    sys->plus3_fdc.last_drive);
                results[1] = sys->plus3_fdc.cylinder[sys->plus3_fdc.last_drive];
                sys->plus3_fdc.interrupt_pending = false;
                _zx_plus3_fdc_set_results(sys, results, 2);
            }
            else {
                results[0] = 0x80;
                _zx_plus3_fdc_set_results(sys, results, 1);
            }
            break;
        case 0x0F: /* Seek */
            sys->plus3_fdc.cylinder[drive] = sys->plus3_fdc.params[1];
            sys->plus3_fdc.interrupt_pending = true;
            sys->plus3_fdc.param_count = 0;
            sys->plus3_fdc.param_expected = 0;
            break;
        case 0x02: /* Read Track */
        case 0x06: /* Read Data */
        case 0x0C: /* Read Deleted Data */
            _zx_plus3_fdc_begin_data(sys, false);
            break;
        case 0x05: /* Write Data */
        case 0x09: /* Write Deleted Data */
            _zx_plus3_fdc_begin_data(sys, true);
            break;
        case 0x0A: { /* Read ID */
            uint8_t c = sys->plus3_fdc.cylinder[drive];
            uint8_t h = (head_drive >> 2) & 1;
            uint8_t r = 0;
            uint8_t n = 0;
            uint8_t st1 = 0;
            uint8_t st2 = 0;
            if (!_zx_plus3_disk_ready(sys, drive)) {
                sys->plus3_fdc.transfer_c = c;
                sys->plus3_fdc.transfer_h = h;
                sys->plus3_fdc.transfer_r = 0;
                sys->plus3_fdc.transfer_n = 0;
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x48 | head_drive), 0, 0);
            }
            else if (!_zx_plus3_fdc_next_id(
                         sys, drive, c, h,
                         &c, &h, &r, &n, &st1, &st2)) {
                sys->plus3_fdc.transfer_c = c;
                sys->plus3_fdc.transfer_h = h;
                sys->plus3_fdc.transfer_r = r;
                sys->plus3_fdc.transfer_n = n;
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x04, 0);
            }
            else {
                /*
                    Read ID examines the ID field only.  EDSK stores data-field
                    CRC and deleted-mark information beside the descriptor;
                    neither belongs in a successful Read ID result.
                */
                if ((st2 & 0x20) != 0) {
                    st1 &= (uint8_t)~0x20;
                }
                st2 &= (uint8_t)~0x60;
                sys->plus3_fdc.transfer_c = c;
                sys->plus3_fdc.transfer_h = h;
                sys->plus3_fdc.transfer_r = r;
                sys->plus3_fdc.transfer_n = n;
                _zx_plus3_fdc_finish_data(
                    sys,
                    (uint8_t)(((st1 | st2) != 0 ? 0x40 : 0) | head_drive),
                    st1,
                    st2);
            }
            break;
        }
        case 0x0D: /* Format Track */
            sys->plus3_fdc.transfer_c = sys->plus3_fdc.cylinder[drive];
            sys->plus3_fdc.transfer_h = (head_drive >> 2) & 1;
            sys->plus3_fdc.transfer_r = 0;
            sys->plus3_fdc.transfer_n = sys->plus3_fdc.params[1];
            if (!_zx_plus3_disk_ready(sys, drive)) {
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x48 | head_drive), 0, 0);
            }
            else if (sys->disk_format_track == NULL || sys->disk_write_sector == NULL ||
                     !sys->disk_write_sector(sys->disk_user_data, drive, 0, 0, 0, 0, 0, 0)) {
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x08, 0); /* ST1 write-protect */

            }
            else if (sys->plus3_fdc.params[2] == 0) {
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x40 | head_drive), 0x04, 0);
            }
            else {
                sys->plus3_fdc.transfer_size = 4u * sys->plus3_fdc.params[2];
                sys->plus3_fdc.transfer_st1 = 0;
                sys->plus3_fdc.transfer_pos = 0;
                sys->plus3_fdc.data_ready_tick = sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
                sys->plus3_fdc.transfer_mode = _ZX_PLUS3_FDC_TRANSFER_WRITE;
            }
            break;
        case 0x11: /* Scan Equal */
        case 0x19: /* Scan Low Or Equal */
        case 0x1D: /* Scan High Or Equal */
        {
            /* The 765 scans the track's ID fields comparing the R byte
               against the parameter (equal / low-or-equal / high-or-equal). */
            const uint8_t want = sys->plus3_fdc.params[3];
            const uint8_t count = _zx_plus3_fdc_sector_count(
                sys, drive, sys->plus3_fdc.params[1], sys->plus3_fdc.params[2]);
            bool found = false;
            sys->plus3_fdc.transfer_c = sys->plus3_fdc.params[1];
            sys->plus3_fdc.transfer_h = sys->plus3_fdc.params[2];
            sys->plus3_fdc.transfer_r = want;
            sys->plus3_fdc.transfer_n = sys->plus3_fdc.params[4];
            if (!_zx_plus3_disk_ready(sys, drive)) {
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(0x48 | head_drive), 0, 0);
                break;
            }
            for (uint8_t index = 0; index < count && !found; ++index) {
                uint8_t id_c = 0, id_h = 0, id_r = 0, id_n = 0;
                if (sys->disk_sector_id == 0 ||
                    !sys->disk_sector_id(sys->disk_user_data, drive,
                        sys->plus3_fdc.params[1], sys->plus3_fdc.params[2], index,
                        &id_c, &id_h, &id_r, &id_n, 0, 0)) {
                    continue;
                }
                const bool match = operation == 0x11 ? id_r == want :
                    operation == 0x19 ? id_r <= want : id_r >= want;
                if (match) {
                    sys->plus3_fdc.transfer_c = id_c;
                    sys->plus3_fdc.transfer_h = id_h;
                    sys->plus3_fdc.transfer_r = id_r;
                    sys->plus3_fdc.transfer_n = id_n;
                    found = true;
                }
            }
            _zx_plus3_fdc_finish_data(sys,
                (uint8_t)(head_drive | (found ? 0 : 0x40)),
                (uint8_t)(found ? 0 : 0x04), 0);
            break;
        }
        default: /* Invalid command */
            results[0] = 0x80;
            _zx_plus3_fdc_set_results(sys, results, 1);
            break;
    }
}

static uint8_t _zx_plus3_fdc_parameter_count(uint8_t command) {
    switch (command & 0x1F) {
        case 0x03: return 2;
        case 0x04:
        case 0x07:
        case 0x0A: return 1;
        case 0x08: return 0;
        case 0x0D: return 5;
        case 0x0F: return 2;
        case 0x02:
        case 0x05:
        case 0x06:
        case 0x09:
        case 0x0C:
        case 0x11:
        case 0x19:
        case 0x1D: return 8;
        default: return 0;
    }
}

static void _zx_plus3_fdc_write(zx_t* sys, uint8_t data) {
    if (sys->plus3_fdc.result_index < sys->plus3_fdc.result_count) {
        return;
    }
    if (sys->plus3_fdc.transfer_mode == _ZX_PLUS3_FDC_TRANSFER_WRITE) {
        if (!_zx_plus3_fdc_data_ready(sys)) {
            /* ST1 overrun bit (0x10): byte arrived with no consumer. */
            sys->plus3_fdc.transfer_st1 |= 0x10;
            return;
        }
        sys->plus3_fdc.transfer[sys->plus3_fdc.transfer_pos++] = data;
        sys->plus3_fdc.data_ready_tick =
            sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
        if (sys->plus3_fdc.transfer_pos == sys->plus3_fdc.transfer_size) {
            if ((sys->plus3_fdc.command & 0x1F) == 0x0D) {
                const uint8_t drive = sys->plus3_fdc.params[0] & 3;
                const uint8_t head_drive = sys->plus3_fdc.params[0] & 7;
                const uint8_t count = sys->plus3_fdc.params[2];
                const uint8_t *last = sys->plus3_fdc.transfer + 4u * (count - 1u);
                const bool ok = sys->disk_format_track(sys->disk_user_data, drive,
                    sys->plus3_fdc.transfer_c, sys->plus3_fdc.transfer_h,
                    sys->plus3_fdc.transfer, count, sys->plus3_fdc.params[4]);
                sys->plus3_fdc.transfer_c = last[0];
                sys->plus3_fdc.transfer_h = last[1];
                sys->plus3_fdc.transfer_r = last[2];
                sys->plus3_fdc.transfer_n = last[3];
                _zx_plus3_fdc_finish_data(sys, (uint8_t)(head_drive | (ok ? 0 : 0x40)),
                                         (uint8_t)((ok ? 0 : 0x04) | sys->plus3_fdc.transfer_st1), 0);
            }
            else {
                _zx_plus3_fdc_complete_sector(sys, true);
            }
        }
        return;
    }
    if (sys->plus3_fdc.param_count < sys->plus3_fdc.param_expected) {
        sys->plus3_fdc.params[sys->plus3_fdc.param_count++] = data;
        if (sys->plus3_fdc.param_count == sys->plus3_fdc.param_expected) {
            _zx_plus3_fdc_execute(sys);
        }
        return;
    }

    sys->plus3_fdc.command = data;
    sys->plus3_fdc.param_count = 0;
    sys->plus3_fdc.param_expected = _zx_plus3_fdc_parameter_count(data);
    if (sys->plus3_fdc.param_expected == 0) {
        _zx_plus3_fdc_execute(sys);
    }
}

static uint8_t _zx_plus3_fdc_read(zx_t* sys) {
    uint8_t data = 0xFF;
    if (sys->plus3_fdc.transfer_mode == _ZX_PLUS3_FDC_TRANSFER_READ &&
        sys->plus3_fdc.transfer_pos < sys->plus3_fdc.transfer_size) {
        if (!_zx_plus3_fdc_data_ready(sys)) {
            /* ST1 overrun bit (0x10): host read with no byte ready. */
            sys->plus3_fdc.transfer_st1 |= 0x10;
            return data;
        }
        data = sys->plus3_fdc.transfer[sys->plus3_fdc.transfer_pos++];
        sys->plus3_fdc.data_ready_tick =
            sys->tick_count + _zx_plus3_fdc_byte_ticks(sys);
        if (sys->plus3_fdc.transfer_pos == sys->plus3_fdc.transfer_size) {
            _zx_plus3_fdc_complete_sector(sys, false);
        }
    }
    else if (sys->plus3_fdc.result_index < sys->plus3_fdc.result_count) {
        data = sys->plus3_fdc.results[sys->plus3_fdc.result_index++];
        if (sys->plus3_fdc.result_index == sys->plus3_fdc.result_count) {
            sys->plus3_fdc.result_index = 0;
            sys->plus3_fdc.result_count = 0;
        }
    }
    return data;
}

static bool _zx_microdrive_ready(const zx_t* sys, uint8_t drive) {
    return sys->microdrive_ready != NULL &&
        sys->microdrive_ready(sys->microdrive_user_data, drive);
}

static bool _zx_microdrive_write_protected(const zx_t* sys, uint8_t drive) {
    return sys->microdrive_write_protected == NULL ||
        sys->microdrive_write_protected(sys->microdrive_user_data, drive);
}

static uint32_t _zx_microdrive_length(const zx_t* sys, uint8_t drive) {
    return sys->microdrive_length != NULL
        ? sys->microdrive_length(sys->microdrive_user_data, drive)
        : 0;
}

static void _zx_microdrive_increment_head(zx_t* sys, uint8_t drive) {
    const uint32_t length = _zx_microdrive_length(sys, drive);
    if (length == 0) {
        sys->microdrive[drive].head_pos = 0;
        return;
    }
    if (++sys->microdrive[drive].head_pos >= length) {
        sys->microdrive[drive].head_pos = 0;
    }
}

/* The Interface 1 ULA exposes only the 15-byte sector header or the following
   528-byte record at each transfer. Moving between its ports re-arms the
   byte counter and advances across the physical inter-record gap. */
enum { _ZX_RAW_MDR_TICKS_PER_BYTE = 168, _ZX_MDR_SECTORED = 0xFF };

static uint8_t _zx_microdrive_raw_flags(const zx_t* sys, uint8_t drive) {
    return sys->microdrive_raw_flags != NULL ?
        sys->microdrive_raw_flags(sys->microdrive_user_data, drive, sys->microdrive[drive].head_pos) :
        _ZX_MDR_SECTORED;
}

static void _zx_microdrive_rotate_raw(zx_t* sys) {
    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        if (!sys->microdrive[drive].motor_on) continue;
        const uint8_t flags = _zx_microdrive_raw_flags(sys, drive);
        if (flags == _ZX_MDR_SECTORED) continue;
        if ((sys->interface1_control & 0x0C) == 0x08 && sys->microdrive_raw_write != NULL) {
            sys->microdrive_raw_write(sys->microdrive_user_data, drive,
                                      sys->microdrive[drive].head_pos, 0, false);
        }
        if ((flags & 3) != 1) {
            sys->microdrive[drive].gap = 1;
            sys->microdrive[drive].sync = 0;
            sys->microdrive[drive].transferred = 0;
            sys->microdrive[drive].last = 0xFF;
        }
        else {
            const uint8_t byte = sys->microdrive_read != NULL ?
                sys->microdrive_read(sys->microdrive_user_data, drive, sys->microdrive[drive].head_pos) : 0xFF;
            sys->microdrive[drive].last = byte;
            sys->microdrive[drive].gap = 0;
            if (!sys->microdrive[drive].sync) {
                if (byte == 0 && sys->microdrive[drive].transferred < 3)
                    ++sys->microdrive[drive].transferred;
                else if (byte == 0xFF && sys->microdrive[drive].transferred >= 3)
                    sys->microdrive[drive].sync = 1;
                else if (byte != 0)
                    sys->microdrive[drive].transferred = 0;
            }
        }
        _zx_microdrive_increment_head(sys, drive);
    }
}

static void _zx_microdrives_restart(zx_t* sys) {
    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        const uint32_t length = _zx_microdrive_length(sys, drive);
        if (_zx_microdrive_raw_flags(sys, drive) != _ZX_MDR_SECTORED) continue;
        if (length == 0) {
            sys->microdrive[drive].head_pos = 0;
            sys->microdrive[drive].max_bytes = 15;
        }
        else {
            while ((sys->microdrive[drive].head_pos % 543u) != 0 &&
                   (sys->microdrive[drive].head_pos % 543u) != 15u) {
                _zx_microdrive_increment_head(sys, drive);
            }
            sys->microdrive[drive].max_bytes =
                (sys->microdrive[drive].head_pos % 543u) == 0 ? 15 : 528;
        }
        sys->microdrive[drive].transferred = 0;
    }
}

static void _zx_interface1_reset(zx_t* sys) {
    sys->interface1_paged = false;
    sys->interface1_comms_clock = 0;
    sys->interface1_control = 0x0C;
    sys->interface1_wait = 0;
    memset(sys->microdrive, 0, sizeof(sys->microdrive));
    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        sys->microdrive[drive].last = 0xFF;
        sys->microdrive[drive].gap = 15;
        sys->microdrive[drive].sync = 15;
        sys->microdrive[drive].max_bytes = 15;
    }
}

static void _zx_interface1_page(zx_t* sys) {
    if (!sys->interface1_enabled) {
        return;
    }
    sys->interface1_paged = true;
    mem_map_rom(
        &sys->mem,
        0,
        0x0000,
        ZX_INTERFACE1_ROM_SIZE,
        sys->interface1_rom);
    mem_map_rom(
        &sys->mem,
        0,
        0x2000,
        ZX_INTERFACE1_ROM_SIZE,
        sys->interface1_rom);
}

static void _zx_interface1_unpage(zx_t* sys) {
    if (!sys->interface1_enabled) {
        return;
    }
    sys->interface1_paged = false;
    if (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) {
        _zx_update_memory_map_plus3(sys);
        return;
    }
    if (sys->type == ZX_TYPE_128) {
        const uint8_t rom_index = (sys->last_mem_config >> 4) & 1;
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[rom_index]);
    }
    else {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[0]);
    }
    _zx_reapply_paged_overlays(sys);
}

static uint8_t _zx_interface1_data_in(zx_t* sys) {
    uint8_t result = 0xFF;

    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        if (sys->microdrive[drive].motor_on && _zx_microdrive_ready(sys, drive)) {
            const uint8_t flags = _zx_microdrive_raw_flags(sys, drive);
            if (flags != _ZX_MDR_SECTORED) {
                sys->interface1_wait = _ZX_RAW_MDR_TICKS_PER_BYTE -
                                       (sys->tick_count % _ZX_RAW_MDR_TICKS_PER_BYTE);
                if ((flags & 3) == 1 && sys->microdrive_read != NULL)
                    result &= sys->microdrive_read(sys->microdrive_user_data, drive,
                                                   sys->microdrive[drive].head_pos);
                continue;
            }
            if (sys->microdrive[drive].transferred <
                    sys->microdrive[drive].max_bytes &&
                sys->microdrive_read != NULL) {
                sys->microdrive[drive].last = sys->microdrive_read(
                    sys->microdrive_user_data,
                    drive,
                    sys->microdrive[drive].head_pos);
                _zx_microdrive_increment_head(sys, drive);
            }
            sys->microdrive[drive].transferred++;
            result &= sys->microdrive[drive].last;
        }
    }
    return result;
}

static uint8_t _zx_interface1_control_in(zx_t* sys) {
    uint8_t result = 0xE7;
    if (sys->interface1_link_read != NULL)
        result |= sys->interface1_link_read(sys->interface1_link_data,
                                            sys->interface1_control, false, sys->tick_count) & 8;

    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        if (sys->microdrive[drive].motor_on && _zx_microdrive_ready(sys, drive)) {
            if (_zx_microdrive_raw_flags(sys, drive) != _ZX_MDR_SECTORED) {
                if (sys->microdrive[drive].gap == 0) result &= (uint8_t)~4;
                if (sys->microdrive[drive].sync != 0) result &= (uint8_t)~2;
                if (_zx_microdrive_write_protected(sys, drive)) result &= 0xFE;
                continue;
            }
            if (sys->microdrive[drive].gap > 0) {
                sys->microdrive[drive].gap--;
            }
            else {
                result &= 0xF9;
                if (sys->microdrive[drive].sync > 0) {
                    sys->microdrive[drive].sync--;
                }
                else {
                    sys->microdrive[drive].gap = 15;
                    sys->microdrive[drive].sync = 15;
                }
            }
            if (_zx_microdrive_write_protected(sys, drive)) {
                result &= 0xFE;
            }
        }
    }
    _zx_microdrives_restart(sys);
    return result;
}

static void _zx_interface1_data_out(zx_t* sys, uint8_t value) {
    for (uint8_t drive = 0; drive < ZX_MICRODRIVE_COUNT; ++drive) {
        if (!sys->microdrive[drive].motor_on ||
            !_zx_microdrive_ready(sys, drive) ||
            _zx_microdrive_write_protected(sys, drive)) {
            continue;
        }
        if (_zx_microdrive_raw_flags(sys, drive) != _ZX_MDR_SECTORED) {
            sys->interface1_wait = _ZX_RAW_MDR_TICKS_PER_BYTE -
                                   (sys->tick_count % _ZX_RAW_MDR_TICKS_PER_BYTE);
            if ((sys->interface1_control & 0x0C) == 0 && sys->microdrive_raw_write != NULL)
                sys->microdrive_raw_write(sys->microdrive_user_data, drive,
                                          sys->microdrive[drive].head_pos, value, true);
            continue;
        }
        /* Twelve preamble/sync bytes precede every MDR-format record and are
           decoded by the ULA rather than stored in the cartridge image. */
        if (sys->microdrive[drive].transferred >= 12 &&
            sys->microdrive[drive].transferred <
                (uint16_t)(sys->microdrive[drive].max_bytes + 12) &&
            sys->microdrive_write != NULL) {
            sys->microdrive_write(
                sys->microdrive_user_data,
                drive,
                sys->microdrive[drive].head_pos,
                value);
            _zx_microdrive_increment_head(sys, drive);
        }
        sys->microdrive[drive].transferred++;
    }
}

static void _zx_interface1_control_out(zx_t* sys, uint8_t value) {
    const uint8_t new_clock = (value >> 1) & 1;

    if (sys->interface1_comms_clock && !new_clock) {
        for (uint8_t drive = ZX_MICRODRIVE_COUNT - 1; drive > 0; --drive) {
            sys->microdrive[drive].motor_on =
                sys->microdrive[drive - 1].motor_on;
        }
        sys->microdrive[0].motor_on = (value & 1) == 0;
    }
    sys->interface1_comms_clock = new_clock;
    sys->interface1_control = value;
    _zx_microdrives_restart(sys);
}

static uint8_t _zx_interface1_port_in(zx_t* sys, uint16_t port) {
    switch (port & 0x0018) {
        case 0x0000:
            return _zx_interface1_data_in(sys);
        case 0x0008:
            return _zx_interface1_control_in(sys);
        case 0x0010:
            _zx_microdrives_restart(sys);
            return (uint8_t)(0x7E | (sys->interface1_link_read != NULL ?
                sys->interface1_link_read(sys->interface1_link_data,
                                          sys->interface1_control, true, sys->tick_count) : 0));
        default:
            return 0xFF;
    }
}

static void _zx_interface1_port_out(zx_t* sys, uint16_t port, uint8_t value) {
    switch (port & 0x0018) {
        case 0x0000:
            _zx_interface1_data_out(sys, value);
            break;
        case 0x0008:
            _zx_interface1_control_out(sys, value);
            break;
        case 0x0010:
            if (sys->interface1_link_write != NULL)
                sys->interface1_link_write(sys->interface1_link_data,
                                           sys->interface1_control, value, sys->tick_count);
            _zx_microdrives_restart(sys);
            break;
        default:
            break;
    }
}

/* Returns the contention delay at an arbitrary frame T-state. The +2A/+3
   gate array has a different phase and a seven-state maximum delay. */
static uint8_t _zx_contention_delay_at(const zx_t* sys, uint32_t tstate) {
    if (sys->pentagon) return 0;
    static const uint8_t ula_pattern[8] = { 6, 5, 4, 3, 2, 1, 0, 0 };
    static const uint8_t plus3_pattern[8] = { 1, 0, 7, 6, 5, 4, 3, 2 };
    uint32_t start;
    uint32_t line_period;
    uint32_t active_tstates;
    const uint8_t* pattern;

    if (sys->type == ZX_TYPE_48K) {
        start = 14335u;
        line_period = 224u;
        active_tstates = 128u;
        pattern = ula_pattern;
    }
    else if (sys->type == ZX_TYPE_128) {
        start = 14361u;
        line_period = 228u;
        active_tstates = 128u;
        pattern = ula_pattern;
    }
    else if (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) {
        start = 14361u;
        line_period = 228u;
        /* Accesses begin during 14361..14488; the final delay ends at 14490. */
        active_tstates = 128u;
        pattern = plus3_pattern;
    }
    else {
        return 0;
    }
    /* Only the late (+1) Ferranti state shifts; EARLY is the baseline
       above, and the gate array does not drift. */
    if (sys->ula_timing == ZX_ULA_TIMING_LATE &&
        sys->type != ZX_TYPE_PLUS2A && sys->type != ZX_TYPE_PLUS3) {
        start++;
    }

    if (tstate >= start) {
        const uint32_t rel = tstate - start;
        if (rel < (192u * line_period)) {
            const uint32_t line_pos = rel % line_period;
            if (line_pos < active_tstates) {
                return pattern[line_pos & 7u];
            }
        }
    }
    return 0;
}

static uint8_t _zx_contention_delay(const zx_t* sys) {
    return _zx_contention_delay_at(sys, sys->frame_tstate);
}

/* The ULA drives the data bus with the byte it is fetching during the
   active display area.  Port FF reads are commonly used by loaders as a
   floating-bus probe, so return the current bitmap/attribute fetch instead
   of the idle bus value.  This intentionally covers the standard screen
   mode; Timex mode reads are handled by the existing mode register path. */
static bool _zx_has_gate_array(const zx_t* sys) {
    return sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3;
}

static bool _zx_display_fetch(const zx_t* sys, uint8_t* data, unsigned* column, bool* attribute) {
    const uint32_t line_period = sys->type == ZX_TYPE_48K || sys->pentagon ? 224u : 228u;
    uint32_t display_start = sys->type == ZX_TYPE_48K ? 14338u : 14364u;
    if (_zx_has_gate_array(sys)) {
        display_start = 14367u;
    }
    const uint32_t tstate = sys->frame_tstate;
    uint32_t relative;
    uint32_t line;
    uint32_t phase;
    uint16_t y_offset;
    uint16_t x;
    uint16_t address;

    if (sys->pentagon)
        display_start = 17988u;
    else if (sys->ula_timing == ZX_ULA_TIMING_LATE && !_zx_has_gate_array(sys))
        display_start++;
    if ((column == NULL && sys->timex_video_mode != 0) || tstate < display_start)
        return false;
    relative = tstate - display_start;
    line = relative / line_period;
    phase = relative % line_period;
    /* Two bitmap/attribute pairs, then four idle T-states per group.
       Timing reference: Fuse spectrum_unattached_port and Ramsoft's
       Floating bus technical guide (first fetch 14338/14364). */
    if (line >= 192u || phase >= 128u || (phase & 7u) >= 4u)
        return false;
    x = (uint16_t)((phase / 8u) * 2u + ((phase & 3u) / 2u));
    y_offset = (uint16_t)(((line & 0xC0u) << 5) |
                          ((line & 0x07u) << 8) |
                          ((line & 0x38u) << 2));
    address = (uint16_t)(y_offset + x);
    const uint8_t mode = column != NULL ? sys->timex_video_mode & 7 : 0;
    if ((phase & 1u) != 0) {
        if (mode == 2 || mode == 6)
            address += 0x2000;
        else
            address = (uint16_t)(0x1800u + (((line & ~7u) << 2) | x));
    }
    if (mode == 1) address += 0x2000;
    *data = sys->ram[sys->display_ram_bank][address];
    if (column != NULL) *column = x;
    if (attribute != NULL) *attribute = (phase & 1u) != 0;
    return true;
}

static uint8_t _zx_floating_bus_value(const zx_t* sys) {
    uint8_t data;
    return !sys->pentagon && !_zx_has_gate_array(sys) && _zx_display_fetch(sys, &data, NULL, NULL) ? data : 0xFF;
}

/* Computes the total clock-stretching required by a complete four-T-state
   Ferranti-ULA I/O cycle. Delays are accumulated in their documented C:1 /
   N:1 sequence before the bus cycle is held for the resulting duration. */
static uint8_t _zx_io_contention_delay(const zx_t* sys, uint16_t port) {
    uint32_t tstate;
    uint8_t total = 0;
    unsigned contended_steps;
    bool first_contended;

    /* The +2A/+3 gate array does not contend port FE; contention of its paging
       ports is undocumented, so do not invent Ferranti-ULA behaviour here. */
    if (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) {
        return 0;
    }

    const bool high_byte_contended =
        ((port & 0xC000u) == 0x4000u) ||
        (sys->type == ZX_TYPE_128 && (port & 0xC000u) == 0xC000u &&
         ((sys->last_mem_config & 7u) & 1u) != 0);
    const bool ula_port = (port & 1u) == 0;
    if (!high_byte_contended && !ula_port) {
        return 0;
    }

    /* IORQ is visible to the host at the end of I/O T1; frame_tstate therefore
       points at T2 when this helper is called. */
    tstate = sys->frame_tstate - 1u;
    first_contended = high_byte_contended;
    contended_steps = high_byte_contended ? (ula_port ? 2u : 4u) : 1u;

    if (!first_contended) {
        tstate += 1u; /* N:1 */
    }
    for (unsigned step = 0; step < contended_steps; step++) {
        const uint8_t delay = _zx_contention_delay_at(sys, tstate);
        total = (uint8_t)(total + delay);
        tstate += (uint32_t)delay;
        tstate += (step + 1u == contended_steps) ?
            (high_byte_contended && !ula_port ? 1u : 3u) : 1u;
    }
    return total;
}

/* Reports whether the supplied address currently maps to a RAM page that is
   contended on the active machine model. */
static bool _zx_is_contended_addr(zx_t* sys, uint16_t addr) {
    if (sys->pentagon) return false;
    if (sys->type == ZX_TYPE_48K) {
        return addr >= 0x4000 && addr < 0x8000;
    }

    if (sys->type == ZX_TYPE_128) {
        if (addr >= 0x4000 && addr < 0x8000) {
            return true;
        }
        if (addr >= 0xC000) {
            return 0 != ((sys->last_mem_config & 0x7) & 1);
        }
        return false;
    }

    if (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) {
        uint8_t bank;
        if (sys->last_plus3_mem_config & 1) {
            static const uint8_t all_ram_banks[4][4] = {
                { 0, 1, 2, 3 },
                { 4, 5, 6, 7 },
                { 4, 5, 6, 3 },
                { 4, 7, 6, 3 },
            };
            const uint8_t config = (sys->last_plus3_mem_config >> 1) & 3;
            bank = all_ram_banks[config][addr >> 14];
        }
        else if (addr < 0x4000) {
            return false;
        }
        else if (addr < 0x8000) {
            bank = 5;
        }
        else if (addr < 0xC000) {
            bank = 2;
        }
        else {
            bank = sys->last_mem_config & 7;
        }
        return bank >= 4;
    }

    return false;
}

/* Ferranti ULA machines stall accesses to contended RAM while fetching the
   active display. The +2A/+3 gate array only contends real RD/WR cycles,
   so a refresh cycle (whose address is I:R) must not be stalled there. */
static bool _zx_should_apply_memory_contention(zx_t* sys, uint64_t pins) {
    if (_zx_has_gate_array(sys) && (pins & Z80_RFSH)) {
        return false;
    }
    return (pins & Z80_MREQ) && _zx_is_contended_addr(sys, Z80_GET_ADDR(pins));
}

static uint8_t _zx_fuller_joystick_value(const zx_t* sys) {
    const uint8_t mask = sys->kbd_joymask | sys->joy_joymask;
    /* Fuller inputs are active-low, unlike the active-high Kempston port. */
    uint8_t data = 0xFF;
    if (mask & ZX_JOYSTICK_UP)    data &= UINT8_C(0xFE);
    if (mask & ZX_JOYSTICK_DOWN)  data &= UINT8_C(0xFD);
    if (mask & ZX_JOYSTICK_LEFT)  data &= UINT8_C(0xFB);
    if (mask & ZX_JOYSTICK_RIGHT) data &= UINT8_C(0xF7);
    if (mask & ZX_JOYSTICK_BTN)   data &= UINT8_C(0x7F);
    return data;
}

static uint8_t _zx_multiface_page_in_port(const zx_t* sys) {
    /* Multiface generations use different low-byte page/unpage ports. */
    if (sys->type == ZX_TYPE_48K) return 0x9F;
    if (sys->type == ZX_TYPE_128) return 0xBF;
    return 0x3F;
}

static uint8_t _zx_multiface_page_out_port(const zx_t* sys) {
    if (sys->type == ZX_TYPE_48K) return 0x1F;
    if (sys->type == ZX_TYPE_128) return 0x3F;
    return 0xBF;
}

#if defined(_MSC_VER)
#define _ZX_FORCE_INLINE __forceinline
#else
#define _ZX_FORCE_INLINE inline __attribute__((always_inline))
#endif
static _ZX_FORCE_INLINE uint64_t _zx_tick(zx_t* sys, uint64_t pins) {
    bool new_frame = false;
    const bool gate_array = _zx_has_gate_array(sys);
    if (gate_array) {
        /* The +2A/+3 printer status port retains the last video fetch or
           CPU transfer on the contended RAM bus. */
        _zx_display_fetch(sys, &sys->asic_bus_latch, NULL, NULL);
    }
    if (sys->interface1_enabled && sys->microdrive_raw_flags != NULL &&
        sys->tick_count % _ZX_RAW_MDR_TICKS_PER_BYTE == 0)
        _zx_microdrive_rotate_raw(sys);
    bool cpu_stalled = sys->interface1_wait != 0;
    if (cpu_stalled) --sys->interface1_wait;
    const bool io_cycle =
        (pins & Z80_IORQ) && !(pins & Z80_M1) &&
        ((pins & (Z80_RD | Z80_WR)) != 0);
    const uint16_t bus_addr = Z80_GET_ADDR(pins);
    const bool ulaplus_io_cycle = io_cycle &&
        ((bus_addr == 0xBF3B) || (bus_addr == 0xFF3B));

    /* The Spectrum ULA stretches the CPU clock itself. Latch and hold the
       current bus cycle for the complete delay; relying on the Z80 WAIT input
       cannot cover every read/write phase exposed by this cycle-stepped core. */
    if (!cpu_stalled && !sys->contention_cycle_active) {
        uint8_t delay = 0;
        if (ulaplus_io_cycle) {
            delay = _zx_contention_delay(sys);
        }
        else if (_zx_should_apply_memory_contention(sys, pins)) {
            delay = _zx_contention_delay(sys);
        }
        else if (io_cycle) {
            delay = _zx_io_contention_delay(sys, bus_addr);
        }
        if (delay > 0) {
            sys->contention_cycle_active = true;
            sys->contention_wait_remaining = delay;
        }
    }

    if (sys->contention_cycle_active && sys->contention_wait_remaining > 0) {
        sys->contention_wait_remaining--;
        cpu_stalled = true;
    }
    else {
        sys->contention_cycle_active = false;
    }
    pins &= ~Z80_WAIT;
    if (!cpu_stalled) {
        pins = z80_tick(&sys->cpu, pins);
    }
    /* Only count the NMI pulse down on ticks the CPU actually advances:
       during a contention/IF1 stall the pin must stay asserted until
       the Z80 has had a tick to sample it. */
    if (!cpu_stalled && sys->multiface_nmi_ticks > 0 && --sys->multiface_nmi_ticks == 0) {
        pins &= ~Z80_NMI;
    }
    const bool interrupt_acknowledge =
        (pins & (Z80_M1 | Z80_IORQ)) == (Z80_M1 | Z80_IORQ);
    if (interrupt_acknowledge) {
        /* The ULA leaves the data bus high during interrupt acknowledge. The
           AMX PIO instead supplies the programmed even IM2 vector. */
        Z80_SET_DATA(
            pins,
            sys->amx_mouse_enabled &&
                    (sys->amx_interrupt_active || sys->amx_interrupt_ack_active)
                ? sys->amx_interrupt_vector
                : 0xFF);
        if (!sys->amx_interrupt_ack_active &&
            sys->amx_mouse_enabled && sys->amx_interrupt_active) {
            sys->amx_interrupt_active = false;
        }
    }
    sys->amx_interrupt_ack_active = interrupt_acknowledge;

    // Latch standard screen bytes on the same fetch schedule as the ULA bus.
    if (sys->scanline_y >= sys->top_border_scanlines &&
        sys->scanline_y < sys->top_border_scanlines + 192) {
        uint8_t data;
        unsigned column;
        bool attribute;
        if (_zx_display_fetch(sys, &data, &column, &attribute)) {
            if (attribute) {
                sys->line_attributes[column] = data;
                sys->line_attributes_valid |= UINT32_C(1) << column;
            }
            else {
                sys->line_bitmap[column] = data;
                sys->line_video_mode[column] = sys->timex_video_mode;
                sys->line_bitmap_valid |= UINT32_C(1) << column;
            }
        }
    }
    if (sys->scanline_counter <= 16) {
        const uint8_t standard = _zx_border_index(sys->timex_video_mode, sys->border_color, false);
        const uint8_t index = _zx_border_index(sys->timex_video_mode, sys->border_color, true);
        const uint8_t rgb = sys->ulaplus_enabled ?
            sys->ulaplus_palette[index] : _zx_ulaplus_default_palette[standard];
        sys->next_left_border[16 - sys->scanline_counter] = (uint16_t)(standard | (rgb << 8));
        sys->next_left_ulaplus |= sys->ulaplus_enabled;
    }
    // video decoding and vblank interrupt
    if (--sys->scanline_counter <= 0) {
        sys->scanline_counter += sys->scanline_period;
        // decode next video scanline
        if (_zx_decode_scanline(sys)) {
            // request vblank interrupt
            // 128K, grey +2 and Pentagon use a longer interrupt pulse.
            /* SCLD port FF bit 6 disables the frame interrupt (only on
               machines that have an SCLD). */
            sys->int_counter = (!gate_array && !sys->pentagon &&
                                (sys->timex_video_mode & 0x40) != 0)
                ? 0 : (sys->type == ZX_TYPE_128 ? 36 : 32);
            new_frame = true;
        }
    }

    if (sys->amx_mouse_enabled && !interrupt_acknowledge) {
        _zx_amx_start_interrupt(sys);
    }

    /* Combine the ULA and AMX interrupt sources onto the CPU's INT input. */
    pins &= ~Z80_INT;
    if (sys->int_counter > 0) {
        pins |= Z80_INT;
        sys->int_counter--;
    }
    if (sys->amx_mouse_enabled && sys->amx_interrupt_active) {
        pins |= Z80_INT;
    }

    if (!cpu_stalled && (pins & Z80_MREQ)) {
        // a memory request
        const uint16_t addr = Z80_GET_ADDR(pins);
        if (pins & Z80_RD) {
            bool handled = false;
            /* Any access to 0038h toggles the uSpeech BIOS in or out
               before the byte is taken, opcode fetches included. */
            if (sys->uspeech_enabled && addr == 0x0038) {
                _zx_uspeech_toggle(sys);
            }
            if (sys->uspeech_paged && (addr & 0xF000) == 0x1000) {
                Z80_SET_DATA(pins, sp0256_busy(&sys->speech) ? 1 : 0);
                handled = true;
            }
            else if (sys->uspeech_paged && addr >= 0x1000 && addr < 0x4000) {
                /* While paged the Spectrum ROM is fully disabled;
                   2000h/3000h reads float high (MAME mreq_r). */
                Z80_SET_DATA(pins, 0xFF);
                handled = true;
            }
            if (!handled && sys->opus_enabled && sys->opus_paged && addr >= 0x2800 && addr < 0x3800 &&
                sys->opus_memory_read != NULL) {
                const uint8_t value = sys->opus_memory_read(sys->opus_user_data, addr, &handled);
                if (handled) Z80_SET_DATA(pins, value);
            }
            if (!handled) {
                if (sys->beta_enabled && (pins & Z80_M1)) {
                    if (addr >= 0x4000)
                        _zx_beta_unpage(sys);
                    else if (!sys->interface1_paged && !sys->multiface_paged &&
                             (addr & 0xFF00) == 0x3D00 &&
                             (sys->type == ZX_TYPE_48K || (sys->last_mem_config & 0x10) != 0))
                        _zx_beta_page(sys);
                }
                if (!sys->beta_paged && sys->interface1_enabled &&
                    !sys->plusd_paged && !sys->disciple_paged &&
                    (pins & Z80_M1) &&
                (addr == 0x0008 || addr == 0x1708)) {
                    _zx_interface1_page(sys);
                }
                /* +D and DISCiPLE PALs also page their ROMs in on M1
                   fetches at the RST 08, error-handler and NMI vectors;
                   GDOS/G+DOS rely on this to intercept RUN and friends. */
                if (sys->plusd_enabled && (pins & Z80_M1) &&
                    (addr == 0x0008 || addr == 0x003A || addr == 0x0066)) {
                    _zx_plusd_page(sys);
                }
                if (sys->disciple_enabled && sys->disciple_reset_delay == 0 &&
                    (pins & Z80_M1) &&
                    (addr == 0x0001 || addr == 0x0008 || addr == 0x0066 ||
                     addr == 0x028E)) {
                    _zx_disciple_page(sys);
                }
                Z80_SET_DATA(pins, mem_rd(&sys->mem, addr));
            }
            /* The RET opcode at 0700h is fetched from the Interface 1 ROM;
               its operands and return target must then come from the
               Spectrum's normal memory map. */
            if (sys->interface1_paged && (pins & Z80_M1) && addr == 0x0700) {
                _zx_interface1_unpage(sys);
            }
        }
        else if (pins & Z80_WR) {
            bool handled = false;
            if (sys->uspeech_enabled && addr == 0x0038) {
                _zx_uspeech_toggle(sys);
            }
            else if (sys->uspeech_paged && (addr & 0xF000) == 0x1000) {
                sp0256_set_allophone(&sys->speech, Z80_GET_DATA(pins));
                handled = true;
            }
            else if (sys->uspeech_paged && (addr & 0xF000) == 0x3000) {
                /* Intonation: only A0 is decoded (even = low, odd = high). */
                sp0256_set_intonation(&sys->speech, (addr & 1) != 0);
                handled = true;
            }
            if (!handled && sys->opus_enabled && sys->opus_paged && addr >= 0x2800 && addr < 0x3800 &&
                sys->opus_memory_write != NULL) {
                sys->opus_memory_write(sys->opus_user_data, addr, Z80_GET_DATA(pins), &handled);
            }
            if (!handled) mem_wr(&sys->mem, addr, Z80_GET_DATA(pins));
        }
        if (gate_array && (pins & (Z80_RD | Z80_WR)) != 0 && _zx_is_contended_addr(sys, addr)) {
            sys->asic_bus_latch = Z80_GET_DATA(pins);
        }
    }
    else if (!cpu_stalled && (pins & Z80_IORQ) && !(pins & Z80_M1)) {
        const uint16_t io_addr = Z80_GET_ADDR(pins);
        if (sys->uspeech_enabled && io_addr == 0x0038) {
            _zx_uspeech_toggle(sys);
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, 0xFF);
            }
        }
        else if (sys->uspeech_paged && (io_addr & 0xF000) == 0x1000) {
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sp0256_busy(&sys->speech) ? 1 : 0);
            }
            else if (pins & Z80_WR) {
                sp0256_set_allophone(&sys->speech, Z80_GET_DATA(pins));
            }
        }
        else if (sys->uspeech_paged && (io_addr & 0xF000) == 0x3000) {
            if (pins & Z80_WR) {
                sp0256_set_intonation(&sys->speech, (io_addr & 1) != 0);
            }
            else if (pins & Z80_RD) {
                Z80_SET_DATA(pins, 0xFF);
            }
        }
        else if (sys->didaktik_enabled &&
            ((io_addr & 0xFF) == 0x81 || (io_addr & 0xFF) == 0x83 ||
             (io_addr & 0xFF) == 0x85 || (io_addr & 0xFF) == 0x87 ||
             (io_addr & 0xFF) == 0x89 || (io_addr & 0xFF) == 0x91)) {
            if ((uint8_t)io_addr == 0x91) {
                if (pins & Z80_RD) _zx_didaktik_page(sys);
                else if (pins & Z80_WR) _zx_didaktik_unpage(sys);
            }
            else if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sys->didaktik_port_in != NULL ?
                    sys->didaktik_port_in(sys->didaktik_user_data, io_addr) : 0xFF);
            }
            else if (pins & Z80_WR && sys->didaktik_port_out != NULL) {
                sys->didaktik_port_out(sys->didaktik_user_data, io_addr, Z80_GET_DATA(pins));
            }
        }
        else if (sys->beta_enabled && sys->beta_paged &&
            ((uint8_t)io_addr == 0x1F || (uint8_t)io_addr == 0x3F ||
             (uint8_t)io_addr == 0x5F || (uint8_t)io_addr == 0x7F ||
             (uint8_t)io_addr == 0xFF)) {
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sys->beta_port_in != NULL
                    ? sys->beta_port_in(sys->beta_user_data, io_addr) : 0xFF);
            }
            else if (pins & Z80_WR && sys->beta_port_out != NULL) {
                sys->beta_port_out(sys->beta_user_data, io_addr, Z80_GET_DATA(pins));
            }
        }
        else if (sys->plusd_enabled &&
            ((io_addr & 0x7E) == 0x62 || (io_addr & 0x7E) == 0x66 ||
             (io_addr & 0x7E) == 0x6A || (io_addr & 0x7E) == 0x6E ||
             (io_addr & 0x7E) == 0x72 || (io_addr & 0x7E) == 0x76 ||
             (io_addr & 0x7E) == 0x7A)) {
            if ((io_addr & 0x7E) == 0x66) {
                if (pins & Z80_RD) _zx_plusd_page(sys);
                else if (pins & Z80_WR) _zx_plusd_unpage(sys);
            }
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sys->plusd_port_in != NULL
                    ? sys->plusd_port_in(sys->plusd_user_data, io_addr) : 0xFF);
            }
            else if (pins & Z80_WR && sys->plusd_port_out != NULL) {
                sys->plusd_port_out(sys->plusd_user_data, io_addr, Z80_GET_DATA(pins));
            }
            if ((pins & Z80_WR) && (io_addr & 0x7E) == 0x76 &&
                sys->plusd_printer_write != NULL) {
                sys->plusd_printer_write(sys->plusd_user_data, Z80_GET_DATA(pins));
            }
        }
        else if (sys->disciple_enabled &&
                 ((uint8_t)io_addr == 0x1B || (uint8_t)io_addr == 0x5B ||
                  (uint8_t)io_addr == 0x9B || (uint8_t)io_addr == 0xDB ||
                  (uint8_t)io_addr == 0x1F || (uint8_t)io_addr == 0x7B ||
                  (uint8_t)io_addr == 0xFB || (uint8_t)io_addr == 0xBB)) {
            if ((uint8_t)io_addr == 0xBB) {
                if (pins & Z80_RD) _zx_disciple_page(sys);
                else if (pins & Z80_WR) _zx_disciple_unpage(sys);
            }
            if ((uint8_t)io_addr == 0x7B) {
                /* Boot flip-flop: read = ROM at 0000h, write = swapped. */
                const bool swapped = (pins & Z80_WR) != 0;
                if (swapped != sys->disciple_swapped) {
                    sys->disciple_swapped = swapped;
                    _zx_init_memory_map(sys);
                }
            }
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sys->disciple_port_in != NULL
                    ? sys->disciple_port_in(sys->disciple_user_data, io_addr) : 0xFF);
            }
            else if (pins & Z80_WR && sys->disciple_port_out != NULL) {
                sys->disciple_port_out(sys->disciple_user_data, io_addr, Z80_GET_DATA(pins));
            }
            if ((pins & Z80_WR) && (uint8_t)io_addr == 0xFB &&
                sys->disciple_printer_write != NULL) {
                sys->disciple_printer_write(sys->disciple_user_data, Z80_GET_DATA(pins));
            }
        }
        else if (sys->interface1_enabled && (io_addr & 1) != 0 &&
            (io_addr & 0x0018) != 0x0018) {
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, _zx_interface1_port_in(sys, io_addr));
            }
            else if (pins & Z80_WR) {
                _zx_interface1_port_out(sys, io_addr, Z80_GET_DATA(pins));
            }
        }
        else if ((pins & Z80_A0) == 0) {
            /* Spectrum ULA (...............0)
                Bits 5 and 7 as read by INning from Port 0xfe are always one
            */
            if (pins & Z80_RD) {
                // read from ULA
                uint8_t data = (1<<7)|(1<<5);
                bool ear_high = false;
                if (sys->tape_callback != NULL) {
                    ear_high = sys->tape_callback(sys->tape_user_data, sys->tick_count);
                }
                else if (!gate_array && (sys->last_fe_out & (1<<3|1<<4))) {
                    ear_high = true;
                }
                if (ear_high) {
                    data |= (1<<6);
                }
                // keyboard matrix bits are encoded in the upper 8 bit of the port address
                uint16_t column_mask = (~(Z80_GET_ADDR(pins)>>8)) & 0x00FF;
                const uint16_t kbd_lines = kbd_test_lines(&sys->kbd, column_mask);
                data |= (~kbd_lines) & 0x1F;
                Z80_SET_DATA(pins, data);
            }
            else if (pins & Z80_WR) {
                // write to ULA
                const uint8_t data = Z80_GET_DATA(pins);
                if (sys->tape_output != NULL && ((data ^ sys->last_fe_out) & 8) != 0) {
                    sys->tape_output(sys->tape_user_data, (data & 8) != 0, sys->tick_count);
                }
                if (sys->border_color != (data & 7)) {
                    sys->border_color = data & 7;
                    _zx_ulaplus_record_event(sys, ZX_ULAPLUS_PALETTE_SIZE + 1, sys->border_color);
                }
                sys->last_fe_out = data;
                beeper_set(&sys->beeper, 0 != (data & (1<<4)));
            }
        }
        else if ((io_addr == 0xBF3B) && (pins & Z80_WR)) {
            _zx_ulaplus_select_register(sys, Z80_GET_DATA(pins));
        }
        else if (io_addr == 0xFF3B) {
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, _zx_ulaplus_read_data(sys));
            }
            else if (pins & Z80_WR) {
                _zx_ulaplus_write_data(sys, Z80_GET_DATA(pins));
            }
        }
        else if ((uint8_t)io_addr == 0xFF && !gate_array && !sys->pentagon) {
            /* The SCLD video-mode register exists only on the Ferranti
               ULA machines; the gate-array/Pentagon models have no such
               port and IN/OUT FF falls through to the floating bus. */
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, sys->timex_video_mode != 0
                    ? sys->timex_video_mode
                    : _zx_floating_bus_value(sys));
            }
            else if (pins & Z80_WR) {
                const uint8_t value = Z80_GET_DATA(pins);
                if (sys->timex_video_mode != value) {
                    sys->timex_video_mode = value;
                    _zx_ulaplus_record_event(sys, ZX_ULAPLUS_PALETTE_SIZE + 2, value);
                }
            }
        }
        else if ((sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) &&
                 !sys->memory_paging_disabled &&
                 (io_addr & 0xFF02) == 0x0F00) {
            /* +3 Centronics printer data port (0FFDh): writes latch the
               byte (strobed out via 1FFD bit 4); reads return the ASIC
               bus latch with bit 0 = busy (the busy pin floats high
               when no printer callback is registered, and reads ready
               once a printer is attached so +3DOS LPRINT does not hang). */
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, (uint8_t)((sys->asic_bus_latch & 0xFE) |
                                             (sys->printer_write != NULL ? 0 : 1)));
            }
            else if (pins & Z80_WR) {
                sys->printer_data_byte = Z80_GET_DATA(pins);
            }
        }
        else if (sys->amx_mouse_enabled && (pins & Z80_RD) &&
                 (uint8_t)io_addr == 0x1F) {
            Z80_SET_DATA(pins, sys->amx_data_x);
        }
        else if (sys->amx_mouse_enabled && (pins & Z80_RD) &&
                 (uint8_t)io_addr == 0x3F) {
            Z80_SET_DATA(pins, sys->amx_data_y);
        }
        else if (sys->amx_mouse_enabled && (pins & Z80_WR) &&
                 (uint8_t)io_addr == 0x5F) {
            _zx_amx_control(sys, true, Z80_GET_DATA(pins));
        }
        else if (sys->amx_mouse_enabled && (pins & Z80_WR) &&
                 (uint8_t)io_addr == 0x7F) {
            _zx_amx_control(sys, false, Z80_GET_DATA(pins));
        }
        else if (sys->amx_mouse_enabled && (pins & Z80_RD) &&
                 (uint8_t)io_addr == 0xDF) {
            uint8_t buttons = 0xFF;
            if (sys->mouse_buttons & ZX_MOUSE_LEFT) {
                buttons &= (uint8_t)~0x80;
            }
            /* AMX layout: bit7 left, bit6 middle, bit5 right (active-low). */
            if (sys->mouse_buttons & ZX_MOUSE_RIGHT) {
                buttons &= (uint8_t)~0x20;
            }
            if (sys->mouse_buttons & ZX_MOUSE_MIDDLE) {
                buttons &= (uint8_t)~0x40;
            }
            Z80_SET_DATA(pins, buttons);
        }
        else if (sys->multiface_enabled && (pins & Z80_RD) &&
                 (uint8_t)io_addr == _zx_multiface_page_in_port(sys)) {
            /* Only the low address byte is decoded by the real interface. */
            if (!sys->multiface_software_lockout) {
                _zx_multiface_page(sys);
            }
            Z80_SET_DATA(pins, 0xFF);
        }
        else if (sys->multiface_enabled && (pins & Z80_WR) &&
                 (uint8_t)io_addr == _zx_multiface_page_out_port(sys)) {
            _zx_multiface_unpage(sys);
            if (sys->type != ZX_TYPE_48K) {
                sys->multiface_software_lockout = true;
            }
        }
        else if ((pins & Z80_WR) &&
                 (sys->type == ZX_TYPE_PLUS2A || sys->type == ZX_TYPE_PLUS3) &&
                 (((Z80_GET_ADDR(pins) & 0xF002) == 0x1000) ||
                  ((Z80_GET_ADDR(pins) & 0xC002) == 0x4000))) {
            _zx_write_memory_control_plus3(
                sys,
                Z80_GET_ADDR(pins),
                Z80_GET_DATA(pins));
        }
        else if ((sys->type == ZX_TYPE_PLUS2A) &&
                 ((Z80_GET_ADDR(pins) & 0xF002) == 0x2000) &&
                 (pins & Z80_RD)) {
            /* The +2A shares the +3 ROM, which probes the omitted FDC through
               its status port. An unconnected data bus reads high, allowing
               the ROM to detect that no disk controller is present. */
            Z80_SET_DATA(pins, 0xFF);
        }
        else if ((sys->type == ZX_TYPE_PLUS3) &&
                 ((Z80_GET_ADDR(pins) & 0xF002) == 0x2000) &&
                 (pins & Z80_RD)) {
            Z80_SET_DATA(pins, _zx_plus3_fdc_status(sys));
        }
        else if ((sys->type == ZX_TYPE_PLUS2A) &&
                 ((Z80_GET_ADDR(pins) & 0xF002) == 0x3000) &&
                 (pins & Z80_RD)) {
            Z80_SET_DATA(pins, 0xFF);
        }
        else if ((sys->type == ZX_TYPE_PLUS3) &&
                 ((Z80_GET_ADDR(pins) & 0xF002) == 0x3000)) {
            if (pins & Z80_RD) {
                Z80_SET_DATA(pins, _zx_plus3_fdc_read(sys));
            }
            else if (pins & Z80_WR) {
                _zx_plus3_fdc_write(sys, Z80_GET_DATA(pins));
            }
        }
        else if (((pins & (Z80_WR|Z80_A15|Z80_A1)) == Z80_WR) && (sys->type == ZX_TYPE_128)) {
            /* Spectrum 128 memory control (0.............0.)
                http://8bit.yarek.pl/computer/zx.128/
            */
            _zx_update_memory_map_zx128(sys, Z80_GET_DATA(pins));
        }
        else if (sys->kempston_mouse_enabled && (pins & Z80_RD) &&
                 (io_addr & 0x00FF) == 0xDF && (io_addr & 0x0200) != 0) {
            /* Kempston mouse partial decode: low byte DF with A9=1;
               A10/A8 select buttons (00), X (01) and Y (11). */
            const uint16_t select = (uint16_t)((io_addr >> 8) & 0x05);
            if (select == 0x00) {
                // Buttons are active-low; upper bits are idle-high.
                Z80_SET_DATA(pins, (uint8_t)(0xFFu ^ (sys->mouse_buttons & 0x07u)));
            }
            else if (select == 0x01) {
                Z80_SET_DATA(pins, sys->mouse_x);
            }
            else if (select == 0x05) {
                Z80_SET_DATA(pins, sys->mouse_y);
            }
            else {
                Z80_SET_DATA(pins, 0xFF);
            }
        }
        else if (sys->type == ZX_TYPE_48K && sys->fuller_audio_enabled &&
                 (uint8_t)io_addr == 0x3F) {
            /* The Fuller Box supplies the AY chip absent from a stock 48K:
               3Fh is the register port (write selects, read reads back)
               and 5Fh is the write-only data port (Fuse/ProblemKaputt). */
            if (pins & Z80_WR) {
                ay38910_set_addr_latch(&sys->ay, (uint8_t)(Z80_GET_DATA(pins) & 0x0F));
            }
            else if (pins & Z80_RD) {
                pins = ay38910_iorq(&sys->ay, pins | AY38910_BC1) & Z80_PIN_MASK;
            }
        }
        else if (sys->type == ZX_TYPE_48K && sys->fuller_audio_enabled &&
                 (uint8_t)io_addr == 0x5F && (pins & Z80_WR)) {
            ay38910_set_register(
                &sys->ay, sys->ay.addr, Z80_GET_DATA(pins));
        }
        else if (sys->specdrum_enabled && (uint8_t)io_addr == 0xDF &&
                 (pins & Z80_WR)) {
            /* SpecDrum and Covox are latch-style DACs; the last byte written
               remains their output level until software writes another. */
            sys->specdrum_value = (uint8_t)(Z80_GET_DATA(pins) ^ 0x80);
        }
        else if (sys->covox_enabled && (uint8_t)io_addr == 0xFB &&
                 (pins & Z80_WR)) {
            sys->covox_value = Z80_GET_DATA(pins);
        }
        else if (((pins & (Z80_A15|Z80_A1)) == Z80_A15) && (sys->type != ZX_TYPE_48K)) {
            // AY-3-8912 access (1*............0.)
            if (!(pins & Z80_WR) && !(pins & Z80_A14) && sys->type == ZX_TYPE_128) {
                /* BFFDh read on 128/+2 (and Pentagon): the AY is inactive
                   on this cycle and the floating bus is returned. The
                   gate-array +2A/+3 return the register instead. */
                Z80_SET_DATA(pins, _zx_floating_bus_value(sys));
            }
            else {
                if (pins & Z80_A14) { pins |= AY38910_BC1; }
                if (pins & Z80_WR) { pins |= AY38910_BDIR; }
                pins = ay38910_iorq(&sys->ay, pins) & Z80_PIN_MASK;
                /* A discrete AY-3-8912 latches only DA0-DA3. */
                sys->ay.addr &= 0x0F;
            }
        }
        else if (sys->joystick_type == ZX_JOYSTICKTYPE_FULLER &&
                 (pins & Z80_RD) && (uint8_t)io_addr == 0x7F) {
            Z80_SET_DATA(pins, _zx_fuller_joystick_value(sys));
        }
        else if (sys->joystick_type == ZX_JOYSTICKTYPE_KEMPSTON &&
                 (pins & (Z80_RD|Z80_A7|Z80_A6|Z80_A5)) == Z80_RD) {
            // Kempston Joystick (........000.....)
            Z80_SET_DATA(pins, sys->kbd_joymask | sys->joy_joymask);
        }
        else if (pins & Z80_RD) {
            const bool printer_port = (io_addr & 0xF002) == 0;
            Z80_SET_DATA(pins, gate_array && printer_port && !sys->memory_paging_disabled
                ? sys->asic_bus_latch | 1 : _zx_floating_bus_value(sys));
        }
    }

    // tick the AY at half frequency, use the buffered chip select
    // pin mask so that the AY doesn't miss any IO requests. A stock 48K has
    // no AY: unless the Fuller Box supplies one it stays silent and idle.
    // The Fuller AY runs from its own 1.63819 MHz oscillator instead.
    ++sys->tick_count;
    if (sys->disciple_reset_delay > 0) {
        --sys->disciple_reset_delay;
    }
    if (sys->type != ZX_TYPE_48K) {
        if ((sys->tick_count & 1) != 0) {
            ay38910_tick(&sys->ay);
        }
    }
    else if (sys->fuller_audio_enabled) {
        sys->ay_clock_accum += 1638190u;
        if (sys->ay_clock_accum >= sys->freq_hz) {
            sys->ay_clock_accum -= (uint32_t)sys->freq_hz;
            ay38910_tick(&sys->ay);
        }
    }

    /* The SP0256 runs from its own crystal: step it at 10 kHz of CPU
       ticks (contention stalls included) and average the samples that
       fall between two host samples into the mix below. */
    if (sys->uspeech_enabled) {
        sys->speech_step_accum += (uint32_t)SP0256_SAMPLE_HZ;
        while (sys->speech_step_accum >= sys->freq_hz) {
            sys->speech_step_accum -= (uint32_t)sys->freq_hz;
            sys->speech_level_sum += sp0256_tick(&sys->speech);
            sys->speech_level_count++;
        }
    }

    // tick the beeper
    if (beeper_tick(&sys->beeper)) {
        // new sample ready (if this is not a ZX128, sys->ay.sample will be 0)
        /* The beeper sample is the unipolar 128-tick average; remove its
           long-window DC (the real speaker is AC-coupled) with a ~20 Hz
           one-pole follower so tones stay centred without collapsing. */
        float sample;
        {
            const float k = 1.0f - expf(-125.6637f / (float)sys->beeper.sample_step);
            sys->beeper_dc += (sys->beeper.sample - sys->beeper_dc) * k;
            sample = sys->beeper.sample - sys->beeper_dc;
        }
        if (sys->type != ZX_TYPE_48K || sys->fuller_audio_enabled) {
            sample += sys->ay.sample;
        }
        if (sys->specdrum_enabled) {
            sample += ((float)(int8_t)sys->specdrum_value / 128.0f) * 0.20f;
        }
        if (sys->covox_enabled) {
            sample += ((float)(int)sys->covox_value - 128.0f) / 128.0f * 0.20f;
        }
        if (sys->uspeech_enabled) {
            /* The SP0256 steps at 10 kHz while host samples arrive at
               e.g. 44.1 kHz: most host windows contain no step. Hold
               the last step's level (zero-order hold) instead of
               emitting silence in those windows, which gated the
               speech to roughly a quarter of its frames. */
            if (sys->speech_level_count > 0) {
                sys->speech_last_level =
                    sys->speech_level_sum / (float)sys->speech_level_count;
            }
            sample += sys->speech_last_level * 0.5f;
        }
        sys->speech_level_sum = 0.0f;
        sys->speech_level_count = 0;
        /* Soft-limit the summed mix (same curve as the Next core) so
           full-stack peaks bend instead of hard-clipping at the host. */
        {
            const float magnitude = sample < 0.0f ? -sample : sample;
            if (magnitude > 0.8f) {
                const float limited = 0.8f + 0.2f * tanhf((magnitude - 0.8f) / 0.2f);
                sample = sample < 0.0f ? -limited : limited;
            }
        }
        sys->audio.sample_buffer[sys->audio.sample_pos++] = sample;
        if (sys->audio.sample_pos == sys->audio.num_samples) {
            if (sys->audio.callback.func) {
                sys->audio.callback.func(sys->audio.sample_buffer, sys->audio.num_samples, sys->audio.callback.user_data);
            }
            sys->audio.sample_pos = 0;
        }
    }
    if (new_frame) {
        sys->frame_tstate = 0;
    }
    else {
        sys->frame_tstate++;
    }
    return pins;
}

static uint32_t _zx_exec_ticks(zx_t* sys, uint32_t num_ticks, uint32_t micro_seconds) {
    CHIPS_ASSERT(sys && sys->valid);
    uint64_t pins = sys->pins;
    if (0 == sys->debug.callback.func) {
        // run without debug hook
        for (uint32_t tick = 0; tick < num_ticks; tick++) {
            if ((sys->cpu.step == 192) &&
                ((sys->cpu.pc == 0x056C) || (sys->cpu.pc == 0x0112)) &&
                (sys->tape_load_trap != NULL)) {
                if (sys->tape_load_trap(sys->tape_user_data, sys)) {
                    pins = z80_prefetch(&sys->cpu, sys->cpu.pc);
                }
            }
            pins = _zx_tick(sys, pins);
        }
    }
    else {
        // run with debug hook
        for (uint32_t tick = 0; (tick < num_ticks) && !(*sys->debug.stopped); tick++) {
            if ((sys->cpu.step == 192) &&
                ((sys->cpu.pc == 0x056C) || (sys->cpu.pc == 0x0112)) &&
                (sys->tape_load_trap != NULL)) {
                if (sys->tape_load_trap(sys->tape_user_data, sys)) {
                    pins = z80_prefetch(&sys->cpu, sys->cpu.pc);
                }
            }
            pins = _zx_tick(sys, pins);
            sys->debug.callback.func(sys->debug.callback.user_data, pins);
        }
    }
    sys->pins = pins;
    kbd_update(&sys->kbd, micro_seconds);
    return num_ticks;
}

uint32_t zx_exec(zx_t* sys, uint32_t micro_seconds) {
    CHIPS_ASSERT(sys && sys->valid);
    return _zx_exec_ticks(
        sys,
        clk_us_to_ticks(sys->freq_hz, micro_seconds),
        micro_seconds);
}

uint32_t zx_exec_ticks(zx_t* sys, uint32_t num_ticks) {
    uint32_t micro_seconds;
    CHIPS_ASSERT(sys && sys->valid);
    micro_seconds = (uint32_t)(
        (((uint64_t)num_ticks * 1000000u) + (sys->freq_hz / 2u)) /
        sys->freq_hz);
    return _zx_exec_ticks(sys, num_ticks, micro_seconds);
}

void zx_key_down(zx_t* sys, int key_code) {
    CHIPS_ASSERT(sys && sys->valid);
    kbd_key_down(&sys->kbd, key_code);
}

void zx_key_up(zx_t* sys, int key_code) {
    CHIPS_ASSERT(sys && sys->valid);
    kbd_key_up(&sys->kbd, key_code);
}

void zx_set_joystick_type(zx_t* sys, zx_joystick_type_t type) {
    CHIPS_ASSERT(sys && sys->valid);
    zx_joystick(sys, 0);
    sys->kbd_joymask = 0;
    sys->joy_joymask = 0;
    sys->joystick_type = type;
}

zx_joystick_type_t zx_joystick_type(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    return sys->joystick_type;
}

void zx_joystick(zx_t* sys, uint8_t mask) {
    CHIPS_ASSERT(sys && sys->valid);
    if (sys->joystick_type == ZX_JOYSTICKTYPE_SINCLAIR_1) {
        if (mask & ZX_JOYSTICK_BTN)   { kbd_key_down(&sys->kbd, '5'); }
        else                          { kbd_key_up(&sys->kbd, '5'); }
        if (mask & ZX_JOYSTICK_LEFT)  { kbd_key_down(&sys->kbd, '1'); }
        else                          { kbd_key_up(&sys->kbd, '1'); }
        if (mask & ZX_JOYSTICK_RIGHT) { kbd_key_down(&sys->kbd, '2'); }
        else                          { kbd_key_up(&sys->kbd, '2'); }
        if (mask & ZX_JOYSTICK_DOWN)  { kbd_key_down(&sys->kbd, '3'); }
        else                          { kbd_key_up(&sys->kbd, '3'); }
        if (mask & ZX_JOYSTICK_UP)    { kbd_key_down(&sys->kbd, '4'); }
        else                          { kbd_key_up(&sys->kbd, '4'); }
    }
    else if (sys->joystick_type == ZX_JOYSTICKTYPE_SINCLAIR_2) {
        if (mask & ZX_JOYSTICK_BTN)   { kbd_key_down(&sys->kbd, '0'); }
        else                          { kbd_key_up(&sys->kbd, '0'); }
        if (mask & ZX_JOYSTICK_LEFT)  { kbd_key_down(&sys->kbd, '6'); }
        else                          { kbd_key_up(&sys->kbd, '6'); }
        if (mask & ZX_JOYSTICK_RIGHT) { kbd_key_down(&sys->kbd, '7'); }
        else                          { kbd_key_up(&sys->kbd, '7'); }
        if (mask & ZX_JOYSTICK_DOWN)  { kbd_key_down(&sys->kbd, '8'); }
        else                          { kbd_key_up(&sys->kbd, '8'); }
        if (mask & ZX_JOYSTICK_UP)    { kbd_key_down(&sys->kbd, '9'); }
        else                          { kbd_key_up(&sys->kbd, '9'); }
    }
    else if (sys->joystick_type == ZX_JOYSTICKTYPE_CURSOR) {
        if (mask & ZX_JOYSTICK_BTN)   { kbd_key_down(&sys->kbd, '0'); }
        else                          { kbd_key_up(&sys->kbd, '0'); }
        if (mask & ZX_JOYSTICK_LEFT)  { kbd_key_down(&sys->kbd, '5'); }
        else                          { kbd_key_up(&sys->kbd, '5'); }
        if (mask & ZX_JOYSTICK_RIGHT) { kbd_key_down(&sys->kbd, '8'); }
        else                          { kbd_key_up(&sys->kbd, '8'); }
        if (mask & ZX_JOYSTICK_DOWN)  { kbd_key_down(&sys->kbd, '6'); }
        else                          { kbd_key_up(&sys->kbd, '6'); }
        if (mask & ZX_JOYSTICK_UP)    { kbd_key_down(&sys->kbd, '7'); }
        else                          { kbd_key_up(&sys->kbd, '7'); }
    }
    else {
        sys->joy_joymask = mask;
    }
}

void zx_set_kempston_mouse_enabled(zx_t* sys, bool enabled) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->kempston_mouse_enabled = enabled;
}

void zx_set_amx_mouse_enabled(zx_t* sys, bool enabled) {
    CHIPS_ASSERT(sys && sys->valid);
    if (sys->amx_mouse_enabled != enabled) {
        _zx_amx_reset(sys);
    }
    sys->amx_mouse_enabled = enabled;
}

void zx_mouse(zx_t* sys, uint8_t x, uint8_t y, uint8_t buttons) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->mouse_x = x;
    sys->mouse_y = y;
    sys->mouse_buttons = buttons & 0x07u;
}

void zx_amx_mouse_move(zx_t* sys, int delta_x, int delta_y) {
    CHIPS_ASSERT(sys && sys->valid);
    if (!sys->amx_mouse_enabled) {
        return;
    }

    while (delta_x != 0 || delta_y != 0) {
        if (delta_x != 0) {
            const uint8_t event = delta_x > 0
                ? _ZX_AMX_X_RIGHT
                : _ZX_AMX_X_LEFT;
            if (sys->amx_interrupt_enabled_x &&
                !_zx_amx_queue_event(sys, event)) {
                break;
            }
            delta_x += delta_x > 0 ? -1 : 1;
        }
        if (delta_y != 0) {
            const uint8_t event = delta_y > 0
                ? _ZX_AMX_Y_UP
                : _ZX_AMX_Y_DOWN;
            if (sys->amx_interrupt_enabled_y &&
                !_zx_amx_queue_event(sys, event)) {
                break;
            }
            delta_y += delta_y > 0 ? -1 : 1;
        }
    }
}

void zx_set_expansion_audio(zx_t* sys, bool fuller_audio, bool specdrum, bool covox) {
    CHIPS_ASSERT(sys && sys->valid);
    if (sys->type == ZX_TYPE_48K && fuller_audio != sys->fuller_audio_enabled) {
        /* Fuller AY clock differs from the built-in half-CPU rate. */
        const int new_period = fuller_audio ? 1638190 : (int)sys->freq_hz / 2;
        if (sys->ay.sample_period != new_period) {
            sys->ay.sample_counter = (int)((int64_t)sys->ay.sample_counter *
                                           new_period / sys->ay.sample_period);
            sys->ay.sample_period = new_period;
            sys->ay_clock_accum = 0;
        }
    }
    sys->fuller_audio_enabled = fuller_audio;
    sys->specdrum_enabled = specdrum;
    sys->covox_enabled = covox;
}

void zx_set_uspeech_enabled(zx_t* sys, bool enabled) {
    CHIPS_ASSERT(sys && sys->valid);
    if (sys->uspeech_enabled == enabled) {
        return;
    }
    sys->uspeech_enabled = enabled;
    if (!enabled) {
        if (sys->uspeech_paged) {
            _zx_uspeech_unpage(sys);
        }
        sp0256_reset(&sys->speech);
        sys->speech_level_sum = 0.0f;
        sys->speech_level_count = 0;
        sys->speech_last_level = 0.0f;
    }
}

void zx_unpage_peripherals(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->multiface_nmi_ticks = 0;
    sys->pins &= ~Z80_NMI;
    if (sys->multiface_paged) {
        _zx_multiface_unpage(sys);
    }
    if (sys->interface1_paged) {
        _zx_interface1_unpage(sys);
    }
    _zx_beta_unpage(sys);
    if (sys->plusd_paged) {
        _zx_plusd_unpage(sys);
    }
    if (sys->disciple_paged) {
        _zx_disciple_unpage(sys);
    }
    sys->disciple_swapped = false;
    if (sys->didaktik_paged) {
        _zx_didaktik_unpage(sys);
    }
    /* Opus stays paged whenever enabled (it has no unpage operation). */
    if (sys->uspeech_paged) {
        _zx_uspeech_unpage(sys);
    }
}

void zx_set_multiface_enabled(zx_t* sys, bool enabled) {
    CHIPS_ASSERT(sys && sys->valid);
    if (!enabled && sys->multiface_paged) {
        _zx_multiface_unpage(sys);
    }
    sys->multiface_enabled = enabled;
    if (!enabled) {
        sys->multiface_software_lockout = false;
        sys->multiface_nmi_ticks = 0;
        sys->pins &= ~Z80_NMI;
    }
}

void zx_multiface_nmi(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    if (!sys->multiface_enabled || sys->multiface_red_button_disabled) {
        return;
    }
    sys->multiface_software_lockout = false;
    _zx_multiface_page(sys);
    sys->pins |= Z80_NMI;
    sys->multiface_nmi_ticks = 1;
}

void zx_set_tape_input(zx_t* sys, zx_tape_input_callback_t callback, void *user_data) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->tape_callback = callback;
    sys->tape_user_data = user_data;
}

void zx_set_tape_load_trap(zx_t* sys, zx_tape_load_trap_callback_t callback, void *user_data) {
    CHIPS_ASSERT(sys && sys->valid);
    sys->tape_load_trap = callback;
    sys->tape_user_data = user_data;
}

void zx_set_disk_callbacks(
    zx_t* sys,
    zx_disk_ready_callback_t ready,
    zx_disk_read_sector_callback_t read_sector,
    zx_disk_write_sector_callback_t write_sector,
    zx_disk_sector_id_callback_t sector_id,
    void *user_data)
{
    CHIPS_ASSERT(sys && sys->valid);
    sys->disk_ready = ready;
    sys->disk_read_sector = read_sector;
    sys->disk_write_sector = write_sector;
    sys->disk_sector_id = sector_id;
    sys->disk_user_data = user_data;
}

void zx_notify_disk_changed(zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    memset(&sys->plus3_fdc, 0, sizeof(sys->plus3_fdc));
}

/* Re-apply every currently paged peripheral overlay on top of a freshly
   built base map, in a fixed priority order. Every map rebuild (base
   mapper writes, device page/unpage) goes through this so paging one
   device in or out never silently drops another device's mapping. */
static void _zx_reapply_paged_overlays(zx_t* sys) {
    /* Interface 1 is applied first so a paged +D/DISCiPLE wins the
       0000h window: both page in on RST 08 fetches, and GDOS must
       see those fetches to intercept BASIC. */
    if (sys->interface1_paged) {
        _zx_interface1_page(sys);
    }
    if (sys->plusd_enabled && sys->plusd_paged) {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x2000, sys->plusd_rom);
        mem_map_ram(&sys->mem, 0, 0x2000, 0x2000, sys->plusd_ram);
    }
    if (sys->disciple_enabled && sys->disciple_paged) {
        if (sys->disciple_swapped) {
            mem_map_ram(&sys->mem, 0, 0x0000, 0x2000, sys->disciple_ram);
            mem_map_rom(&sys->mem, 0, 0x2000, 0x2000, sys->disciple_rom);
        } else {
            mem_map_rom(&sys->mem, 0, 0x0000, 0x2000, sys->disciple_rom);
            mem_map_ram(&sys->mem, 0, 0x2000, 0x2000, sys->disciple_ram);
        }
    }
    if (sys->didaktik_enabled && sys->didaktik_paged) {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x3800, sys->didaktik_rom);
        mem_map_ram(&sys->mem, 0, 0x3800, 0x0800, sys->didaktik_ram);
    }
    if (sys->opus_enabled && sys->opus_paged) {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x2000, sys->opus_rom);
        mem_map_ram(&sys->mem, 0, 0x2000, 0x0800, sys->opus_ram);
    }
    if (sys->beta_enabled && sys->beta_paged) {
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->beta_rom);
    }
    if (sys->multiface_paged) {
        _zx_multiface_page(sys);
    }
    if (sys->uspeech_paged) {
        _zx_uspeech_page(sys);
    }
}

static void _zx_init_memory_map(zx_t* sys) {
    mem_init(&sys->mem);
    if (sys->type == ZX_TYPE_128 ||
        sys->type == ZX_TYPE_PLUS2A ||
        sys->type == ZX_TYPE_PLUS3) {
        mem_map_ram(&sys->mem, 0, 0x4000, 0x4000, sys->ram[5]);
        mem_map_ram(&sys->mem, 0, 0x8000, 0x4000, sys->ram[2]);
        mem_map_ram(&sys->mem, 0, 0xC000, 0x4000, sys->ram[sys->last_mem_config & 7]);
        if (sys->type == ZX_TYPE_128)
            mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[(sys->last_mem_config >> 4) & 1]);
        else
            _zx_update_memory_map_plus3(sys);
    }
    else {
        mem_map_ram(&sys->mem, 0, 0x4000, 0x4000, sys->ram[0]);
        mem_map_ram(&sys->mem, 0, 0x8000, 0x4000, sys->ram[1]);
        mem_map_ram(&sys->mem, 0, 0xC000, 0x4000, sys->ram[2]);
        mem_map_rom(&sys->mem, 0, 0x0000, 0x4000, sys->rom[0]);
    }
    _zx_reapply_paged_overlays(sys);
}

static void _zx_plusd_page(zx_t* sys) {
    if (sys->plusd_enabled) {
        sys->plusd_paged = true;
        /* Rebuild even when already paged: another overlay (Interface 1
           mirrors its ROM over 0000h-3FFFh when it pages in) may have
           overwritten the map since the last page-in. */
        _zx_init_memory_map(sys);
    }
}

static void _zx_plusd_unpage(zx_t* sys) {
    if (sys->plusd_paged) {
        sys->plusd_paged = false;
        _zx_init_memory_map(sys);
    }
}

static void _zx_disciple_page(zx_t* sys) {
    if (sys->disciple_enabled) {
        sys->disciple_paged = true;
        _zx_init_memory_map(sys);
    }
}

static void _zx_disciple_unpage(zx_t* sys) {
    if (sys->disciple_paged) {
        sys->disciple_paged = false;
        _zx_init_memory_map(sys);
    }
}

static void _zx_beta_page(zx_t* sys) {
    if (sys->beta_enabled && !sys->beta_paged) {
        sys->beta_paged = true;
        /* Rebuild through the shared overlay pass so a paged
           Multiface/uSpeech keeps its priority over the TR-DOS ROM,
           as every other device's page-in does. */
        _zx_init_memory_map(sys);
    }
}

static void _zx_beta_unpage(zx_t* sys) {
    if (sys->beta_paged) {
        sys->beta_paged = false;
        /* Re-apply every other paged overlay (+D, DISCiPLE, Didaktik,
           Opus, uSpeech) instead of restoring only ROM/IF1/Multiface
           and silently unmapping the rest. */
        _zx_init_memory_map(sys);
    }
}

static void _zx_didaktik_page(zx_t* sys) {
    if (sys->didaktik_enabled && !sys->didaktik_paged) {
        sys->didaktik_paged = true;
        _zx_init_memory_map(sys);
    }
}

static void _zx_didaktik_unpage(zx_t* sys) {
    if (sys->didaktik_paged) {
        sys->didaktik_paged = false;
        _zx_init_memory_map(sys);
    }
}

static void _zx_init_keyboard_matrix(zx_t* sys) {
    // setup keyboard matrix
    kbd_init(&sys->kbd, 1);
    // caps-shift is column 0, line 0
    kbd_register_modifier(&sys->kbd, 0, 0, 0);
    // sym-shift is column 7, line 1
    kbd_register_modifier(&sys->kbd, 1, 7, 1);
    // alpha-numeric keys
    const char* keymap =
        /* no shift */
        " zxcv"         // A8       shift,z,x,c,v
        "asdfg"         // A9       a,s,d,f,g
        "qwert"         // A10      q,w,e,r,t
        "12345"         // A11      1,2,3,4,5
        "09876"         // A12      0,9,8,7,6
        "poiuy"         // A13      p,o,i,u,y
        " lkjh"         // A14      enter,l,k,j,h
        "  mnb"         // A15      space,symshift,m,n,b

        // shift
        " ZXCV"         // A8
        "ASDFG"         // A9
        "QWERT"         // A10
        "     "         // A11
        "     "         // A12
        "POIUY"         // A13
        " LKJH"         // A14
        "  MNB"         // A15

        // symshift
        " : ?/"         // A8
        "     "         // A9
        "   <>"         // A10
        "!@#$%"         // A11
        "_)('&"         // A12
        "\";   "        // A13
        " =+-^"         // A14
        "  .,*";        // A15
    for (int layer = 0; layer < 3; layer++) {
        for (int column = 0; column < 8; column++) {
            for (int line = 0; line < 5; line++) {
                const uint8_t c = keymap[layer*40 + column*5 + line];
                if (c != 0x20) {
                    kbd_register_key(&sys->kbd, c, column, line, (layer>0) ? (1<<(layer-1)) : 0);
                }
            }
        }
    }

    // special keys
    kbd_register_key(&sys->kbd, ' ', 7, 0, 0);  // Space
    kbd_register_key(&sys->kbd, 0x0F, 7, 1, 0); // SymShift
    kbd_register_key(&sys->kbd, 0x08, 3, 4, 1); // Cursor Left (Shift+5)
    kbd_register_key(&sys->kbd, 0x0A, 4, 4, 1); // Cursor Down (Shift+6)
    kbd_register_key(&sys->kbd, 0x0B, 4, 3, 1); // Cursor Up (Shift+7)
    kbd_register_key(&sys->kbd, 0x09, 4, 2, 1); // Cursor Right (Shift+8)
    kbd_register_key(&sys->kbd, 0x07, 3, 0, 1); // Edit (Shift+1)
    kbd_register_key(&sys->kbd, 0x0C, 4, 0, 1); // Delete (Shift+0)
    kbd_register_key(&sys->kbd, 0x0D, 6, 0, 0); // Enter
}

/*=== FILE LOADING ===========================================================*/

// ZX Z80 file format header (http://www.worldofspectrum.org/faq/reference/z80format.htm)
typedef struct {
    uint8_t A, F;
    uint8_t C, B;
    uint8_t L, H;
    uint8_t PC_l, PC_h;
    uint8_t SP_l, SP_h;
    uint8_t I, R;
    uint8_t flags0;
    uint8_t E, D;
    uint8_t C_, B_;
    uint8_t E_, D_;
    uint8_t L_, H_;
    uint8_t A_, F_;
    uint8_t IY_l, IY_h;
    uint8_t IX_l, IX_h;
    uint8_t EI;
    uint8_t IFF2;
    uint8_t flags1;
} _zx_z80_header;

typedef struct {
    uint8_t len_l;
    uint8_t len_h;
    uint8_t PC_l, PC_h;
    uint8_t hw_mode;
    uint8_t out_7ffd;
    uint8_t rom1;
    uint8_t flags;
    uint8_t out_fffd;
    uint8_t audio[16];
    uint8_t tlow_l;
    uint8_t tlow_h;
    uint8_t thigh;
    uint8_t spectator_flags;
    uint8_t mgt_rom_paged;
    uint8_t multiface_rom_paged;
    uint8_t rom_0000_1fff;
    uint8_t rom_2000_3fff;
    uint8_t joy_mapping[10];
    uint8_t kbd_mapping[10];
    uint8_t mgt_type;
    uint8_t disciple_button_state;
    uint8_t disciple_flags;
    uint8_t out_1ffd;
} _zx_z80_ext_header;

typedef struct {
    uint8_t len_l;
    uint8_t len_h;
    uint8_t page_nr;
} _zx_z80_page_header;

static bool _zx_overflow(const uint8_t* ptr, intptr_t num_bytes, const uint8_t* end_ptr) {
    return (ptr + num_bytes) > end_ptr;
}

typedef enum {
    _ZX_Z80_MACHINE_INVALID,
    _ZX_Z80_MACHINE_48K,
    _ZX_Z80_MACHINE_128K,
    _ZX_Z80_MACHINE_PLUS2,
    _ZX_Z80_MACHINE_PLUS2A,
    _ZX_Z80_MACHINE_PLUS3,
} _zx_z80_machine_type;

static _zx_z80_machine_type _zx_z80_machine(
    const _zx_z80_ext_header* ext_hdr,
    uint16_t ext_hdr_len)
{
    _zx_z80_machine_type machine = _ZX_Z80_MACHINE_INVALID;
    const uint8_t hw_mode = ext_hdr->hw_mode;
    if (ext_hdr_len == 23) {
        if (hw_mode <= 1) machine = _ZX_Z80_MACHINE_48K;
        else if (hw_mode == 3 || hw_mode == 4) machine = _ZX_Z80_MACHINE_128K;
    }
    else if (ext_hdr_len >= 54) {
        if (hw_mode == 0 || hw_mode == 1 || hw_mode == 3) machine = _ZX_Z80_MACHINE_48K;
        else if ((hw_mode >= 4 && hw_mode <= 6) || hw_mode == 9) machine = _ZX_Z80_MACHINE_128K;
    }
    if (hw_mode == 7 || hw_mode == 8) machine = _ZX_Z80_MACHINE_PLUS3;
    else if (hw_mode == 12) machine = _ZX_Z80_MACHINE_PLUS2;
    else if (hw_mode == 13) machine = _ZX_Z80_MACHINE_PLUS2A;

    if (ext_hdr->flags & 0x80) {
        if (machine == _ZX_Z80_MACHINE_128K) machine = _ZX_Z80_MACHINE_PLUS2;
        else if (machine == _ZX_Z80_MACHINE_PLUS3) machine = _ZX_Z80_MACHINE_PLUS2A;
    }
    return machine;
}

static bool _zx_z80_machine_compatible(zx_type_t type, _zx_z80_machine_type machine) {
    switch (machine) {
        case _ZX_Z80_MACHINE_48K:
            return type == ZX_TYPE_48K;
        case _ZX_Z80_MACHINE_128K:
        case _ZX_Z80_MACHINE_PLUS2:
            return type == ZX_TYPE_128;
        case _ZX_Z80_MACHINE_PLUS2A:
            return type == ZX_TYPE_PLUS2A;
        case _ZX_Z80_MACHINE_PLUS3:
            return type == ZX_TYPE_PLUS3;
        default:
            return false;
    }
}

static bool _zx_z80_expand(
    const uint8_t* src,
    size_t src_len,
    uint8_t* dst,
    size_t dst_len,
    bool require_end_marker)
{
    size_t src_pos = 0;
    size_t dst_pos = 0;
    bool found_end_marker = false;
    while (src_pos < src_len && dst_pos < dst_len) {
        if (require_end_marker && src_len - src_pos >= 4 &&
            src[src_pos] == 0 && src[src_pos + 1] == 0xED &&
            src[src_pos + 2] == 0xED && src[src_pos + 3] == 0) {
            src_pos += 4;
            found_end_marker = true;
            break;
        }
        if (src_len - src_pos >= 2 && src[src_pos] == 0xED && src[src_pos + 1] == 0xED) {
            uint8_t count;
            uint8_t value;
            if (src_len - src_pos < 4) return false;
            count = src[src_pos + 2];
            value = src[src_pos + 3];
            if (count == 0 || count > dst_len - dst_pos) return false;
            memset(dst + dst_pos, value, count);
            dst_pos += count;
            src_pos += 4;
        }
        else {
            dst[dst_pos++] = src[src_pos++];
        }
    }
    if (require_end_marker && !found_end_marker && src_len - src_pos >= 4 &&
        src[src_pos] == 0 && src[src_pos + 1] == 0xED &&
        src[src_pos + 2] == 0xED && src[src_pos + 3] == 0) {
        src_pos += 4;
        found_end_marker = true;
    }
    return dst_pos == dst_len && src_pos == src_len &&
        (!require_end_marker || found_end_marker);
}

bool zx_quickload(zx_t* sys, chips_range_t data) {
    CHIPS_ASSERT(data.ptr && (data.size > 0));
    const uint8_t* ptr = data.ptr;
    const uint8_t* end_ptr = ptr + data.size;
    if (_zx_overflow(ptr, sizeof(_zx_z80_header), end_ptr)) {
        return false;
    }
    const _zx_z80_header* hdr = (const _zx_z80_header*) ptr;
    // the .z80 format says byte 12 == 255 must be treated as 1
    const uint8_t flags0 = (hdr->flags0 == 0xFF) ? 1 : hdr->flags0;
    ptr += sizeof(_zx_z80_header);
    const _zx_z80_ext_header* ext_hdr = 0;
    uint16_t ext_hdr_len = 0;
    uint16_t pc = (hdr->PC_h<<8 | hdr->PC_l) & 0xFFFF;
    const bool is_version1 = 0 != pc;
    if (!is_version1) {
        if (_zx_overflow(ptr, 2, end_ptr)) {
            return false;
        }
        ext_hdr = (const _zx_z80_ext_header*) ptr;
        ext_hdr_len = (uint16_t)((ext_hdr->len_h<<8)|ext_hdr->len_l);
        if (ext_hdr_len < 23 || _zx_overflow(ptr, 2 + ext_hdr_len, end_ptr)) {
            return false;
        }
        ptr += 2 + ext_hdr_len;
        if (!_zx_z80_machine_compatible(
                sys->type, _zx_z80_machine(ext_hdr, ext_hdr_len))) {
            return false;
        }
    }
    else {
        if (sys->type != ZX_TYPE_48K) {
            return false;
        }
    }
    /* IM 3 does not exist; reject before any pages are decoded into RAM
       (the interrupt accept path has no IM3 case). Applies to v1 files
       too, which have no extended header. */
    if (hdr->flags1 != 0xFF && (hdr->flags1 & 3) == 3) {
        return false;
    }
    /* A snapshot load starts from the plain machine map: drop any
       peripheral ROM/RAM left paged by the previous session. */
    zx_unpage_peripherals(sys);
    /* Banks the file does not list start from zeroed RAM rather than
       leaking the previous session's contents (SNA/SZX loads require
       full bank sets), and video extensions start from their reset
       state: the .z80 format carries neither Timex nor ULAplus. */
    _zx_ulaplus_reset(sys);
    memset(sys->ram, 0, sizeof(sys->ram));
    if (is_version1) {
        const size_t src_len = (size_t)(end_ptr - ptr);
        if (flags0 & (1<<5)) {
            if (!_zx_z80_expand(ptr, src_len, sys->ram[0], 0xC000, true)) return false;
        }
        else {
            if (src_len != 0xC000) return false;
            memcpy(sys->ram[0], ptr, 0xC000);
        }
        ptr = end_ptr;
    }
    while (ptr < end_ptr) {
        const _zx_z80_page_header* phdr;
        uint16_t encoded_len;
        size_t src_len;
        int page_index;
        uint8_t* dst_ptr;
        if (_zx_overflow(ptr, sizeof(_zx_z80_page_header), end_ptr)) return false;
        phdr = (const _zx_z80_page_header*)ptr;
        ptr += sizeof(_zx_z80_page_header);
        encoded_len = (uint16_t)((phdr->len_h<<8)|phdr->len_l);
        src_len = encoded_len == 0xFFFF ? 0x4000 : encoded_len;
        if (_zx_overflow(ptr, (intptr_t)src_len, end_ptr)) return false;

        page_index = phdr->page_nr - 3;
        if (sys->type == ZX_TYPE_48K && page_index == 5) page_index = 0;
        if (page_index < 0 || page_index > 7) page_index = -1;
        dst_ptr = page_index < 0 ? sys->junk : sys->ram[page_index];
        if (encoded_len == 0xFFFF) memcpy(dst_ptr, ptr, 0x4000);
        else if (!_zx_z80_expand(ptr, src_len, dst_ptr, 0x4000, false)) return false;
        ptr += src_len;
    }

    // start loaded image
    z80_reset(&sys->cpu);
    sys->cpu.a = hdr->A; sys->cpu.f = hdr->F;
    sys->cpu.b = hdr->B; sys->cpu.c = hdr->C;
    sys->cpu.d = hdr->D; sys->cpu.e = hdr->E;
    sys->cpu.h = hdr->H; sys->cpu.l = hdr->L;
    sys->cpu.ix = (hdr->IX_h<<8)|hdr->IX_l;
    sys->cpu.iy = (hdr->IY_h<<8)|hdr->IY_l;
    sys->cpu.af2 = (hdr->A_<<8)|hdr->F_;
    sys->cpu.bc2 = (hdr->B_<<8)|hdr->C_;
    sys->cpu.de2 = (hdr->D_<<8)|hdr->E_;
    sys->cpu.hl2 = (hdr->H_<<8)|hdr->L_;
    sys->cpu.sp = (hdr->SP_h<<8)|hdr->SP_l;
    sys->cpu.i = hdr->I;
    sys->cpu.r = (hdr->R & 0x7F) | ((flags0 & 1)<<7);
    sys->cpu.iff2 = (hdr->IFF2 != 0);
    sys->cpu.iff1 = (hdr->EI != 0);
    if (hdr->flags1 != 0xFF) {
        sys->cpu.im = hdr->flags1 & 3;
    }
    else {
        sys->cpu.im = 1;
    }
    if (ext_hdr) {
        sys->pins = z80_prefetch(&sys->cpu, (ext_hdr->PC_h<<8)|ext_hdr->PC_l);
        if (sys->type != ZX_TYPE_48K) {
            ay38910_reset(&sys->ay);
            for (uint8_t i = 0; i < AY38910_NUM_REGISTERS; i++) {
                ay38910_set_register(&sys->ay, i, ext_hdr->audio[i]);
            }
            ay38910_set_addr_latch(&sys->ay, (uint8_t)(ext_hdr->out_fffd & 0x0F));
            sys->memory_paging_disabled = false;
            if (sys->type == ZX_TYPE_128) {
                _zx_update_memory_map_zx128(sys, ext_hdr->out_7ffd);
            }
            else {
                sys->last_mem_config = ext_hdr->out_7ffd;
                sys->last_plus3_mem_config = ext_hdr_len >= 55 ? ext_hdr->out_1ffd : 0;
                sys->display_ram_bank = (ext_hdr->out_7ffd & (1<<3)) ? 7 : 5;
                _zx_update_memory_map_plus3(sys);
                sys->memory_paging_disabled = (ext_hdr->out_7ffd & (1<<5)) != 0;
            }
        }
        if (ext_hdr_len >= 28) {
            /* Resume the frame at the saved phase (tlow/thigh fields);
               clamp into this model's frame. */
            const uint32_t total = (uint32_t)sys->frame_scan_lines *
                                   (uint32_t)sys->scanline_period;
            uint32_t tstate = (uint32_t)ext_hdr->tlow_l |
                              ((uint32_t)ext_hdr->tlow_h << 8) |
                              ((uint32_t)ext_hdr->thigh << 16);
            if (total != 0 && tstate >= total) {
                tstate %= total;
            }
            sys->frame_tstate = tstate;
            sys->scanline_y = (int)(tstate / (uint32_t)sys->scanline_period);
            sys->scanline_counter = sys->scanline_period -
                (int)(tstate % (uint32_t)sys->scanline_period);
            sys->int_counter = 0;
        }
    }
    else {
        sys->pins = z80_prefetch(&sys->cpu, (hdr->PC_h<<8)|hdr->PC_l);
    }
    sys->border_color = (flags0>>1) & 7;
    return true;
}

uint32_t zx_display_color(const zx_t* sys, int y, uint8_t color_index) {
    CHIPS_ASSERT(sys && sys->valid);
    CHIPS_ASSERT((y >= 0) && (y < ZX_FRAMEBUFFER_HEIGHT));
    if (sys->ulaplus_scanline_enabled[y]) {
        return sys->ulaplus_colors[color_index];
    }
    return _zx_standard_palette[color_index & 0x0F];
}

int zx_display_width(const zx_t* sys) {
    CHIPS_ASSERT(sys && sys->valid);
    for (int y = 0; y < ZX_DISPLAY_HEIGHT; ++y) {
        if (sys->hires_scanline[y]) {
            return ZX_HIRES_DISPLAY_WIDTH;
        }
    }
    return ZX_DISPLAY_WIDTH;
}

chips_display_info_t zx_display_info(zx_t* sys) {
    const chips_display_info_t res = {
        .frame = {
            .dim = {
                .width = ZX_FRAMEBUFFER_WIDTH,
                .height = ZX_FRAMEBUFFER_HEIGHT,
            },
            .buffer = {
                .ptr = sys ? sys->fb : 0,
                .size = ZX_FRAMEBUFFER_SIZE_BYTES,
            },
            .bytes_per_pixel = 1,
        },
        .screen = {
            .x = 0,
            .y = 0,
            .width = sys ? zx_display_width(sys) : ZX_DISPLAY_WIDTH,
            .height = ZX_DISPLAY_HEIGHT,
        },
        .palette = {
            .ptr = (void*)_zx_standard_palette,
            .size = sizeof(_zx_standard_palette),
        }
    };
    CHIPS_ASSERT(((sys == 0) && (res.frame.buffer.ptr == 0)) || ((sys != 0) && (res.frame.buffer.ptr != 0)));
    return res;
}

uint32_t zx_save_snapshot(zx_t* sys, zx_t* dst) {
    CHIPS_ASSERT(sys && dst);
    *dst = *sys;
    dst->tape_callback = 0;
    dst->tape_load_trap = 0;
    dst->tape_user_data = 0;
    dst->disk_ready = 0;
    dst->disk_read_sector = 0;
    dst->disk_write_sector = 0;
    dst->disk_sector_id = 0;
    dst->disk_format_track = 0;
    dst->tape_output = 0;
    dst->interface1_link_read = 0;
    dst->interface1_link_write = 0;
    dst->interface1_link_data = 0;
    dst->microdrive_raw_flags = 0;
    dst->microdrive_raw_write = 0;
    dst->disk_user_data = 0;
    dst->microdrive_ready = 0;
    dst->microdrive_write_protected = 0;
    dst->microdrive_length = 0;
    dst->microdrive_read = 0;
    dst->microdrive_write = 0;
    dst->microdrive_user_data = 0;
    dst->plusd_port_in = 0;
    dst->plusd_port_out = 0;
    dst->plusd_user_data = 0;
    dst->plusd_printer_write = 0;
    dst->disciple_port_in = 0;
    dst->disciple_port_out = 0;
    dst->disciple_user_data = 0;
    dst->disciple_printer_write = 0;
    dst->beta_port_in = 0;
    dst->beta_port_out = 0;
    dst->beta_user_data = 0;
    dst->didaktik_port_in = 0;
    dst->didaktik_port_out = 0;
    dst->didaktik_user_data = 0;
    dst->opus_memory_read = 0;
    dst->opus_memory_write = 0;
    dst->opus_user_data = 0;
    dst->printer_write = 0;
    dst->printer_user_data = 0;
    /* Host NEXTREG callbacks must not be persisted either. */
    dst->cpu.z80n_nextreg_write = 0;
    dst->cpu.z80n_user_data = 0;
    dst->cpu.z80n_enabled = false;
    /* External ROM/RAM devices (PlusD, Disciple, Beta, Didaktik, Opus)
       point into frontend-owned buffers outside this struct, so their
       memory pages cannot be serialised as offsets. Drop them from the
       saved copy and rebuild its map from internal pages only; the live
       machine keeps its configuration (restored again on load). */
    dst->plusd_paged = false;
    dst->disciple_paged = false;
    dst->disciple_swapped = false;
    dst->beta_paged = false;
    dst->didaktik_paged = false;
    dst->opus_paged = false;
    dst->plusd_rom = 0;
    dst->plusd_ram = 0;
    dst->disciple_rom = 0;
    dst->disciple_ram = 0;
    dst->beta_rom = 0;
    dst->didaktik_rom = 0;
    dst->didaktik_ram = 0;
    dst->opus_rom = 0;
    dst->opus_ram = 0;
    _zx_init_memory_map(dst);
    chips_debug_snapshot_onsave(&dst->debug);
    chips_audio_callback_snapshot_onsave(&dst->audio.callback);
    ay38910_snapshot_onsave(&dst->ay);
    /* The map was just rebuilt inside dst, so its page pointers are
       relative to dst, not to the live machine. */
    mem_snapshot_onsave(&dst->mem, dst);
    return ZX_SNAPSHOT_VERSION;
}

bool zx_load_snapshot(zx_t* sys, uint32_t version, zx_t* src) {
    CHIPS_ASSERT(sys && src);
    if (version != ZX_SNAPSHOT_VERSION) {
        return false;
    }
    static zx_t im;
    im = *src;
    im.tape_callback = sys->tape_callback;
    im.tape_load_trap = sys->tape_load_trap;
    im.tape_user_data = sys->tape_user_data;
    im.disk_ready = sys->disk_ready;
    im.disk_read_sector = sys->disk_read_sector;
    im.disk_write_sector = sys->disk_write_sector;
    im.disk_sector_id = sys->disk_sector_id;
    im.disk_format_track = sys->disk_format_track;
    im.tape_output = sys->tape_output;
    im.interface1_link_read = sys->interface1_link_read;
    im.interface1_link_write = sys->interface1_link_write;
    im.interface1_link_data = sys->interface1_link_data;
    im.microdrive_raw_flags = sys->microdrive_raw_flags;
    im.microdrive_raw_write = sys->microdrive_raw_write;
    im.disk_user_data = sys->disk_user_data;
    im.microdrive_ready = sys->microdrive_ready;
    im.microdrive_write_protected = sys->microdrive_write_protected;
    im.microdrive_length = sys->microdrive_length;
    im.microdrive_read = sys->microdrive_read;
    im.microdrive_write = sys->microdrive_write;
    im.microdrive_user_data = sys->microdrive_user_data;
    im.plusd_port_in = sys->plusd_port_in;
    im.plusd_port_out = sys->plusd_port_out;
    im.plusd_user_data = sys->plusd_user_data;
    im.plusd_printer_write = sys->plusd_printer_write;
    im.disciple_port_in = sys->disciple_port_in;
    im.disciple_port_out = sys->disciple_port_out;
    im.disciple_user_data = sys->disciple_user_data;
    im.disciple_printer_write = sys->disciple_printer_write;
    im.beta_port_in = sys->beta_port_in;
    im.beta_port_out = sys->beta_port_out;
    im.beta_user_data = sys->beta_user_data;
    im.didaktik_port_in = sys->didaktik_port_in;
    im.didaktik_port_out = sys->didaktik_port_out;
    im.didaktik_user_data = sys->didaktik_user_data;
    im.opus_memory_read = sys->opus_memory_read;
    im.opus_memory_write = sys->opus_memory_write;
    im.opus_user_data = sys->opus_user_data;
    im.printer_write = sys->printer_write;
    im.printer_user_data = sys->printer_user_data;
    im.cpu.z80n_nextreg_write = sys->cpu.z80n_nextreg_write;
    im.cpu.z80n_user_data = sys->cpu.z80n_user_data;
    im.cpu.z80n_enabled = sys->cpu.z80n_enabled;
    /* External device configuration stays with the live machine; only
       its paged state (cleared on save) comes from the snapshot. */
    im.plusd_enabled = sys->plusd_enabled;
    im.disciple_enabled = sys->disciple_enabled;
    im.beta_enabled = sys->beta_enabled;
    im.didaktik_enabled = sys->didaktik_enabled;
    im.opus_enabled = sys->opus_enabled;
    im.plusd_rom = sys->plusd_rom;
    im.plusd_ram = sys->plusd_ram;
    im.disciple_rom = sys->disciple_rom;
    im.disciple_ram = sys->disciple_ram;
    im.beta_rom = sys->beta_rom;
    im.didaktik_rom = sys->didaktik_rom;
    im.didaktik_ram = sys->didaktik_ram;
    im.opus_rom = sys->opus_rom;
    im.opus_ram = sys->opus_ram;
    chips_debug_snapshot_onload(&im.debug, &sys->debug);
    chips_audio_callback_snapshot_onload(&im.audio.callback, &sys->audio.callback);
    ay38910_snapshot_onload(&im.ay, &sys->ay);
    mem_snapshot_onload(&im.mem, sys);
    /* Clamp index/count fields before they can be used as array indices
       or loop bounds: a corrupt same-version state must not be able to
       drive execution out of bounds. */
    if (im.display_ram_bank > 7) {
        im.display_ram_bank = im.type == ZX_TYPE_48K ? 0 : 5;
    }
    if (im.audio.num_samples < 1 || im.audio.num_samples > ZX_MAX_AUDIO_SAMPLES) {
        im.audio.num_samples = ZX_DEFAULT_AUDIO_SAMPLES;
    }
    if (im.audio.sample_pos < 0 || im.audio.sample_pos >= im.audio.num_samples) {
        im.audio.sample_pos = 0;
    }
    if (im.cpu.im > 2) {
        im.cpu.im = 1;
    }
    if (im.cpu.hlx_idx > 2) {
        im.cpu.hlx_idx = 0;
    }
    /* Legitimate in-flight fetch steps run to 1708 (the NMI response
       sequence); only steps beyond that are corrupt and need the
       prefetch fallback. */
    if (im.cpu.step > 1708) {
        im.pins = z80_prefetch(&im.cpu, im.cpu.pc);
    }
    if (im.plus3_fdc.transfer_size > sizeof(im.plus3_fdc.transfer)) {
        im.plus3_fdc.transfer_size = sizeof(im.plus3_fdc.transfer);
    }
    if (im.plus3_fdc.transfer_pos > im.plus3_fdc.transfer_size) {
        im.plus3_fdc.transfer_pos = im.plus3_fdc.transfer_size;
    }
    if (im.plus3_fdc.result_count > sizeof(im.plus3_fdc.results) /
                                    sizeof(im.plus3_fdc.results[0])) {
        im.plus3_fdc.result_count = (uint8_t)(sizeof(im.plus3_fdc.results) /
                                              sizeof(im.plus3_fdc.results[0]));
    }
    if (im.plus3_fdc.result_index > im.plus3_fdc.result_count) {
        im.plus3_fdc.result_index = 0;
    }
    im.plus3_fdc.last_drive &= 3;
    if (im.ulaplus_line_event_count > ZX_ULAPLUS_MAX_SCANLINE_EVENTS) {
        im.ulaplus_line_event_count = ZX_ULAPLUS_MAX_SCANLINE_EVENTS;
    }
    if (im.scanline_counter < 1 || im.scanline_counter > im.scanline_period) {
        im.scanline_counter = im.scanline_period;
    }
    im.amx_event_head %= ZX_AMX_MOUSE_QUEUE_SIZE;
    im.amx_event_tail %= ZX_AMX_MOUSE_QUEUE_SIZE;
    if (im.amx_event_count > ZX_AMX_MOUSE_QUEUE_SIZE) {
        im.amx_event_count = ZX_AMX_MOUSE_QUEUE_SIZE;
    }
    *sys = im;
    return true;
}

#endif // CHIPS_IMPL
