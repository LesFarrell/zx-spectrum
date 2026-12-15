#ifndef NEXT_MACHINE_H
#define NEXT_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chips/chips_common.h"
#include "chips/z80.h"
#include "chips/kbd.h"
#include "chips/beeper.h"
#include "chips/ay38910.h"
#include "next_copper.h"
#include "next_dma.h"
#include "next_sd.h"
#include "next_sprite.h"
#include "next_rtc.h"
#include "next_wifi.h"

enum {
    NEXT_ADDRESS_SPACE_SIZE = 0x10000,
    NEXT_MMU_SLOT_SIZE = 0x2000,
    NEXT_MMU_SLOT_COUNT = 8,
    NEXT_RAM_PAGE_COUNT = 256,
    NEXT_RAM_SIZE = NEXT_RAM_PAGE_COUNT * NEXT_MMU_SLOT_SIZE,
    NEXT_ROM_SIZE = 0x10000,
    NEXT_BOOT_ROM_SIZE = 0x2000,
    NEXT_MULTIFACE_SIZE = 0x4000,
    NEXT_REG_COUNT = 256,
    NEXT_NEX_HEADER_SIZE = 512,
    NEXT_NEX_PALETTE_SIZE = 512,
    NEXT_NEX_BANK_SIZE = 0x4000,
    NEXT_NEX_BANK_COUNT = 112,
    NEXT_COPPER_SIZE = 2048,
    NEXT_DISPLAY_MAX_WIDTH = 640,
    NEXT_DISPLAY_HEIGHT = 256,
    NEXT_FRAME_TSTATES = 69888,
    NEXT_TILEMAP_MAX_WIDTH = 640,
    NEXT_AUDIO_MAX_SAMPLES = 1024
};

typedef enum NextNexVersion {
    NEXT_NEX_VERSION_1_0 = 0,
    NEXT_NEX_VERSION_1_1,
    NEXT_NEX_VERSION_1_2,
    NEXT_NEX_VERSION_1_3
} NextNexVersion;

typedef struct NextNexLoadResult {
    NextNexVersion version;
    uint16_t stack_pointer;
    uint16_t program_counter;
    uint16_t file_handle_address;
    uint8_t entry_bank;
    uint8_t border_color;
    uint8_t banks_loaded;
    bool preserve_nextregs;
    bool runnable;
    size_t appended_data_offset;
} NextNexLoadResult;

/* The Next is deliberately a separate machine from the classic Spectrum
   wrapper. Its 2 MB RAM, MMU, registers, ROMs and media lifetime do not alter
   zx_t or the snapshot layout used by the Sinclair models. */
typedef struct NextCtcChannel {
    uint16_t count;
    uint16_t constant;
    uint8_t control;
    uint8_t prescaler;
    bool awaiting_constant;
    bool awaiting_trigger;
    bool running;
    bool trigger_high;
} NextCtcChannel;

typedef struct NextUlaCell {
    uint8_t pixels[2];
    uint8_t attributes[2];
    uint8_t scroll;
    uint8_t timex;
    uint8_t column, row;
    bool shadow;
} NextUlaCell;

