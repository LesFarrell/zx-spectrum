/* Native, versioned Next checkpoints. Host bindings never cross the boundary.
   This file is included by next_machine.c to share the SRAM layout. */
struct NextState {
    uint32_t version;
    bool mounted[2];
    NextUartState uart;
    bool esp_bootloader;
    NextMachine core;
    uint8_t memory[NEXT_RUNTIME_BYTES];
    uint32_t pixels[NEXT_DISPLAY_MAX_WIDTH * NEXT_DISPLAY_HEIGHT];
};

size_t next_state_size(void)
{
    return sizeof(NextState);
}

bool next_state_thumbnail(const NextState *state, uint32_t pixels[50 * 40])
{
    if (!state || !pixels || state->version != 6) return false;
    int width = state->core.framebuffer_width;
    if (width != 320 && width != 640) return false;
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 50; ++x)
            pixels[y * 50 + x] = state->pixels[((2*y+1)*256/80)*width + (2*x+1)*width/100] | 0xff000000u;
    return true;
}

bool next_state_has_sd(const NextState *state)
{
    return state->mounted[0] || state->mounted[1];
}

bool next_state_capture(const NextMachine *machine, NextState *state)
{
    if (!machine || !machine->initialized || !state || machine->dma.in_transfer)
        return false;
    memset(state, 0, offsetof(NextState, core));
    state->version = 6;
    state->mounted[0] = machine->sd_card.image != NULL;
    state->mounted[1] = machine->sd_card_2.image != NULL;
    NextUartInfo info = {0};
    next_wifi_inspect(machine->wifi, &info);
    state->uart = info.config;
    state->esp_bootloader = info.bootloader;

    NextMachine *copy = &state->core;
    *copy = *machine;
    copy->cpu.z80n_nextreg_write = NULL;
    copy->cpu.z80n_user_data = NULL;
    for (unsigned i = 0; i < 3; ++i)
        ay38910_snapshot_onsave(&copy->ay[i]);
    copy->audio_callback = (chips_audio_callback_t){0};
    copy->debug = (chips_debug_t){0};
    copy->tape_input = NULL;
    copy->tape_output = NULL;
    copy->tape_user_data = NULL;
    copy->tape_load_trap = NULL;
    copy->pi_spi_exchange = NULL;
    copy->pi_spi_user_data = NULL;
    copy->sd_card.image = copy->sd_card_2.image = NULL;
    copy->wifi = NULL;
    copy->ram = NULL;
    copy->framebuffer = NULL;
    memcpy(state->memory, machine->ram, sizeof(state->memory));
    memcpy(state->pixels, machine->framebuffer, sizeof(state->pixels));
    return true;
}

static bool next_card_matches(const NextSdCard *card, const NextSdCard *saved, bool mounted)
{
    return (card->image != NULL) == mounted && card->image_size == saved->image_size &&
           card->writable == saved->writable && saved->command_length <= sizeof(saved->command) &&
           saved->write_length <= sizeof(saved->write_buffer) &&
           saved->response_read <= NEXT_SD_RESPONSE_CAPACITY &&
           saved->response_write <= NEXT_SD_RESPONSE_CAPACITY;
}

bool next_state_restore(NextMachine *machine, const NextState *state)
{
    if (!machine || !machine->initialized || !state || state->version != 6)
        return false;
    const NextMachine *saved = &state->core;
    if (!saved->initialized || !next_card_matches(&machine->sd_card, &saved->sd_card, state->mounted[0]) ||
        !next_card_matches(&machine->sd_card_2, &saved->sd_card_2, state->mounted[1]) ||
        (saved->framebuffer_width != 320 && saved->framebuffer_width != 640) ||
        (saved->cpu_speed_multiplier != 1 && saved->cpu_speed_multiplier != 2 &&
         saved->cpu_speed_multiplier != 4 && saved->cpu_speed_multiplier != 8) ||
        saved->audio_num_samples < 1 || saved->audio_num_samples > NEXT_AUDIO_MAX_SAMPLES / 2 ||
        saved->audio_sample_pos < 0 || saved->audio_sample_pos >= saved->audio_num_samples ||
        saved->selected_ay >= 3 || !saved->raster_dots || !saved->raster_lines)
        return false;

    NextMachine *copy = malloc(sizeof(*copy));
    if (!copy) return false;
    *copy = *saved;
    copy->ram = machine->ram;
    copy->framebuffer = machine->framebuffer;
    copy->wifi = machine->wifi;
    copy->sd_card.image = machine->sd_card.image;
    copy->sd_card_2.image = machine->sd_card_2.image;
    copy->sd_card.write_generation = machine->sd_card.write_generation;
    copy->sd_card_2.write_generation = machine->sd_card_2.write_generation;
    copy->debug = machine->debug;
    copy->audio_callback = machine->audio_callback;
    copy->tape_input = machine->tape_input;
    copy->tape_output = machine->tape_output;
    copy->tape_user_data = machine->tape_user_data;
    copy->tape_load_trap = machine->tape_load_trap;
    copy->pi_spi_exchange = machine->pi_spi_exchange;
    copy->pi_spi_user_data = machine->pi_spi_user_data;
    copy->cpu.z80n_nextreg_write = machine->cpu.z80n_nextreg_write;
    copy->cpu.z80n_user_data = machine->cpu.z80n_user_data;
    for (unsigned i = 0; i < 3; ++i)
        ay38910_snapshot_onload(&copy->ay[i], &machine->ay[i]);
    /* A host key held at capture may never receive another release event. */
    next_init_keyboard(copy);
    copy->mouse_buttons = machine->mouse_buttons;
    memset(copy->joystick_mask, 0, sizeof(copy->joystick_mask));
    *machine = *copy;
    free(copy);
    memcpy(machine->ram, state->memory, sizeof(state->memory));
    memcpy(machine->framebuffer, state->pixels, sizeof(state->pixels));

    /* Discard packets from the abandoned timeline, never replay host traffic. */
    next_wifi_restore_config(machine->wifi, &state->uart);
    next_wifi_redirect_esp(machine->wifi, (machine->nextregs[0x0B] & 0xA1) == 0xA0);
    next_wifi_route_pi_uart(machine->wifi, (machine->nextregs[0xA0] & 0x20) &&
                            !next_pi_redirected(machine));
    if ((machine->nextregs[2] & 0x80) || state->esp_bootloader)
        next_wifi_esp_reset(machine->wifi, true, false);
    if (state->esp_bootloader)
        next_wifi_esp_reset(machine->wifi, false, true);
    next_update_pi_inputs(machine);
    machine->uart_int_levels = next_wifi_interrupt_status(machine->wifi);
    machine->uart_int_pending = 0;
    machine->uart_int_until = 0;
    next_machine_sync_uart(machine);
    return true;
}