typedef struct NextMachine {
    z80_t cpu;
    kbd_t keyboard;
    beeper_t beeper;
    ay38910_t ay[3];
    uint64_t cpu_pins;
    uint64_t ticks;
    uint64_t tape_ticks; /* Monotonic 3.5 MHz clock, including DMA stalls. */
    bool (*tape_input)(void *user_data, uint64_t ticks);
    void (*tape_output)(void *user_data, bool level, uint64_t ticks);
    bool mic_level;
    void *tape_user_data;
    bool (*tape_load_trap)(void *user_data, struct NextMachine *machine);
    uint64_t frame_count;
    uint32_t frame_tstate;
    unsigned raster_subcycle;
    unsigned raster_dots;
    unsigned raster_lines;
    unsigned raster_paper_row;
    unsigned raster_timing;
    unsigned ula_fetch_clock, ula_fetch_index, ula_fetch_phase;
    unsigned ula_float_clock;
    uint8_t ula_float_byte;
    NextUlaCell ula_cells[2][32];
    unsigned raster_irq_dot;
    int int_counter;
    uint64_t line_int_offset_tstates;
    bool line_int_pending;
    uint8_t raster_pending; /* Hardware IM2 requests, bits 1:0 = line, ULA. */
    uint32_t pi_gpio_inputs, pi_gpio_driven;
    /* Pi-header I2S slave decoder (FPGA i2s_receive/i2s_transmit): raw
       unsigned-10 channel levels (centre 512), 13-bit shift register. */
    uint16_t pi_i2s_raw_l, pi_i2s_raw_r;
    uint16_t pi_i2s_shift;
    uint16_t pi_i2s_tx_shift;
    int16_t pi_i2s_tx_l, pi_i2s_tx_r;
    uint8_t pi_i2s_count;
    uint8_t pi_i2s_low2;
    bool pi_i2s_ws_d, pi_i2s_wsp_e, pi_i2s_have_ws, pi_i2s_sck_prev;
    bool pi_fe_ear;
    uint8_t uart_int_pending;
    uint8_t uart_int_levels;
    uint64_t uart_int_until;
    NextCtcChannel ctc[4];
    uint8_t ctc_clocked;
    uint8_t ctc_output;
    uint8_t ctc_pending;
    uint64_t ctc_int_until;
    uint16_t im2_in_service;
    bool frame_int_disabled;
    int cpu_speed_multiplier;
    int audio_cpu_divider;
    int ay_clock_divider;
    chips_audio_callback_t audio_callback;
    /* Audio is delivered as interleaved left/right pairs; audio_num_samples
       counts stereo frames per callback. */
    int audio_num_samples;
    int audio_sample_pos;
    float audio_samples[NEXT_AUDIO_MAX_SAMPLES];
    float audio_ay_left;
    float audio_ay_right;
    int audio_ay_count;
    /* Current AY stereo level, refreshed when tone state or registers change. */
    float audio_ay_level_left;
    float audio_ay_level_right;
    bool audio_ay_dirty;
    float audio_dc_in[2];
    float audio_dc_out[2];
    uint8_t selected_ay;
    uint8_t ay_pan[3];
    uint8_t dac[4];
    NextDma dma;
    NextCopper copper_state;
    int copper_debt;
    unsigned raster_span_start;
    unsigned raster_line_offset;
    bool raster_wide_frame;
    NextSpriteEngine sprites;
    NextSdCard sd_card;
    NextSdCard sd_card_2;
    uint8_t sd_chip_select;
    uint8_t pi_spi_mosi;
    /* Optional byte exchange with a Pi header SPI peripheral (CE0 or CE1). */
    uint8_t (*pi_spi_exchange)(void *user_data, unsigned chip, uint8_t data);
    void *pi_spi_user_data;
    uint8_t contention_wait, ula_bus_latch;
    bool ula_contention_disabled;
    NextRtc rtc;
    NextWifi *wifi;
    uint8_t *ram;
    uint8_t rom[NEXT_ROM_SIZE];
    uint8_t divmmc_rom[NEXT_BOOT_ROM_SIZE];
    uint8_t divmmc_ram[16 * NEXT_BOOT_ROM_SIZE];
    uint8_t alt_rom[2][NEXT_NEX_BANK_SIZE];
    uint8_t sram_divmmc_upper[NEXT_BOOT_ROM_SIZE];
    /* 8K Multiface ROM followed by its 8K RAM (SRAM config page 5). */
    uint8_t multiface_mem[NEXT_MULTIFACE_SIZE];
    uint8_t loader_rom[NEXT_BOOT_ROM_SIZE];
    bool rom_loaded;
    bool loader_rom_loaded;
    bool loader_active;
    bool config_mode;
    uint8_t config_page;
    bool divmmc_automap;
    bool divmmc_automap_pending;
    bool divmmc_nmi_active;
    bool nmi_ack_pending;
    uint64_t m1_button_until, drive_button_until;
    uint8_t divmmc_control;
    bool multiface_paged;
    bool multiface_nmi_active;
    bool multiface_invisible;
    bool nmi_request;
    bool last_m1_ed_prefix;
    bool nmi_stackless_retn;
    uint8_t nmi_retn_reads;
    uint8_t nmi_write_count;
    uint16_t nmi_write_address[2];
    uint8_t nmi_write_old_value[2];

    uint8_t mmu[NEXT_MMU_SLOT_COUNT];
    uint8_t nextregs[NEXT_REG_COUNT];
    uint8_t selected_nextreg;
    uint8_t reset_type;
    uint8_t rom_bank;
    uint8_t port_7ffd;
    uint8_t port_1ffd;
    uint8_t port_dffd;
    uint8_t timex_video_mode;
    bool paging_locked;
    uint8_t layer2_control;
    uint8_t layer2_map_control;
    uint8_t layer2_map_offset;
    uint8_t border_color;
    uint16_t joystick_mask[2];
    uint8_t joystick_keys[2][12];
    uint8_t mouse_x, mouse_y, mouse_buttons, mouse_wheel;
    int mouse_x_remainder, mouse_y_remainder;
    uint8_t palette[NEXT_NEX_PALETTE_SIZE];
    uint16_t hw_palette[8][256];
    uint8_t hw_palette_priority[8][256];
    uint8_t palette_index;
    uint8_t palette_latch;
    bool palette_second_write;
    uint8_t copper[NEXT_COPPER_SIZE];
    uint8_t sprite_clip[4];
    uint8_t sprite_clip_index;
    uint8_t layer2_clip[4];
    uint8_t layer2_clip_index;
    uint8_t ula_clip[4];
    uint8_t ula_clip_index;
    int tilemap_scroll_x;
    int tilemap_scroll_y;
    uint8_t tilemap_clip[4];
    uint8_t tilemap_clip_index;

    /* Optional per-tick debugger hook, matching the classic core's. When
       *stopped becomes true the exec functions return early. */
    chips_debug_t debug;
    uint16_t initial_pc;
    uint16_t initial_sp;
    uint32_t *framebuffer;
    int framebuffer_width;
    bool initialized;
} NextMachine;

/* Process-local checkpoints. Only restore trusted captures from this build. */
typedef struct NextState NextState;
size_t next_state_size(void);
bool next_state_thumbnail(const NextState *state, uint32_t pixels[50 * 40]);
bool next_state_capture(const NextMachine *machine, NextState *state);
bool next_state_restore(NextMachine *machine, const NextState *state);
bool next_state_has_sd(const NextState *state);
#ifndef NDEBUG
/* Test support: corrupt a captured field so restore validation can be
   exercised. Compiled out of release builds. */
typedef enum NextStateTestField {
    NEXT_STATE_TEST_RASTER_DOTS,
    NEXT_STATE_TEST_ROM_BANK,
    NEXT_STATE_TEST_DMA_PENDING_COUNT,
    NEXT_STATE_TEST_SD_COMMAND_LENGTH,
    NEXT_STATE_TEST_COPPER_PC,
    NEXT_STATE_TEST_PI_I2S_COUNT
} NextStateTestField;
void next_state_test_set_field(NextState *state, int field, uint32_t value);
#endif
bool next_machine_init(
    NextMachine *machine,
    char *error_buffer,
    size_t error_buffer_size
);
bool next_machine_load_loader_rom_data(
    NextMachine *machine,
    const uint8_t *loader_rom,
    size_t loader_rom_size,
    char *error_buffer,
    size_t error_buffer_size
);
void next_machine_discard(NextMachine *machine);
void next_machine_reset(NextMachine *machine);
/* Set external GPIO levels for pins currently configured as inputs. */
void next_machine_set_pi_inputs(NextMachine *machine, uint32_t mask, uint32_t levels);
void next_machine_press_nmi(NextMachine *machine);
void next_machine_press_drive(NextMachine *machine);
void next_machine_configure_audio(
    NextMachine *machine,
    chips_audio_callback_t callback,
    int sample_rate,
    int num_samples,
    float beeper_volume,
    float ay_volume
);

bool next_machine_load_rom_data(
    NextMachine *machine,
    const uint8_t *rom,
    size_t rom_size,
    const uint8_t *boot_rom,
    size_t boot_rom_size,
    char *error_buffer,
    size_t error_buffer_size
);
bool next_machine_open_sd_image(
    NextMachine *machine,
    const char *path,
    bool writable,
    char *error_buffer,
    size_t error_buffer_size
);

uint8_t next_machine_dma_wait(const NextMachine *machine, uint16_t address, bool is_write);
uint8_t next_machine_read_memory(const NextMachine *machine, uint16_t address);
uint8_t next_machine_read_sram(NextMachine *machine, uint32_t address);
void next_machine_write_sram(NextMachine *machine, uint32_t address, uint8_t value);
void next_machine_write_memory(NextMachine *machine, uint16_t address, uint8_t value);
uint8_t next_machine_read_nextreg(const NextMachine *machine, uint8_t reg);
void next_machine_write_nextreg(NextMachine *machine, uint8_t reg, uint8_t value);
uint8_t next_machine_read_port(NextMachine *machine, uint16_t port);
void next_machine_write_port(NextMachine *machine, uint16_t port, uint8_t value);
void next_machine_exec_frame(NextMachine *machine);
double next_machine_frame_duration_ms(const NextMachine *machine);
uint32_t next_machine_base_clock_hz(const NextMachine *machine);
void next_machine_render_frame(NextMachine *machine);
void next_machine_key_down(NextMachine *machine, int key_code);
void next_machine_key_up(NextMachine *machine, int key_code);
void next_machine_set_joystick_mask(NextMachine *machine, unsigned port, uint16_t mask);
void next_machine_move_mouse(NextMachine *machine, int dx, int dy);
void next_machine_set_mouse_buttons(NextMachine *machine, uint8_t buttons);
void next_machine_scroll_mouse(NextMachine *machine, int steps);
void next_machine_set_host_networking(NextMachine *machine, bool enabled);
bool next_machine_host_networking_enabled(const NextMachine *machine);

bool next_machine_load_nex_data(
    NextMachine *machine,
    const uint8_t *data,
    size_t data_size,
    NextNexLoadResult *result,
    char *error_buffer,
    size_t error_buffer_size
);

bool next_machine_load_snx_data(
    NextMachine *machine,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size
);

#endif
