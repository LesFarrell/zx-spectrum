#include "next_machine.h"

#include <math.h>

static bool next_port_enabled(const NextMachine *machine, unsigned bit);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    NEXT_REG_MACHINE_ID = 0x00,
    NEXT_REG_RESET = 0x02,
    NEXT_REG_MACHINE_TYPE = 0x03,
    NEXT_REG_CPU_SPEED = 0x07,
    NEXT_REG_LAYER2_BASE = 0x12,
    NEXT_REG_LAYER2_SHADOW = 0x13,
    NEXT_REG_LAYER_SYSTEM = 0x15,
    NEXT_REG_GLOBAL_TRANSPARENCY = 0x14,
    NEXT_REG_PALETTE_INDEX = 0x40,
    NEXT_REG_PALETTE_VALUE_8 = 0x41,
    NEXT_REG_PALETTE_CONTROL = 0x43,
    NEXT_REG_PALETTE_VALUE_9 = 0x44,
    NEXT_REG_COPPER_DATA = 0x60,
    NEXT_REG_COPPER_CURSOR_LOW = 0x61,
    NEXT_REG_COPPER_CURSOR_HIGH = 0x62,
    NEXT_REG_LAYER2_CONTROL = 0x69,
    NEXT_REG_LAYER2_MODE = 0x70,
    NEXT_REG_ALT_ROM = 0x8C,
    NEXT_REG_ROM_MAPPING = 0x8E,
    NEXT_REG_MMU0 = 0x50,
    NEXT_REG_MMU7 = 0x57,
    NEXT_MACHINE_ID = 0x0A,
    NEXT_MACHINE_TYPE = 0xB3
};

enum
{
    NEXT_BASE_CLOCK_HZ = 3500000,
    NEXT_DEFAULT_SAMPLE_RATE = 44100,
    NEXT_DEFAULT_AUDIO_SAMPLES = 256
};

static void next_advance_raster(NextMachine *machine, uint32_t ticks);
static void next_flush_before_video_write(NextMachine *machine);
static uint16_t next_classic_palette_rgb(uint8_t index);

static void next_select_sd(NextMachine *machine, uint8_t value)
{
    machine->sd_chip_select = value;
    const bool swap = (machine->nextregs[0x0A] & 0x20) != 0;
    const unsigned selects = value & 3;
    next_sd_write_chip_select(&machine->sd_card, selects != (swap ? 1u : 2u));
    next_sd_write_chip_select(&machine->sd_card_2, selects != (swap ? 2u : 1u));
}

static const uint32_t next_system_clocks[] = {
    28000000, 28571429, 29464286, 30000000,
    31000000, 32000000, 33000000, 27000000
};

enum {
    NEXT_UPPER_SRAM_SIZE = 0x200000,
    NEXT_RUNTIME_BYTES = NEXT_RAM_SIZE + NEXT_UPPER_SRAM_SIZE + 3 * NEXT_MMU_SLOT_SIZE
};

static unsigned next_ula_timing(const NextMachine *machine)
{
    return machine->raster_timing;
}

static void next_update_raster(NextMachine *machine)
{
    const unsigned mode = (machine->nextregs[0x03] >> 4) & 7;
    machine->raster_timing = mode;
    const bool hz60 = (machine->nextregs[0x05] & 4) != 0;
    if ((machine->nextregs[0x11] & 7) == 7)
    {
        machine->raster_dots = hz60 ? 858 : 864;
        machine->raster_lines = hz60 ? 262 : 312;
        machine->raster_paper_row = hz60 ? 27 : 56;
        machine->raster_irq_dot = 8;
    }
    else if (mode >= 4)
    {
        machine->raster_dots = 896;
        machine->raster_lines = 320;
        machine->raster_paper_row = 81;
        machine->raster_irq_dot = 646;
    }
    else
    {
        const bool timing128 = mode == 2 || mode == 3;
        machine->raster_dots = timing128 ? 912 : 896;
        machine->raster_lines = hz60 ? 264 : 312 - timing128;
        machine->raster_paper_row = hz60 ? 40 : 64 - timing128;
        machine->raster_irq_dot = mode == 2 ? 8 : mode == 3 ? 4 : 0;
    }
    machine->ula_fetch_clock = machine->raster_paper_row * machine->raster_dots * 2 - 28;
    machine->ula_fetch_index = 0;
    machine->ula_fetch_phase = 0;
    machine->ula_float_clock = UINT32_MAX;
}

double next_machine_frame_duration_ms(const NextMachine *machine)
{
    return (2000.0 * machine->raster_dots * machine->raster_lines) /
           next_system_clocks[machine->nextregs[0x11] & 7];
}

uint32_t next_machine_base_clock_hz(const NextMachine *machine)
{
    return (next_system_clocks[machine->nextregs[0x11] & 7] + 4) / 8;
}

static void next_update_line_interrupt(NextMachine *machine)
{
    const unsigned target = machine->nextregs[0x23] |
                            ((machine->nextregs[0x22] & 1u) << 8);
    const unsigned lines = machine->raster_lines;
    machine->line_int_offset_tstates = UINT32_MAX;
    if (target < lines)
    {
        const unsigned previous = (target + machine->raster_paper_row + 2 * lines -
                                   machine->raster_line_offset - 1) % lines;
        machine->line_int_offset_tstates =
            ((previous * machine->raster_dots + 486) *
             (unsigned)machine->cpu_speed_multiplier + 3) / 4;
    }
}

static void next_set_error(char *buffer, size_t buffer_size, const char *message)
{
    if (buffer != NULL && buffer_size > 0)
    {
        snprintf(buffer, buffer_size, "%s", message);
    }
}

static void next_z80n_write_reg(void *user_data, uint8_t reg, uint8_t value)
{
    next_machine_write_nextreg((NextMachine *)user_data, reg, value);
}

static uint8_t *next_runtime_ram_page(NextMachine *machine, uint8_t page)
{
    return machine->ram + (size_t)page * NEXT_MMU_SLOT_SIZE;
}

static uint8_t *next_sram_ram_page(const NextMachine *machine, uint8_t page)
{
    /* Bank 5 and the lower half of bank 7 have internal BRAM on the
       CPU bus. Layer 2 and config mapping bypass it to external SRAM. */
    if (page == 10 || page == 11 || page == 14)
        return machine->ram + NEXT_RAM_SIZE + NEXT_UPPER_SRAM_SIZE +
               (page == 14 ? 2 : page - 10) * NEXT_MMU_SLOT_SIZE;
    return machine->ram + (size_t)page * NEXT_MMU_SLOT_SIZE;
}

static bool next_ay_held(const NextMachine *machine)
{
    return (machine->nextregs[0x06] & 0x03) == 0x03;
}

static void next_reset_ay(NextMachine *machine)
{
    /* $06 bit 0 selects the flavour (0 = YM2149, 1 = AY-3-8912); a hard
       reset reloads $06 with 0xA0, so the cores must follow it here
       rather than keeping whatever flavour software last selected. */
    const ay38910_type_t type = (machine->nextregs[0x06] & 0x01) != 0
        ? AY38910_TYPE_8912 : AY38910_TYPE_YM2149;
    for (unsigned chip = 0; chip < 3; ++chip)
    {
        ay38910_reset(&machine->ay[chip]);
        ay38910_set_type(&machine->ay[chip], type);
        /* FPGA core reset loads the enable register with all-ones. */
        ay38910_set_register(&machine->ay[chip], AY38910_REG_ENABLE, 0xFF);
    }
    machine->audio_ay_dirty = true;
    machine->selected_ay = 0;
    memset(machine->ay_pan, 3, sizeof(machine->ay_pan));
}

/* Volume tables from ayumi (https://github.com/true-grue/ayumi). The YM2149
   has a 32-step DAC; fixed amplitudes and the 16-step envelope use its odd
   entries. */
static const float next_ay_volumes[16] = {
    0.0f, 0.00999465934234f, 0.0144502937362f, 0.0210574502174f,
    0.0307011520562f, 0.0455481803616f, 0.0644998855573f, 0.107362478065f,
    0.126588845655f, 0.20498970016f, 0.292210269322f, 0.372838941024f,
    0.492530708782f, 0.635324635691f, 0.805584802014f, 1.0f};

static const float next_ym_volumes[32] = {
    0.0f, 0.0f, 0.00465400167849f, 0.00772106507973f,
    0.0109559777218f, 0.0139620050355f, 0.0169985503929f, 0.0200198367285f,
    0.024368657969f, 0.029694056611f, 0.0350652323186f, 0.0403906309606f,
    0.0485389486534f, 0.0583352407111f, 0.0680552376593f, 0.0777752346075f,
    0.0925154497597f, 0.111085679408f, 0.129747463188f, 0.148485542077f,
    0.17666895552f, 0.211551079576f, 0.246387426566f, 0.281101701381f,
    0.333730067903f, 0.400427252613f, 0.467383840696f, 0.53443198291f,
    0.635172045472f, 0.75800717174f, 0.879926756695f, 1.0f};

/* Output gains per stereo side. Three AYs at full volume can exceed
   full scale; the soft limiter keeps rare peaks with the beeper and
   DACs from clipping. */
#define NEXT_DAC_GAIN (1.0f / 512.0f)

static void next_init_audio(
    NextMachine *machine,
    int sample_rate,
    float beeper_volume,
    float ay_volume)
{
    const int clock = (int)next_machine_base_clock_hz(machine);
    beeper_init(&machine->beeper, &(beeper_desc_t){
                                      .tick_hz = clock,
                                      .sound_hz = sample_rate,
                                      .base_volume = beeper_volume,
                                  });
    for (unsigned chip = 0; chip < 3; ++chip)
    {
        ay38910_init(&machine->ay[chip], &(ay38910_desc_t){
                                             .type = AY38910_TYPE_YM2149,
                                             .tick_hz = clock / 2,
                                             .sound_hz = sample_rate,
                                             .magnitude = ay_volume,
                                         });
    }
    machine->audio_cpu_divider = 0;
    machine->ay_clock_divider = 0;
    machine->audio_sample_pos = 0;
    machine->audio_ay_left = 0.0f;
    machine->audio_ay_right = 0.0f;
    machine->audio_ay_count = 0;
    machine->audio_ay_dirty = true;
    memset(machine->audio_dc_in, 0, sizeof(machine->audio_dc_in));
    memset(machine->audio_dc_out, 0, sizeof(machine->audio_dc_out));
    machine->selected_ay = 0;
    memset(machine->ay_pan, 3, sizeof(machine->ay_pan));
    memset(machine->dac, 0x80, sizeof(machine->dac));
}

/* Adds one AY's instantaneous output to the current stereo level. Channels are
   routed ABC or ACB (NR$08 bit 5) with the middle channel split across both
   sides, or all centred in mono mode (NR$09 bits 7:5). The chip's left and
   right enables come from the Turbosound select write on port 0xFFFD. */
static void next_ay_accumulate(NextMachine *machine, unsigned chip, bool ym)
{
    const ay38910_t *ay = &machine->ay[chip];
    float level[3];
    float left;
    float right;

    for (unsigned i = 0; i < 3; ++i)
    {
        const ay38910_tone_t *tone = &ay->tone[i];
        const uint8_t amp = ay->reg[AY38910_REG_AMP_A + i];
        const bool envelope = (amp & 0x10) != 0;
        const unsigned step = envelope ? ay->env.shape_state : (unsigned)(amp & 0x0F);
        const bool audible = ((tone->bit | tone->tone_disable) &
                              ((ay->noise.rng & 1) | tone->noise_disable)) != 0;
        /* YM2149: fixed amplitudes use the odd table entries, the
           envelope sweeps all 32 (its generator runs at twice the AY
           step rate in the shared core). */
        level[i] = audible ? (ym ? next_ym_volumes[envelope ? (step & 0x1F) : step * 2 + 1]
                                  : next_ay_volumes[step & 0x0F]) : 0.0f;
    }
    /* Centre channel sums full into both sides and mono is the full
       sum (turbosound.vhd stereo/mono mix); the soft limiter in the
       output path absorbs the extra headroom against DACs/beeper. */
    if ((machine->nextregs[0x09] & (0x20 << chip)) != 0)
    {
        left = right = level[0] + level[1] + level[2];
    }
    else if ((machine->nextregs[0x08] & 0x20) != 0)
    {
        left = level[0] + level[2];
        right = level[1] + level[2];
    }
    else
    {
        left = level[0] + level[1];
        right = level[2] + level[1];
    }
    if ((machine->ay_pan[chip] & 0x02) != 0)
        machine->audio_ay_level_left += left * ay->mag;
    if ((machine->ay_pan[chip] & 0x01) != 0)
        machine->audio_ay_level_right += right * ay->mag;
}

/* Recomputes the summed AY stereo level from all audible chips. */
static void next_ay_update_levels(NextMachine *machine, bool ym, bool turbosound)
{
    machine->audio_ay_level_left = 0.0f;
    machine->audio_ay_level_right = 0.0f;
    for (unsigned chip = 0; chip < 3; ++chip)
    {
        if (turbosound || chip == machine->selected_ay)
            next_ay_accumulate(machine, chip, ym);
    }
    machine->audio_ay_dirty = false;
}

/* Removes DC (beeper level, DAC centre) with a ~3.5 Hz one-pole high-pass. */
static float next_audio_dc_block(NextMachine *machine, unsigned side, float input)
{
    const float output = input - machine->audio_dc_in[side] +
                         0.9995f * machine->audio_dc_out[side];
    machine->audio_dc_in[side] = input;
    machine->audio_dc_out[side] = output;
    return output;
}

/* Leaves normal levels untouched and bends only peaks above 0.8 towards 1.0. */
static float next_audio_soft_limit(float sample)
{
    const float magnitude = fabsf(sample);
    float limited;

    if (magnitude <= 0.8f)
        return sample;
    limited = 0.8f + 0.2f * tanhf((magnitude - 0.8f) / 0.2f);
    return sample < 0.0f ? -limited : limited;
}

/* Runs at Fsys/8 regardless of CPU turbo. The AYs tick at Fsys/16 and are
   averaged between output samples, which the beeper paces at the host rate. */
static void next_machine_sync_uart(NextMachine *machine);
static void next_pi_audio_levels(const NextMachine *machine, unsigned *left, unsigned *right);

static void next_audio_tick(NextMachine *machine)
{
    const bool ay_held = next_ay_held(machine);
    const bool turbosound = (machine->nextregs[0x08] & 0x02) != 0;

    ++machine->tape_ticks;
    if ((machine->tape_ticks & 31u) == 0 && (machine->nextregs[0xC6] & 0x77) != 0)
        next_machine_sync_uart(machine);
    if (++machine->ay_clock_divider == 2)
    {
        machine->ay_clock_divider = 0;
        if (!ay_held)
        {
            bool changed = machine->audio_ay_dirty;
            for (unsigned chip = 0; chip < 3; ++chip)
            {
                ay38910_tick(&machine->ay[chip]);
                /* Tone/noise step every 8 AY ticks; the envelope counter
                   is zeroed exactly on an envelope step, which can land
                   on any tick after a shape restart. */
                changed |= (machine->ay[chip].tick & 7) == 0 ||
                           machine->ay[chip].env.counter == 0;
            }
            if (changed)
            {
                /* NR$06 modes 0 and 2 both drive the YM2149 cores in the
                   FPGA (it only looks at bit 0); mode 1 is AY. */
                next_ay_update_levels(machine,
                                      (machine->nextregs[0x06] & 0x01) == 0,
                                      turbosound);
            }
            machine->audio_ay_left += machine->audio_ay_level_left;
            machine->audio_ay_right += machine->audio_ay_level_right;
            ++machine->audio_ay_count;
        }
    }
    if (beeper_tick(&machine->beeper))
    {
        float left = 0.0f;
        float right = 0.0f;
        /* NR$06 bit 6 diverts the beeper exclusively to the internal
           speaker, but only while that speaker is enabled (NR$08 bit 4):
           beep_spkr_excl = internal_speaker_beep AND speaker_en. With
           the speaker disabled the beeper stays in the main mix. */
        const bool beeper_muted = (machine->nextregs[0x06] & 0x40) != 0 &&
                                  (machine->nextregs[0x08] & 0x10) != 0;

        if (!beeper_muted)
        {
            left += machine->beeper.sample;
            right += machine->beeper.sample;
        }
        if (machine->audio_ay_count > 0)
        {
            const float scale = 1.0f / (float)machine->audio_ay_count;
            left += machine->audio_ay_left * scale;
            right += machine->audio_ay_right * scale;
        }
        machine->audio_ay_left = 0.0f;
        machine->audio_ay_right = 0.0f;
        machine->audio_ay_count = 0;
        if ((machine->nextregs[0x08] & 0x08) != 0)
        {
            /* DACs A and B feed the left channel, C and D the right. */
            left += (float)((int)machine->dac[0] + (int)machine->dac[1] - 256) * NEXT_DAC_GAIN;
            right += (float)((int)machine->dac[2] + (int)machine->dac[3] - 256) * NEXT_DAC_GAIN;
        }
        {
            /* Pi I2S: deviation of one unsigned-10 level from centre 512
               is worth one 8-bit DAC channel (gain 1/2048), ungated by
               the DAC enable. Also captures the TX sample pair. */
            unsigned pi_left, pi_right;
            next_pi_audio_levels(machine, &pi_left, &pi_right);
            left += (float)((int)pi_left - 512) / 2048.0f;
            right += (float)((int)pi_right - 512) / 2048.0f;
            machine->pi_i2s_tx_l = (int16_t)(left * 4095.0f);
            machine->pi_i2s_tx_r = (int16_t)(right * 4095.0f);
            if (machine->pi_i2s_tx_l > 4095) machine->pi_i2s_tx_l = 4095;
            if (machine->pi_i2s_tx_l < -4096) machine->pi_i2s_tx_l = -4096;
            if (machine->pi_i2s_tx_r > 4095) machine->pi_i2s_tx_r = 4095;
            if (machine->pi_i2s_tx_r < -4096) machine->pi_i2s_tx_r = -4096;
        }
        left = next_audio_soft_limit(next_audio_dc_block(machine, 0, left));
        right = next_audio_soft_limit(next_audio_dc_block(machine, 1, right));
        machine->audio_samples[machine->audio_sample_pos * 2] = left;
        machine->audio_samples[machine->audio_sample_pos * 2 + 1] = right;
        if (++machine->audio_sample_pos == machine->audio_num_samples)
        {
            if (machine->audio_callback.func != NULL)
            {
                machine->audio_callback.func(
                    machine->audio_samples,
                    machine->audio_num_samples,
                    machine->audio_callback.user_data);
            }
            machine->audio_sample_pos = 0;
        }
    }
}

/* Advances the audio by a number of CPU clock cycles at the current speed,
   including cycles the CPU spends stalled by the DMA. */
static void next_audio_advance(NextMachine *machine, uint64_t cycles)
{
    while (cycles-- > 0)
    {
        if (++machine->audio_cpu_divider >= machine->cpu_speed_multiplier)
        {
            machine->audio_cpu_divider = 0;
            next_audio_tick(machine);
        }
    }
}

static const uint8_t *next_runtime_ram_page_const(
    const NextMachine *machine,
    uint8_t page)
{
    return machine->ram + (size_t)page * NEXT_MMU_SLOT_SIZE;
}

/* The Multiface starts hidden: it only answers its ports after an NMI. */
static void next_multiface_reset(NextMachine *machine)
{
    machine->multiface_paged = false;
    machine->multiface_nmi_active = false;
    machine->multiface_invisible = true;
    machine->nmi_request = false;
    machine->divmmc_nmi_active = false;
    machine->nmi_ack_pending = false;
    machine->last_m1_ed_prefix = false;
    machine->nmi_stackless_retn = false;
    machine->nmi_retn_reads = 0;
    machine->nmi_write_count = 0;
}

static bool next_request_nmi(NextMachine *machine, bool divmmc)
{
    if (machine->multiface_nmi_active || machine->divmmc_nmi_active)
        return false;

    machine->divmmc_nmi_active = divmmc;
    machine->multiface_nmi_active = !divmmc;
    if (!divmmc)
        machine->multiface_invisible = false;
    machine->nmi_request = true;
    machine->nmi_ack_pending = true;
    machine->nmi_write_count = 0;
    return true;
}

void next_machine_press_nmi(NextMachine *machine)
{
    machine->m1_button_until = machine->tape_ticks + 35000;
    /* NextReg $06 bit 3 enables the physical M1 button. */
    if ((machine->nextregs[0x06] & 0x08) != 0)
        next_request_nmi(machine, false);
}

void next_machine_press_drive(NextMachine *machine)
{
    machine->drive_button_until = machine->tape_ticks + 35000;
    if ((machine->nextregs[0x06] & 0x10) != 0 && next_port_enabled(machine, 8))
        next_request_nmi(machine, true);
}

/* Called on the first opcode fetch of the NMI handler. The acknowledge
   cycle has just pushed the return address; it is always mirrored to
   NR$C2/C3, and in stackless mode (NR$C0 bit 3) the stack bytes are
   restored so the NMI leaves memory untouched. */
static void next_nmi_acknowledged(NextMachine *machine)
{
    machine->nmi_ack_pending = false;
    const uint16_t sp = machine->cpu.sp;

    machine->nextregs[0xC2] = next_machine_read_memory(machine, sp);
    machine->nextregs[0xC3] = next_machine_read_memory(machine, (uint16_t)(sp + 1));
    if ((machine->nextregs[0xC0] & 0x08) != 0)
    {
        if (machine->nmi_write_count == 2 &&
            machine->nmi_write_address[0] == (uint16_t)(sp + 1) &&
            machine->nmi_write_address[1] == sp)
        {
            next_machine_write_memory(machine, sp, machine->nmi_write_old_value[1]);
            next_machine_write_memory(machine, (uint16_t)(sp + 1),
                                      machine->nmi_write_old_value[0]);
        }
        machine->nmi_stackless_retn = true;
    }
    machine->nmi_write_count = 0;
}

static void next_ctc_reset(NextMachine *machine)
{
    memset(machine->ctc, 0, sizeof(machine->ctc));
    machine->ctc_clocked = 0;
    machine->ctc_output = 0;
    machine->ctc_pending = 0;
    machine->ctc_int_until = 0;
    machine->im2_in_service = 0;
    machine->nextregs[0xC5] = 0;
    machine->nextregs[0xC9] = 0;
}

static void next_interrupt_pulse(NextMachine *machine)
{
    if (machine->ticks >= machine->ctc_int_until)
    {
        const unsigned timing = next_ula_timing(machine);
        machine->ctc_int_until = machine->ticks + (timing == 2 || timing >= 4 ? 36 : 32);
    }
}

static void next_ctc_interrupt(NextMachine *machine, uint8_t sources)
{
    machine->nextregs[0xC9] |= sources;
    if ((machine->nextregs[0xC0] & 1) != 0)
        machine->ctc_pending |= sources & (uint8_t)~(machine->im2_in_service >> 3);
    else if (sources != 0)
        next_interrupt_pulse(machine);
}

static void next_ctc_count(NextMachine *machine, unsigned index)
{
    NextCtcChannel *channel = &machine->ctc[index];
    if (channel->count == 0)
        channel->count = channel->constant;
    if (--channel->count == 0)
    {
        const uint8_t bit = (uint8_t)(1u << index);
        machine->ctc_output |= bit;
        machine->nextregs[0xC9] |= bit;
        next_ctc_interrupt(machine, machine->nextregs[0xC5] & bit);
    }
}

static void next_ctc_advance(NextMachine *machine, uint64_t clocks)
{
    while (clocks-- != 0)
    {
        const uint8_t output = machine->ctc_output;
        machine->ctc_output = 0;
        for (unsigned index = 0; index < 4; ++index)
        {
            NextCtcChannel *channel = &machine->ctc[index];
            const bool high = (output & (1u << ((index + 3) & 3))) != 0;
            const bool trigger = high != channel->trigger_high &&
                                 high == ((channel->control & 0x10) != 0);
            channel->trigger_high = high;
            if (channel->awaiting_trigger && trigger)
            {
                channel->awaiting_trigger = false;
                channel->running = true;
                continue;
            }
            if (!channel->running)
                continue;
            if (channel->count == 0)
                channel->count = channel->constant;
            const unsigned mask = (channel->control & 0x20) != 0 ? 255 : 15;
            if ((channel->control & 0x40) != 0
                    ? trigger
                    : (++channel->prescaler & mask) == 0)
                next_ctc_count(machine, index);
        }
    }
}

static void next_ctc_write(NextMachine *machine, unsigned index, uint8_t value)
{
    NextCtcChannel *channel = &machine->ctc[index];
    const uint8_t bit = (uint8_t)(1u << index);
    if (channel->awaiting_constant)
    {
        channel->constant = value == 0 ? 256 : value;
        channel->awaiting_constant = false;
        if (!channel->running)
        {
            channel->count = channel->constant;
            channel->awaiting_trigger = (channel->control & 0x48) == 0x08;
            channel->running = !channel->awaiting_trigger;
            machine->ctc_clocked |= bit;
        }
        return;
    }
    if ((value & 1) == 0)
        return;

    const bool changed_edge = ((channel->control ^ value) & 0x10) != 0;
    channel->control = value;
    if ((value & 0x80) != 0)
        machine->nextregs[0xC5] |= bit;
    else
        machine->nextregs[0xC5] &= (uint8_t)~bit;
    channel->awaiting_constant = (value & 4) != 0;
    if ((value & 2) != 0)
    {
        channel->running = false;
        channel->awaiting_trigger = false;
        channel->count = channel->constant;
        channel->prescaler = 0;
        machine->ctc_clocked &= (uint8_t)~bit;
    }
    else if (changed_edge && channel->awaiting_trigger)
    {
        channel->awaiting_trigger = false;
        channel->running = true;
    }
    else if (changed_edge && channel->running && (value & 0x40) != 0)
    {
        next_ctc_count(machine, index);
    }
}

static bool next_pi_redirected(const NextMachine *machine)
{
    return (machine->nextregs[0x0B] & 0xA1) == 0xA1;
}

/* ---- Pi-header I2S (FPGA i2s slave receiver/transmitter) ---- */

static bool next_pi_i2s_enabled(const NextMachine *machine)
{
    return (machine->nextregs[0xA2] & 0xC0) != 0;
}

/* Substituted Pi levels per zxnext.vhd pi_audio_L/R: centre (512) when
   disabled, muted or in EAR mode; a single enabled side feeds both. */
static void next_pi_audio_levels(const NextMachine *machine, unsigned *left, unsigned *right)
{
    const uint8_t ctl = machine->nextregs[0xA2];
    const bool en = (ctl & 0xC0) != 0;
    if (!en || (ctl & 0x08) != 0 || (ctl & 0x01) != 0)
        *left = 512;
    else if ((ctl & 0x80) != 0)
        *left = machine->pi_i2s_raw_l;
    else
        *left = machine->pi_i2s_raw_r;
    if (!en || (ctl & 0x04) != 0 || (ctl & 0x01) != 0)
        *right = 512;
    else if ((ctl & 0x40) != 0)
        *right = machine->pi_i2s_raw_r;
    else
        *right = machine->pi_i2s_raw_l;
}

static void next_pi_i2s_update_ear(NextMachine *machine)
{
    const uint8_t ctl = machine->nextregs[0xA2];
    const unsigned combined = ((machine->pi_i2s_raw_l >> 8) & 3) |
                              ((machine->pi_i2s_raw_r >> 8) & 3);
    if (!next_pi_i2s_enabled(machine) || (ctl & 0x01) == 0)
        machine->pi_fe_ear = false;
    else if (machine->pi_fe_ear && combined == 0)
        machine->pi_fe_ear = false;
    else if (!machine->pi_fe_ear && combined == 3)
        machine->pi_fe_ear = true;
}

static void next_pi_i2s_reset_decoder(NextMachine *machine)
{
    machine->pi_i2s_raw_l = 512;
    machine->pi_i2s_raw_r = 512;
    machine->pi_i2s_shift = 0;
    machine->pi_i2s_tx_shift = 0x1000;
    machine->pi_i2s_tx_l = 0;
    machine->pi_i2s_tx_r = 0;
    machine->pi_i2s_count = 12;
    machine->pi_i2s_low2 = 0;
    machine->pi_i2s_ws_d = false;
    machine->pi_i2s_wsp_e = false;
    machine->pi_i2s_have_ws = false;
    machine->pi_i2s_sck_prev = (machine->pi_gpio_inputs & (1u << 18)) != 0;
    machine->pi_fe_ear = false;
}

/* Edge decode driven synchronously from pin transitions (the FPGA polls
   at 28 MHz; the audio tick at Fsys/8 would alias a 1.536 MHz BCK). */
static void next_pi_i2s_on_edges(NextMachine *machine, uint32_t old_levels, uint32_t new_levels)
{
    const uint8_t ctl = machine->nextregs[0xA2];
    const bool inout = (ctl & 0x10) != 0;
    const bool old_bck = (old_levels & (1u << 18)) != 0;
    const bool new_bck = (new_levels & (1u << 18)) != 0;
    const bool ws = (new_levels & (1u << 19)) != 0;
    const bool sd = ((new_levels >> (inout ? 21 : 20)) & 1) != 0;

    if (!next_pi_i2s_enabled(machine) || old_bck == new_bck)
        return;
    if (new_bck)
    {
        /* Rising BCK: sample SD (stable since the falling edge). The
           FPGA slave raises wsp here when WS differs from the previous
           rising edge, which marks the frame boundary. */
        if (!machine->pi_i2s_have_ws)
        {
            machine->pi_i2s_have_ws = true;
            machine->pi_i2s_ws_d = ws;
            machine->pi_i2s_shift = sd ? (uint16_t)(1u << 13) : 0;
            machine->pi_i2s_count = 12;
            machine->pi_i2s_wsp_e = false;
        }
        else if (ws != machine->pi_i2s_ws_d)
        {
            /* WS changed at the preceding falling edge: commit the
               finished frame (new WS=0 -> R, else L, as in the FPGA). */
            int signed13 = (int)(machine->pi_i2s_shift >> 1);
            int raw;
            if (signed13 >= 4096)
                signed13 -= 8192;
            raw = (signed13 + 4096) >> 3;
            if (raw < 0)
                raw = 0;
            if (raw > 1023)
                raw = 1023;
            if (!ws)
                machine->pi_i2s_raw_r = (uint16_t)raw;
            else
                machine->pi_i2s_raw_l = (uint16_t)raw;
            next_pi_i2s_update_ear(machine);
            machine->pi_i2s_shift = sd ? (uint16_t)(1u << 13) : 0;
            machine->pi_i2s_count = 12;
            machine->pi_i2s_wsp_e = true;
            machine->pi_i2s_ws_d = ws;
        }
        else
        {
            if (sd)
                machine->pi_i2s_shift |= (uint16_t)(1u << machine->pi_i2s_count);
            if (machine->pi_i2s_count != 0)
                --machine->pi_i2s_count;
        }
    }
    else
    {
        /* Falling BCK: if the preceding rising edge saw a WS change
           (wsp), load the TX channel for the next bit; else shift. */
        if (machine->pi_i2s_wsp_e)
        {
            const int16_t value = !ws ? machine->pi_i2s_tx_l : machine->pi_i2s_tx_r;
            machine->pi_i2s_tx_shift = (uint16_t)(value & 0x1FFF);
            machine->pi_i2s_wsp_e = false;
        }
        else
        {
            machine->pi_i2s_tx_shift = (uint16_t)((machine->pi_i2s_tx_shift << 1) & 0x1FFF);
        }
    }
    machine->pi_i2s_sck_prev = new_bck;
}

static void next_update_pi_inputs(NextMachine *machine)
{
    const uint8_t mode = next_pi_redirected(machine) ? 0 : machine->nextregs[0xA0];
    const uint32_t rx = 1u << ((mode & 0x10) ? 14 : 15);
    const uint32_t driven = (mode & 0x20) ? machine->pi_gpio_driven : 0;
    next_wifi_pi_input(machine->wifi, (driven & ~machine->pi_gpio_inputs & rx) != 0,
                       (driven & machine->pi_gpio_inputs & (1u << 17)) != 0);
}

static void next_reset_gpio(NextMachine *machine)
{
    memset(&machine->nextregs[0x90], 0, 4);
    memset(&machine->nextregs[0x98], 0, 4);
    machine->nextregs[0x98] = 0xFF;
    machine->nextregs[0x99] = 1;
    machine->nextregs[0x0B] = 1;
    machine->nextregs[0xA2] = 0;
    next_pi_i2s_reset_decoder(machine);
    next_wifi_redirect_esp(machine->wifi, false);
    machine->nextregs[0xA0] = 0;
    machine->pi_spi_mosi = 1;
    machine->nextregs[0xA8] = 0;
    machine->nextregs[0xA9] = 5;
    next_update_pi_inputs(machine);
    next_wifi_route_pi_uart(machine->wifi, false);
}

void next_machine_set_pi_inputs(NextMachine *machine, uint32_t mask, uint32_t levels)
{
    uint32_t old_levels;
    if (!machine || !machine->initialized) return;
    next_machine_sync_uart(machine);
    mask &= 0x0FFFFFFF;
    old_levels = machine->pi_gpio_inputs;
    machine->pi_gpio_driven |= mask;
    machine->pi_gpio_inputs = (machine->pi_gpio_inputs & ~mask) | (levels & mask);
    next_update_pi_inputs(machine);
    next_pi_i2s_on_edges(machine, old_levels, machine->pi_gpio_inputs);
}

static void next_set_cpu_speed(NextMachine *machine, uint8_t value);

static void next_soft_reset(NextMachine *machine)
{
    const uint16_t af = machine->cpu.af;
    const uint16_t bc = machine->cpu.bc;
    const uint16_t de = machine->cpu.de;
    const uint16_t hl = machine->cpu.hl;
    const uint16_t af2 = machine->cpu.af2;
    const uint16_t bc2 = machine->cpu.bc2;
    const uint16_t de2 = machine->cpu.de2;
    const uint16_t hl2 = machine->cpu.hl2;
    const uint16_t sp = machine->cpu.sp;
    const uint16_t ix = machine->cpu.ix;
    const uint16_t iy = machine->cpu.iy;

    /* Documented soft-reset defaults (nextreg.txt): CPU speed 3.5 MHz,
       Layer 2 banks 8/11, display control cleared, contention back on,
       DMA and Copper stopped, and the port-decoding enables reset to
       all-ones when their bit 31 selects soft reset. */
    /* Resetting the enables must not destroy the reset-type selector
       in bit 7 (the FPGA keeps it in a separate signal). */
    if ((machine->nextregs[0x85] & 0x80) != 0)
    {
        machine->nextregs[0x82] = 0xFF;
        machine->nextregs[0x83] = 0xFF;
        machine->nextregs[0x84] = 0xFF;
        machine->nextregs[0x85] = 0x8F;
    }
    if ((machine->nextregs[0x89] & 0x80) == 0)
    {
        machine->nextregs[0x86] = 0xFF;
        machine->nextregs[0x87] = 0xFF;
        machine->nextregs[0x88] = 0xFF;
        machine->nextregs[0x89] = 0x0F;
    }
    next_set_cpu_speed(machine, 0);
    /* $80 bits 7:4 take the soft-reset defaults programmed in bits 3:0. */
    machine->nextregs[0x80] = (uint8_t)((machine->nextregs[0x80] & 0x0F) * 0x11);
    machine->nextregs[0x12] = 8;
    machine->nextregs[0x13] = 11;
    machine->nextregs[0x16] = machine->nextregs[0x17] = 0;
    machine->nextregs[0x70] = machine->nextregs[0x71] = 0;
    machine->nextregs[0x68] = 0;
    machine->layer2_control = machine->layer2_map_control = machine->layer2_map_offset = 0;
    machine->nextregs[0x22] = machine->nextregs[0x23] = 0;
    machine->nextregs[0xC0] = machine->nextregs[0xC8] = 0;
    machine->nextregs[0xC4] = 0x81;
    machine->frame_int_disabled = false;
    machine->line_int_pending = false;
    machine->raster_pending = 0;
    next_update_line_interrupt(machine);
    machine->nextregs[0x64] = 0; /* no copper vertical line offset */
    machine->sprite_clip[0] = 0x00; machine->sprite_clip[1] = 0xFF;
    machine->sprite_clip[2] = 0x00; machine->sprite_clip[3] = 0xBF;
    machine->sprite_clip_index = 0;
    next_sprite_set_clip(&machine->sprites, 0x00, 0xFF, 0x00, 0xBF);
    machine->layer2_clip[0] = 0x00; machine->layer2_clip[1] = 0xFF;
    machine->layer2_clip[2] = 0x00; machine->layer2_clip[3] = 0xBF;
    machine->layer2_clip_index = 0;
    machine->ula_clip[0] = 0x00; machine->ula_clip[1] = 0xFF;
    machine->ula_clip[2] = 0x00; machine->ula_clip[3] = 0xBF;
    machine->ula_clip_index = 0;
    machine->tilemap_clip[0] = 0x00; machine->tilemap_clip[1] = 0x9F;
    machine->tilemap_clip[2] = 0x00; machine->tilemap_clip[3] = 0xFF;
    machine->tilemap_clip_index = 0;
    machine->nextregs[0x08] &= (uint8_t)~0x40;
    machine->ula_contention_disabled = false;
    machine->nextregs[0x15] = 0;
    next_sprite_set_enabled(&machine->sprites, false);
    next_sprite_set_zero_on_top(&machine->sprites, false);
    next_sprite_set_over_border(&machine->sprites, false);
    next_sprite_set_border_clip(&machine->sprites, false);
    next_dma_reset(&machine->dma);
    next_copper_reset(&machine->copper_state);

    machine->initial_pc = 0;
    machine->initial_sp = 0;
    machine->contention_wait = 0;
    /* Core reset also resets the audio blocks: AY registers/select/pans
       and the beeper latch (port FE bits 4/3) all clear in the FPGA. */
    next_reset_ay(machine);
    beeper_reset(&machine->beeper);
    if (machine->mic_level && machine->tape_output != NULL)
        machine->tape_output(machine->tape_user_data, false, machine->tape_ticks);
    machine->mic_level = false;
    machine->audio_ay_left = 0.0f;
    machine->audio_ay_right = 0.0f;
    machine->audio_ay_count = 0;
    machine->audio_ay_level_left = 0.0f;
    machine->audio_ay_level_right = 0.0f;
    machine->audio_sample_pos = 0;
    next_reset_gpio(machine);
    machine->nextregs[0xC6] = machine->nextregs[0xCA] = 0;
    memset(machine->dac, 0x80, sizeof(machine->dac));
    machine->nextregs[0x2C] = 0x80;
    machine->nextregs[0x2D] = 0x80;
    machine->nextregs[0x2E] = 0x80;
    machine->nextregs[0x7F] = 0xFF;
    machine->uart_int_levels = machine->uart_int_pending = 0;
    machine->uart_int_until = 0;
    machine->int_counter = 0;
    machine->rom_bank = 0;
    machine->port_7ffd = 0;
    machine->port_1ffd = 0;
    machine->port_dffd = 0;
    machine->timex_video_mode = 0;
    machine->paging_locked = false;
    machine->divmmc_automap = false;
    machine->divmmc_automap_pending = false;
    next_multiface_reset(machine);
    next_ctc_reset(machine);
    {
        static const uint8_t reset_mmu[NEXT_MMU_SLOT_COUNT] = {
            0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
        memcpy(machine->mmu, reset_mmu, sizeof(reset_mmu));
        for (unsigned slot = 0; slot < NEXT_MMU_SLOT_COUNT; ++slot)
        {
            machine->nextregs[NEXT_REG_MMU0 + slot] = reset_mmu[slot];
        }
    }
    machine->cpu_pins = z80_reset(&machine->cpu);
    machine->cpu.af = af;
    machine->cpu.bc = bc;
    machine->cpu.de = de;
    machine->cpu.hl = hl;
    machine->cpu.af2 = af2;
    machine->cpu.bc2 = bc2;
    machine->cpu.de2 = de2;
    machine->cpu.hl2 = hl2;
    machine->cpu.sp = sp;
    machine->cpu.ix = ix;
    machine->cpu.iy = iy;
    z80_set_z80n_enabled(&machine->cpu, true);
    z80_set_z80n_nextreg_callback(&machine->cpu,
                                  next_z80n_write_reg, machine);
}

static void next_init_keyboard(NextMachine *machine)
{
    static const char keymap[] =
        " zxcv"
        "asdfg"
        "qwert"
        "12345"
        "09876"
        "poiuy"
        " lkjh"
        "  mnb"
        " ZXCV"
        "ASDFG"
        "QWERT"
        "     "
        "     "
        "POIUY"
        " LKJH"
        "  MNB"
        " : ?/"
        "     "
        "   <>"
        "!@#$%"
        "_)('&"
        "\";   "
        " =+-^"
        "  .,*";

    kbd_init(&machine->keyboard, 1);
    kbd_register_modifier(&machine->keyboard, 0, 0, 0);
    kbd_register_modifier(&machine->keyboard, 1, 7, 1);
    kbd_register_key(&machine->keyboard, 1, 0, 0, 0);
    kbd_register_key(&machine->keyboard, 2, 7, 1, 0);
    for (int layer = 0; layer < 3; ++layer)
    {
        for (int column = 0; column < 8; ++column)
        {
            for (int line = 0; line < 5; ++line)
            {
                const uint8_t key = keymap[layer * 40 + column * 5 + line];
                if (key != ' ')
                {
                    kbd_register_key(&machine->keyboard, key, column, line,
                                     layer > 0 ? 1 << (layer - 1) : 0);
                }
            }
        }
    }
    kbd_register_key(&machine->keyboard, ' ', 7, 0, 0);
    kbd_register_key(&machine->keyboard, 0x0F, 7, 1, 0);
    kbd_register_key(&machine->keyboard, 0x08, 3, 4, 1);
    kbd_register_key(&machine->keyboard, 0x0A, 4, 4, 1);
    kbd_register_key(&machine->keyboard, 0x0B, 4, 3, 1);
    kbd_register_key(&machine->keyboard, 0x09, 4, 2, 1);
    kbd_register_key(&machine->keyboard, 0x07, 3, 0, 1);
    kbd_register_key(&machine->keyboard, 0x0C, 4, 0, 1);
    kbd_register_key(&machine->keyboard, 0x0D, 6, 0, 0);
}

static uint16_t next_palette_from_8bit(uint8_t value)
{
    return (uint16_t)(((uint16_t)value << 1) | ((value & 0x03) != 0));
}

static uint32_t next_palette_to_rgba(uint16_t color)
{
    const uint8_t red = (uint8_t)((color >> 6) & 7);
    const uint8_t green = (uint8_t)((color >> 3) & 7);
    const uint8_t blue = (uint8_t)(color & 7);
    const uint8_t r8 = (uint8_t)((red << 5) | (red << 2) | (red >> 1));
    const uint8_t g8 = (uint8_t)((green << 5) | (green << 2) | (green >> 1));
    const uint8_t b8 = (uint8_t)((blue << 5) | (blue << 2) | (blue >> 1));
    return 0xFF000000u | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | b8;
}

static void next_reset_palettes(NextMachine *machine)
{
    memset(machine->hw_palette_priority, 0,
           sizeof(machine->hw_palette_priority));
    for (unsigned palette = 0; palette < 8; ++palette)
    {
        for (unsigned index = 0; index < 256; ++index)
        {
            machine->hw_palette[palette][index] = next_palette_from_8bit((uint8_t)index);
        }
    }
    /* The ULA palettes start with the Spectrum colours: INKs at 0-15 and
       PAPERs at 16-31. */
    for (unsigned index = 0; index < 32; ++index)
    {
        machine->hw_palette[0][index] = next_classic_palette_rgb((uint8_t)(index & 0x0F));
        machine->hw_palette[4][index] = next_classic_palette_rgb((uint8_t)(index & 0x0F));
    }
    machine->palette_index = 0;
    machine->palette_latch = 0;
    machine->palette_second_write = false;
}

static void next_palette_advance(NextMachine *machine)
{
    if ((machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x80) == 0)
    {
        ++machine->palette_index;
        machine->nextregs[NEXT_REG_PALETTE_INDEX] = machine->palette_index;
    }
}

static uint16_t next_read_u16(const uint8_t *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t next_read_u32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static bool next_add_size(size_t *value, size_t amount, size_t limit)
{
    if (*value > limit || amount > limit - *value)
        return false;
    *value += amount;
    return true;
}

static bool next_nex_version(const uint8_t *header, NextNexVersion *version)
{
    if (memcmp(header + 4, "V1.0", 4) == 0)
        *version = NEXT_NEX_VERSION_1_0;
    else if (memcmp(header + 4, "V1.1", 4) == 0)
        *version = NEXT_NEX_VERSION_1_1;
    else if (memcmp(header + 4, "V1.2", 4) == 0 ||
             memcmp(header + 4, "V1R2", 4) == 0) /* Jumping Jim */
        *version = NEXT_NEX_VERSION_1_2;
    else if (memcmp(header + 4, "V1.3", 4) == 0)
        *version = NEXT_NEX_VERSION_1_3;
    else
        return false;
    return true;
}

static unsigned next_nex_flagged_bank_count(const uint8_t *header)
{
    unsigned count = 0;
    for (unsigned bank = 0; bank < NEXT_NEX_BANK_COUNT; ++bank)
    {
        if (header[18 + bank] != 0)
            ++count;
    }
    return count;
}

static size_t next_nex_screen_size(
    const uint8_t *header,
    NextNexVersion version,
    bool *has_palette,
    bool *has_copper)
{
    const uint8_t flags = header[10];
    const uint8_t flags2 = version == NEXT_NEX_VERSION_1_3 ? header[152] : 0;
    size_t size = 0;

    *has_palette = false;
    *has_copper = version == NEXT_NEX_VERSION_1_3 && header[153] != 0;

    if ((flags & 0x01) != 0)
        size += 49152;
    if ((flags & 0x02) != 0)
        size += 6912;
    if ((flags & 0x04) != 0)
        size += 12288;
    if ((flags & 0x08) != 0)
        size += 12288;
    if ((flags & 0x10) != 0)
        size += 12288;

    if (version == NEXT_NEX_VERSION_1_3 && (flags & 0x40) != 0)
    {
        if (flags2 == 1 || flags2 == 2)
            size += 81920;
    }

    /* A palette block accompanies any loading screen unless bit 7
       explicitly suppresses it. */
    *has_palette = flags != 0 && (flags & 0x80) == 0;
    return size;
}

static void next_copy_timex_loading_screen(
    NextMachine *machine, const uint8_t *data)
{
    /* 12288-byte LoRes/HiRes/HiColour screens carry two 6K bitmap halves:
       the first at bank 5 offset 0x0000 (address 0x4000) and the second at
       offset 0x2000 (address 0x6000), leaving the attribute area between. */
    memcpy(machine->ram + 5 * NEXT_NEX_BANK_SIZE, data, 0x1800);
    memcpy(machine->ram + 5 * NEXT_NEX_BANK_SIZE + 0x2000,
           data + 0x1800, 0x1800);
}

static void next_copy_loading_screens(
    NextMachine *machine,
    const uint8_t *data,
    size_t *offset,
    const uint8_t *header,
    NextNexVersion version)
{
    const uint8_t flags = header[10];
    const uint8_t flags2 = version == NEXT_NEX_VERSION_1_3 ? header[152] : 0;

    if ((flags & 0x01) != 0)
    {
        memcpy(machine->ram + 9 * NEXT_NEX_BANK_SIZE, data + *offset, 49152);
        *offset += 49152;
    }
    if ((flags & 0x02) != 0)
    {
        memcpy(machine->ram + 5 * NEXT_NEX_BANK_SIZE, data + *offset, 6912);
        *offset += 6912;
    }
    if ((flags & 0x04) != 0)
    {
        next_copy_timex_loading_screen(machine, data + *offset);
        *offset += 12288;
    }
    if ((flags & 0x08) != 0)
    {
        next_copy_timex_loading_screen(machine, data + *offset);
        *offset += 12288;
    }
    if ((flags & 0x10) != 0)
    {
        next_copy_timex_loading_screen(machine, data + *offset);
        *offset += 12288;
    }
    if (version == NEXT_NEX_VERSION_1_3 && (flags & 0x40) != 0 &&
        (flags2 == 1 || flags2 == 2))
    {
        memcpy(machine->ram + 9 * NEXT_NEX_BANK_SIZE, data + *offset, 81920);
        *offset += 81920;
    }
}

bool next_machine_init(
    NextMachine *machine,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (machine == NULL)
    {
        next_set_error(error_buffer, error_buffer_size, "Invalid Next machine state.");
        return false;
    }

    memset(machine, 0, sizeof(*machine));
    machine->ram = (uint8_t *)calloc(1, NEXT_RUNTIME_BYTES);
    if (machine->ram == NULL)
    {
        next_set_error(error_buffer, error_buffer_size, "Unable to allocate 2 MB of Next RAM.");
        return false;
    }
    machine->framebuffer = (uint32_t *)calloc(
        NEXT_DISPLAY_MAX_WIDTH * NEXT_DISPLAY_HEIGHT, sizeof(uint32_t));
    if (machine->framebuffer == NULL)
    {
        free(machine->ram);
        machine->ram = NULL;
        next_set_error(error_buffer, error_buffer_size, "Unable to allocate the Next framebuffer.");
        return false;
    }
    machine->wifi = next_wifi_create();
    if (machine->wifi == NULL)
    {
        free(machine->ram);
        free(machine->framebuffer);
        machine->ram = NULL;
        machine->framebuffer = NULL;
        next_set_error(error_buffer, error_buffer_size,
                       "Unable to initialize Next host networking.");
        return false;
    }

    machine->initialized = true;
    next_sd_init(&machine->sd_card);
    next_sd_init(&machine->sd_card_2);
    next_rtc_init(&machine->rtc);
    next_dma_init(&machine->dma);
    next_copper_init(&machine->copper_state);
    next_sprite_init(&machine->sprites);
    machine->cpu_pins = z80_init(&machine->cpu);
    machine->audio_num_samples = NEXT_DEFAULT_AUDIO_SAMPLES;
    next_init_audio(machine, NEXT_DEFAULT_SAMPLE_RATE, 0.35f, 0.20f);
    next_init_keyboard(machine);
    /* FPGA declaration init: every port-enable bit set, both reset-type
       bits 1 (read back as 0x8F in $85/$89). */
    memset(&machine->nextregs[0x82], 0xFF, 8);
    machine->nextregs[0x85] = 0x8F;
    machine->nextregs[0x89] = 0x8F;
    next_machine_reset(machine);
    return true;
}

void next_machine_configure_audio(
    NextMachine *machine,
    chips_audio_callback_t callback,
    int sample_rate,
    int num_samples,
    float beeper_volume,
    float ay_volume)
{
    if (machine == NULL || !machine->initialized)
        return;
    if (sample_rate <= 0)
        sample_rate = NEXT_DEFAULT_SAMPLE_RATE;
    if (num_samples <= 0 || num_samples > NEXT_AUDIO_MAX_SAMPLES)
        num_samples = NEXT_DEFAULT_AUDIO_SAMPLES;
    if (num_samples > NEXT_AUDIO_MAX_SAMPLES / 2)
        num_samples = NEXT_AUDIO_MAX_SAMPLES / 2;
    /* Deliver (do not discard) any partial buffer built under the
       previous configuration to the old callback, mirroring the
       classic core's reconfigure path. */
    if (machine->audio_sample_pos > 0 && machine->audio_callback.func != NULL)
    {
        machine->audio_callback.func(
            machine->audio_samples,
            machine->audio_sample_pos,
            machine->audio_callback.user_data);
    }
    machine->audio_callback = callback;
    machine->audio_num_samples = num_samples;
    /* next_init_audio resets the chips; preserve the guest-visible AY
       register banks, DAC levels and panning so reconfiguring a running
       machine does not audibly reset it. */
    {
        uint8_t saved_regs[3][AY38910_NUM_REGISTERS];
        uint8_t saved_addr[3];
        uint8_t saved_dac[4];
        uint8_t saved_pan[3];
        const uint8_t saved_selected = machine->selected_ay;
        for (unsigned chip = 0; chip < 3; ++chip)
        {
            memcpy(saved_regs[chip], machine->ay[chip].reg, sizeof(saved_regs[chip]));
            saved_addr[chip] = machine->ay[chip].addr;
        }
        memcpy(saved_dac, machine->dac, sizeof(saved_dac));
        memcpy(saved_pan, machine->ay_pan, sizeof(saved_pan));
        next_init_audio(machine, sample_rate, beeper_volume, ay_volume);
        for (unsigned chip = 0; chip < 3; ++chip)
        {
            for (unsigned reg = 0; reg < AY38910_NUM_REGISTERS; ++reg)
                ay38910_set_register(&machine->ay[chip], (uint8_t)reg, saved_regs[chip][reg]);
            ay38910_set_addr_latch(&machine->ay[chip], saved_addr[chip]);
            ay38910_set_type(&machine->ay[chip],
                             (machine->nextregs[0x06] & 0x01) != 0
                                 ? AY38910_TYPE_8912 : AY38910_TYPE_YM2149);
        }
        memcpy(machine->dac, saved_dac, sizeof(machine->dac));
        memcpy(machine->ay_pan, saved_pan, sizeof(machine->ay_pan));
        machine->selected_ay = saved_selected;
        machine->audio_ay_dirty = true;
    }
}

void next_machine_discard(NextMachine *machine)
{
    if (machine == NULL)
        return;
    next_wifi_destroy(machine->wifi);
    next_sd_close(&machine->sd_card);
    next_sd_close(&machine->sd_card_2);
    free(machine->ram);
    free(machine->framebuffer);
    memset(machine, 0, sizeof(*machine));
}

bool next_machine_open_sd_image(
    NextMachine *machine,
    const char *path,
    bool writable,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (machine == NULL || !machine->initialized)
    {
        next_set_error(error_buffer, error_buffer_size, "Invalid Next machine state.");
        return false;
    }
    return next_sd_open_image(&machine->sd_card, path, writable,
                              error_buffer, error_buffer_size);
}

void next_machine_reset(NextMachine *machine)
{
    static const uint8_t default_mmu[NEXT_MMU_SLOT_COUNT] = {
        0xFF, 0xFF, 10, 11, 4, 5, 0, 1};

    if (machine == NULL || !machine->initialized)
        return;
    next_wifi_reset(machine->wifi);
    {
        /* Port-decoding enables: internal ($82-$85) reset to all-ones on
           hard reset when bit 31 is clear, otherwise preserved;
           expansion ($86-$89) the opposite way round. */
        const bool internal_hard_reset = (machine->nextregs[0x85] & 0x80) == 0;
        const bool expansion_hard_reset = (machine->nextregs[0x89] & 0x80) != 0;
        uint8_t saved_internal[4] = {0};
        uint8_t saved_expansion[4] = {0};
        for (unsigned i = 0; i < 4; ++i)
        {
            saved_internal[i] = machine->nextregs[0x82 + i];
            saved_expansion[i] = machine->nextregs[0x86 + i];
        }
        memset(machine->nextregs, 0, sizeof(machine->nextregs));
        for (unsigned i = 0; i < 4; ++i)
        {
            machine->nextregs[0x82 + i] = internal_hard_reset ? 0xFF : saved_internal[i];
            machine->nextregs[0x86 + i] = expansion_hard_reset ? 0xFF : saved_expansion[i];
        }
        /* Preserve the reset-type selectors (bit 7) across the reset. */
        if (internal_hard_reset)
            machine->nextregs[0x85] = (uint8_t)((saved_internal[3] & 0x80) | 0x0F);
        if (expansion_hard_reset)
            machine->nextregs[0x89] = (uint8_t)((saved_expansion[3] & 0x80) | 0x0F);
    }
    memcpy(machine->mmu, default_mmu, sizeof(machine->mmu));
    machine->selected_nextreg = 0;
    machine->nextregs[NEXT_REG_MACHINE_ID] = NEXT_MACHINE_ID;
    machine->nextregs[0x01] = 0x33;
    machine->nextregs[NEXT_REG_MACHINE_TYPE] =
        (uint8_t)((NEXT_MACHINE_TYPE & 0xF8) | 0x02);
    machine->reset_type = 0x04;
    machine->nextregs[0x02] = 0x00;
    machine->rom_bank = 0;
    machine->port_7ffd = 0;
    machine->port_1ffd = 0;
    machine->port_dffd = 0;
    machine->timex_video_mode = 0;
    machine->paging_locked = false;
    machine->nextregs[0x05] = 0x71;
    memset(machine->joystick_keys, 0x07, sizeof(machine->joystick_keys));
    machine->nextregs[0x06] = 0xA0;
    machine->nextregs[0x08] = 0x10;
    machine->ula_contention_disabled = false;
    machine->contention_wait = 0;
    machine->ula_bus_latch = 0xFF;
    machine->nextregs[0x0A] = 0x11;
    /* $82-$89 enables were restored above per their bit-31 reset rules. */
    machine->nextregs[0x2C] = 0x80;
    machine->nextregs[0x2D] = 0x80;
    machine->nextregs[0x2E] = 0x80;
    machine->nextregs[0x7F] = 0xFF;
    machine->m1_button_until = 0;
    machine->drive_button_until = 0;
    machine->nextregs[0x0E] = 0x03;
    /* Firmware from the bundled 24.11 emulator kit predates Issue 5. */
    machine->nextregs[0x0F] = 0x01;
    next_select_sd(machine, 0xFF);
    machine->nextregs[NEXT_REG_LAYER2_BASE] = 0x08;
    machine->nextregs[0x13] = 0x0B;
    machine->nextregs[NEXT_REG_GLOBAL_TRANSPARENCY] = 0xE3;
    machine->nextregs[0x42] = 0x07;
    machine->nextregs[0x4A] = 0xE3;
    machine->nextregs[0x4B] = 0xE3;
    machine->nextregs[0x4C] = 0x0F;
    machine->nextregs[0x6E] = 0x2C;
    machine->nextregs[0x6F] = 0x0C;
    machine->pi_gpio_inputs = 0x1FF;
    machine->pi_gpio_driven = 0;
    next_reset_gpio(machine);
    machine->nextregs[0xB8] = 0x83;
    machine->nextregs[0xBB] = 0xCD;
    machine->nextregs[0xC4] = 0x81;
    machine->uart_int_pending = 0;
    machine->uart_int_levels = 0;
    machine->uart_int_until = 0;
    next_ctc_reset(machine);
    for (unsigned slot = 0; slot < NEXT_MMU_SLOT_COUNT; ++slot)
    {
        machine->nextregs[NEXT_REG_MMU0 + slot] = machine->mmu[slot];
    }
    machine->initial_pc = 0;
    machine->initial_sp = 0;
    machine->ticks = 0;
    machine->frame_count = 0;
    machine->frame_tstate = 0;
    machine->raster_subcycle = 0;
    machine->raster_span_start = 0;
    machine->raster_line_offset = 0;
    machine->raster_wide_frame = false;
    next_update_raster(machine);
    machine->int_counter = 0;
    machine->border_color = 0;
    machine->layer2_control = 0;
    machine->layer2_map_control = 0;
    machine->layer2_map_offset = 0;
    machine->raster_pending = 0;
    machine->line_int_pending = false;
    machine->config_mode = true;
    machine->config_page = 0;
    machine->divmmc_automap = false;
    machine->divmmc_automap_pending = false;
    machine->divmmc_control = 0;
    next_multiface_reset(machine);
    machine->framebuffer_width = 320;
    machine->cpu_speed_multiplier = 1 << (machine->nextregs[NEXT_REG_CPU_SPEED] & 3);
    next_dma_reset(&machine->dma);
    next_copper_reset(&machine->copper_state);
    machine->copper_debt = 0;
    next_sprite_reset(&machine->sprites);
    machine->beeper.period = NEXT_BASE_CLOCK_HZ;
    for (unsigned chip = 0; chip < 3; ++chip)
        machine->ay[chip].sample_period = NEXT_BASE_CLOCK_HZ / 2;
    beeper_reset(&machine->beeper);
    next_reset_ay(machine);
    machine->frame_int_disabled = false;
    if (machine->mic_level && machine->tape_output != NULL)
        machine->tape_output(machine->tape_user_data, false, machine->tape_ticks);
    machine->mic_level = false;
    machine->audio_cpu_divider = 0;
    machine->ay_clock_divider = 0;
    machine->audio_sample_pos = 0;
    machine->audio_ay_left = 0.0f;
    machine->audio_ay_right = 0.0f;
    machine->audio_ay_count = 0;
    memset(machine->audio_dc_in, 0, sizeof(machine->audio_dc_in));
    memset(machine->audio_dc_out, 0, sizeof(machine->audio_dc_out));
    memset(machine->dac, 0x80, sizeof(machine->dac));
    next_reset_palettes(machine);
    machine->cpu_pins = z80_reset(&machine->cpu);
    z80_set_z80n_enabled(&machine->cpu, true);
    z80_set_z80n_nextreg_callback(&machine->cpu, next_z80n_write_reg, machine);
    machine->sprite_clip[0] = 0x00;
    machine->sprite_clip[1] = 0xFF;
    machine->sprite_clip[2] = 0x00;
    machine->sprite_clip[3] = 0xBF;
    machine->sprite_clip_index = 0;
    next_sprite_set_clip(&machine->sprites, 0x00, 0xFF, 0x00, 0xBF);
    machine->layer2_clip[0] = 0x00;
    machine->layer2_clip[1] = 0xFF;
    machine->layer2_clip[2] = 0x00;
    machine->layer2_clip[3] = 0xBF;
    machine->layer2_clip_index = 0;
    machine->ula_clip[0] = 0x00;
    machine->ula_clip[1] = 0xFF;
    machine->ula_clip[2] = 0x00;
    machine->ula_clip[3] = 0xBF;
    machine->ula_clip_index = 0;
    machine->tilemap_scroll_x = 0;
    machine->tilemap_scroll_y = 0;
    machine->tilemap_clip[0] = 0x00;
    machine->tilemap_clip[1] = 0x9F;
    machine->tilemap_clip[2] = 0x00;
    machine->tilemap_clip[3] = 0xFF;
    machine->tilemap_clip_index = 0;
    machine->loader_active = machine->loader_rom_loaded;
    next_update_line_interrupt(machine);
}

bool next_machine_load_rom_data(
    NextMachine *machine,
    const uint8_t *rom,
    size_t rom_size,
    const uint8_t *boot_rom,
    size_t boot_rom_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (machine == NULL || !machine->initialized || rom == NULL || boot_rom == NULL)
    {
        next_set_error(error_buffer, error_buffer_size, "Invalid Next ROM data.");
        return false;
    }
    if (rom_size != NEXT_ROM_SIZE || boot_rom_size != NEXT_BOOT_ROM_SIZE)
    {
        next_set_error(error_buffer, error_buffer_size,
                       "Next ROMs must be exactly 64 KB and 8 KB.");
        return false;
    }
    memcpy(machine->rom, rom, NEXT_ROM_SIZE);
    memcpy(machine->divmmc_rom, boot_rom, NEXT_BOOT_ROM_SIZE);
    machine->rom_loaded = true;
    return true;
}

bool next_machine_load_loader_rom_data(
    NextMachine *machine,
    const uint8_t *loader_rom,
    size_t loader_rom_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (machine == NULL || !machine->initialized || loader_rom == NULL ||
        loader_rom_size != NEXT_BOOT_ROM_SIZE)
    {
        next_set_error(error_buffer, error_buffer_size,
                       "The Next FPGA loader ROM must be exactly 8 KB.");
        return false;
    }
    memcpy(machine->loader_rom, loader_rom, NEXT_BOOT_ROM_SIZE);
    machine->loader_rom_loaded = true;
    machine->loader_active = true;
    return true;
}

static bool next_layer2_redirect(const NextMachine *machine, uint16_t address,
                                 uint8_t *page, size_t *offset)
{
    const unsigned region = address >> 14;
    const unsigned segment = (machine->layer2_map_control >> 6) & 3;
    unsigned base;
    unsigned bank;

    if (region == 3 || (region != 0 && segment != 3))
        return false;
    base = (machine->layer2_map_control & 0x08) != 0
               ? machine->nextregs[NEXT_REG_LAYER2_SHADOW]
               : machine->nextregs[NEXT_REG_LAYER2_BASE];
    bank = (base & 0x7F) + (segment == 3 ? region : segment) +
           machine->layer2_map_offset;
    if (bank >= 128)
        return false;
    *page = (uint8_t)(bank * 2 + ((address & 0x3FFF) >= NEXT_MMU_SLOT_SIZE));
    *offset = address & (NEXT_MMU_SLOT_SIZE - 1);
    return true;
}

uint8_t next_machine_read_memory(const NextMachine *machine, uint16_t address)
{
    const unsigned slot = address >> 13;
    const uint8_t page = machine->mmu[slot];
    const size_t offset = address & (NEXT_MMU_SLOT_SIZE - 1);

    /* Above 16K only Layer 2's 48K read mapping can override the MMU. */
    if (address >= 0x4000 &&
        (address >= 0xC000 || (machine->layer2_map_control & 0xC4) != 0xC4))
    {
        return next_runtime_ram_page_const(machine, page)[offset];
    }

    if (machine->loader_active && slot == 0 && machine->loader_rom_loaded)
    {
        return machine->loader_rom[offset];
    }
    /* A paged Multiface overrides divMMC and the ROM: ROM at 0x0000-0x1FFF,
       RAM at 0x2000-0x3FFF. */
    if (machine->multiface_paged && address < 0x4000)
    {
        return machine->multiface_mem[address];
    }
    if (!machine->loader_active &&
        ((machine->divmmc_control & 0x80) != 0 || machine->divmmc_automap) &&
        address < 0x4000)
    {
        if (address < 0x2000)
        {
            if ((machine->divmmc_control & 0xC0) == 0x40)
            {
                return machine->divmmc_ram[3 * NEXT_BOOT_ROM_SIZE + offset];
            }
            return machine->divmmc_rom[offset];
        }
        return machine->divmmc_ram[(size_t)(machine->divmmc_control & 0x0F) * NEXT_BOOT_ROM_SIZE + offset];
    }
    if (machine->config_mode && address < 0x4000)
    {
        const size_t config_offset = address & 0x3FFF;
        if ((machine->config_page & 0x80) != 0)
            return machine->ram[NEXT_RAM_SIZE +
                (size_t)(machine->config_page & 0x7F) * 0x4000 + config_offset];
        if (machine->config_page <= 3)
        {
            return machine->rom[(size_t)machine->config_page * 0x4000 + config_offset];
        }
        if (machine->config_page == 4)
        {
            return config_offset < NEXT_BOOT_ROM_SIZE
                       ? machine->divmmc_rom[config_offset]
                       : 0xFF;
        }
        if (machine->config_page == 5)
        {
            return machine->multiface_mem[config_offset];
        }
        if (machine->config_page == 6 || machine->config_page == 7)
        {
            return machine->alt_rom[machine->config_page - 6][config_offset];
        }
        if (machine->config_page >= 8 && machine->config_page <= 0x0F)
        {
            return machine->divmmc_ram[(size_t)(machine->config_page - 8) * 0x4000 + config_offset];
        }
        if (machine->config_page >= 0x10 && machine->config_page <= 0x7F)
        {
            /* SRAM bank 16 is Next RAM bank 0, after the ROMs and divMMC RAM. */
            return next_sram_ram_page(machine, (uint8_t)((machine->config_page - 0x10) * 2 +
                   config_offset / NEXT_MMU_SLOT_SIZE))[config_offset & (NEXT_MMU_SLOT_SIZE - 1)];
        }
    }
    if ((machine->layer2_map_control & 0x04) != 0)
    {
        uint8_t layer2_page;
        size_t layer2_offset;
        if (next_layer2_redirect(machine, address, &layer2_page, &layer2_offset))
            return next_sram_ram_page(machine, layer2_page)[layer2_offset];
    }
    if (address < 0x4000 && page == 0xFF &&
        (machine->nextregs[NEXT_REG_ALT_ROM] & 0xC0) == 0x80)
    {
        unsigned bank = machine->rom_bank & 1;
        if ((machine->nextregs[NEXT_REG_ALT_ROM] & 0x20) != 0)
            bank = 1;
        else if ((machine->nextregs[NEXT_REG_ALT_ROM] & 0x10) != 0)
            bank = 0;
        return machine->alt_rom[bank][address];
    }
    if (page == 0xFF && slot < 2 && machine->rom_loaded)
    {
        unsigned bank = machine->rom_bank;
        const uint8_t alt = machine->nextregs[NEXT_REG_ALT_ROM];
        if ((alt & 0xC0) != 0x80 && (alt & 0xC0) != 0xC0)
        {
            /* With alt-ROM disabled the lock bits pin the normal ROM
               bank to 1..3 regardless of the $7FFD/$1FFD selection. */
            const unsigned lock = (alt >> 4) & 3;
            if (lock != 0)
                bank = lock;
        }
        return machine->rom[(size_t)bank * NEXT_NEX_BANK_SIZE + address];
    }
    return next_runtime_ram_page_const(machine, page)[offset];
}

static void next_write_ram_page(NextMachine *machine, uint8_t page, size_t offset,
                                uint8_t value, bool physical)
{
    uint8_t *const sram = next_sram_ram_page(machine, page);
    uint8_t *const logical = next_runtime_ram_page(machine, page);
    uint8_t *byte = (physical ? sram : logical) + offset;
    if (*byte == value) return;
    const unsigned screen_page = (machine->port_7ffd & 8) != 0 ? 14 : 10;
    const unsigned timex = machine->timex_video_mode & 7;
    const bool lores = (machine->nextregs[0x15] & 0x80) != 0;
    const bool ula_write = (machine->nextregs[0x68] & 0x80) == 0 &&
        ((page == screen_page && offset < 6912) ||
         (page == screen_page + 1 && (lores || timex == 1 || timex == 2 || timex == 6)));
    const unsigned layer2_bank = ((page >> 1) - machine->nextregs[NEXT_REG_LAYER2_BASE]) & 0x7F;
    const unsigned layer2_mode = (machine->nextregs[NEXT_REG_LAYER2_MODE] >> 4) & 3;
    if ((ula_write && (!physical || sram == logical)) ||
        ((physical || sram == logical) && (machine->layer2_control & 2) != 0 &&
         layer2_bank < (layer2_mode == 0 ? 3u : 5u)))
        next_flush_before_video_write(machine);
    *byte = value;
}

static void next_write_ram(NextMachine *machine, uint8_t page, size_t offset, uint8_t value)
{
    next_write_ram_page(machine, page, offset, value, false);
}

/* FPGA configuration and physical DMA see SRAM rather than the MMU.
   The ULA's BRAM shadows the first three screen pages on the CPU bus. */
static uint8_t *next_sram_byte(NextMachine *machine, uint32_t address)
{
    address &= 0x3FFFFF;
    if (address >= 0x200000)
        return machine->ram + NEXT_RAM_SIZE + address - 0x200000;
    if (address >= 0x40000)
    {
        const uint32_t offset = address - 0x40000;
        return next_sram_ram_page(machine, (uint8_t)(offset / NEXT_MMU_SLOT_SIZE)) +
               (offset & (NEXT_MMU_SLOT_SIZE - 1));
    }
    if (address < 0x10000)
        return machine->rom + address;
    if (address < 0x12000)
        return machine->divmmc_rom + address - 0x10000;
    if (address < 0x14000)
        return machine->sram_divmmc_upper + address - 0x12000;
    if (address < 0x18000)
        return machine->multiface_mem + address - 0x14000;
    if (address < 0x20000)
        return machine->alt_rom[(address >> 14) & 1] + (address & 0x3FFF);
    return machine->divmmc_ram + address - 0x20000;
}

uint8_t next_machine_read_sram(NextMachine *machine, uint32_t address)
{
    return *next_sram_byte(machine, address);
}

void next_machine_write_sram(NextMachine *machine, uint32_t address, uint8_t value)
{
    address &= 0x3FFFFF;
    if (address >= 0x40000 && address < 0x200000)
    {
        const uint32_t offset = address - 0x40000;
        const uint8_t page = (uint8_t)(offset / NEXT_MMU_SLOT_SIZE);
        next_write_ram_page(machine, page, offset & (NEXT_MMU_SLOT_SIZE - 1), value, true);
        return;
    }
    *next_sram_byte(machine, address) = value;
}

void next_machine_write_memory(NextMachine *machine, uint16_t address, uint8_t value)
{
    const unsigned slot = address >> 13;
    const uint8_t page = machine->mmu[slot];
    const size_t offset = address & (NEXT_MMU_SLOT_SIZE - 1);

    /* Above 16K only Layer 2's 48K write mapping can override the MMU. */
    if (address >= 0x4000 &&
        (address >= 0xC000 || (machine->layer2_map_control & 0xC1) != 0xC1))
    {
        next_write_ram(machine, page, offset, value);
        return;
    }

    if (machine->multiface_paged && address < 0x4000)
    {
        if (address >= 0x2000)
            machine->multiface_mem[address] = value;
        return;
    }
    if (machine->loader_active && address < 0x2000)
    {
        /* The loader ROM window is read-only, mirroring the read path;
           writes must not fall through to the MMU RAM page. */
        return;
    }
    if (!machine->loader_active &&
        ((machine->divmmc_control & 0x80) != 0 || machine->divmmc_automap) &&
        address < 0x4000)
    {
        /* CONMEM selects ROM and writable banked RAM. During MAPRAM
           automapping bank 3 acts as ROM, including its upper alias. */
        const unsigned bank = machine->divmmc_control & 0x0F;
        const bool mapram = (machine->divmmc_control & 0xC0) == 0x40;
        if (address >= 0x2000 && !(mapram && bank == 3))
            machine->divmmc_ram[bank * NEXT_BOOT_ROM_SIZE + offset] = value;
        return;
    }

    if (machine->config_mode && address < 0x4000)
    {
        const size_t config_offset = address & 0x3FFF;
        if ((machine->config_page & 0x80) != 0)
        {
            next_machine_write_sram(machine, 0x200000u +
                (uint32_t)(machine->config_page & 0x7F) * 0x4000u + (uint32_t)config_offset, value);
            return;
        }
        if (machine->config_page <= 3)
        {
            machine->rom[(size_t)machine->config_page * 0x4000 + config_offset] = value;
        }
        else if (machine->config_page == 4 && config_offset < NEXT_BOOT_ROM_SIZE)
        {
            machine->divmmc_rom[config_offset] = value;
        }
        else if (machine->config_page == 5)
        {
            machine->multiface_mem[config_offset] = value;
        }
        else if (machine->config_page == 6 || machine->config_page == 7)
        {
            machine->alt_rom[machine->config_page - 6][config_offset] = value;
        }
        else if (machine->config_page >= 8 && machine->config_page <= 0x0F)
        {
            machine->divmmc_ram[(size_t)(machine->config_page - 8) * 0x4000 + config_offset] = value;
        }
        else if (machine->config_page >= 0x10 && machine->config_page <= 0x7F)
        {
            next_machine_write_sram(machine, (uint32_t)machine->config_page * 0x4000u +
                                             (uint32_t)config_offset, value);
        }
        return;
    }

    if ((machine->layer2_map_control & 0x01) != 0)
    {
        uint8_t layer2_page;
        size_t layer2_offset;
        if (next_layer2_redirect(machine, address, &layer2_page, &layer2_offset))
        {
            next_write_ram_page(machine, layer2_page, layer2_offset, value, true);
            return;
        }
    }

    if (address < 0x4000 && page == 0xFF &&
        (machine->nextregs[NEXT_REG_ALT_ROM] & 0xC0) == 0xC0)
    {
        unsigned bank = machine->rom_bank & 1;
        if ((machine->nextregs[NEXT_REG_ALT_ROM] & 0x20) != 0)
            bank = 1;
        else if ((machine->nextregs[NEXT_REG_ALT_ROM] & 0x10) != 0)
            bank = 0;
        machine->alt_rom[bank][address] = value;
        return;
    }
    if (page == 0xFF && slot < 2)
        return;
    next_write_ram(machine, page, offset, value);
}

static void next_set_rom_bank(NextMachine *machine, uint8_t bank)
{
    machine->rom_bank = bank;
}

static bool next_pi_spi_selected(const NextMachine *machine)
{
    return (machine->nextregs[0xA0] & 1) && (machine->sd_chip_select & 3) == 3 &&
           (machine->sd_chip_select & 12) != 12;
}

static uint8_t next_pi_spi_transfer(NextMachine *machine, uint8_t data)
{
    machine->pi_spi_mosi = data & 1;
    const unsigned chip = (machine->sd_chip_select >> 2) & 1;
    if (machine->pi_spi_exchange)
        return machine->pi_spi_exchange(machine->pi_spi_user_data, chip, data);
    /* An unconnected MISO line floats high. */
    return (machine->pi_gpio_driven & ~machine->pi_gpio_inputs & (1u << 9)) ? 0 : 255;
}

static uint8_t next_pi_gpio(const NextMachine *machine, uint8_t reg)
{
    const unsigned bank = reg - 0x98;
    const uint8_t oe = machine->nextregs[0x90 + bank];
    const uint8_t inputs = (uint8_t)(machine->pi_gpio_inputs >> (bank * 8));
    uint8_t pins = (machine->nextregs[reg] & oe) | (inputs & ~oe);
    const uint8_t peripheral = machine->nextregs[0xA0];
    if ((peripheral & 8) && bank == 0)
    {
        const uint8_t bus = (next_rtc_read_sda(&machine->rtc) ? 4 : 0) | (machine->rtc.scl ? 8 : 0);
        pins = (pins & ~0x0C) | (inputs & bus);
    }
    if (peripheral & 1)
    {
        /* CE1, CE0, MISO, MOSI, SCLK on pins 7..11. SCLK idles low. */
        if (bank == 0)
            pins = (pins & 0x7F) | ((machine->sd_chip_select & 8) << 4);
        if (bank == 1)
        {
            const uint8_t miso = (machine->pi_gpio_driven & (1u << 9)) ? inputs & 2 : 2;
            pins = (pins & 0xF0) | ((machine->sd_chip_select >> 2) & 1) |
                   miso | (machine->pi_spi_mosi << 2);
        }
    }
    if ((peripheral & 0x20) && !next_pi_redirected(machine))
    {
        const uint8_t uart = next_wifi_pi_pins(machine->wifi, !(peripheral & 0x10));
        if (bank == 1)
            pins = (uint8_t)((pins & 0x3F) | (uart << 6));
        if (bank == 2 && (uart & 0x10))
            pins = (pins & ~3) | ((uart >> 2) & 3);
    }
    if (bank == 2 && next_pi_i2s_enabled(machine))
    {
        /* GPIO18/19 are BCK/WS inputs; GPIO20/21 follow $A2 bit 4, with
           the FPGA TX data on the output side. */
        const uint8_t ctl = machine->nextregs[0xA2];
        const uint8_t bck = (uint8_t)((machine->pi_gpio_inputs >> 18) & 1);
        const uint8_t ws = (uint8_t)((machine->pi_gpio_inputs >> 19) & 1);
        const uint8_t in20 = (uint8_t)((machine->pi_gpio_inputs >> 20) & 1);
        const uint8_t in21 = (uint8_t)((machine->pi_gpio_inputs >> 21) & 1);
        const uint8_t tx_sd = (uint8_t)((machine->pi_i2s_tx_shift >> 12) & 1);
        const uint8_t side20 = (ctl & 0x10) ? tx_sd : in20;
        const uint8_t side21 = (ctl & 0x10) ? in21 : tx_sd;
        pins = (uint8_t)((pins & ~0x3C) | (bck << 2) | (ws << 3) |
                         (side20 << 4) | (side21 << 5));
    }
    return pins;
}

uint8_t next_machine_read_nextreg(const NextMachine *machine, uint8_t reg)
{
    if (reg >= 0x98 && reg <= 0x9B)
        return next_pi_gpio(machine, reg);
    if (reg == 0xA9)
        return (machine->nextregs[0xA8] & 1) ? machine->nextregs[reg] : 5;
    if (reg == NEXT_REG_MACHINE_TYPE)
        return (uint8_t)((machine->nextregs[reg] & 0x7F) | (machine->palette_second_write ? 0x80 : 0));
    if (reg == 0x10)
        return (uint8_t)((machine->tape_ticks < machine->drive_button_until ? 2 : 0) |
                         (machine->tape_ticks < machine->m1_button_until ? 1 : 0));
    if (reg == 0xB2)
    {
        /* FPGA readback is JOY(10:8) & JOY(11) per pad: X,Z,Y,MODE in
           bits 7:4 (right) and 3:0 (left). The internal mask keeps the
           JOY vector order (bit11=MODE, 10=X, 9=Z, 8=Y), so rotate. */
        const uint8_t left = (uint8_t)(machine->joystick_mask[0] >> 8);
        const uint8_t right = (uint8_t)(machine->joystick_mask[1] >> 8);
        const uint8_t reorder = (uint8_t)(((left & 0x07) << 1) | ((left >> 3) & 1));
        const uint8_t reorder_right = (uint8_t)(((right & 0x07) << 1) | ((right >> 3) & 1));
        return (uint8_t)((reorder_right << 4) | reorder);
    }
    if (reg == 0xC0)
        return (uint8_t)((machine->nextregs[reg] & 0xE9) | (machine->cpu.im << 1));
    if (reg == 0xC9)
        return machine->nextregs[0xC9] | machine->ctc_pending |
               ((machine->im2_in_service >> 3) & 0x0F);
    if (reg == 0xC8)
        return (machine->nextregs[0xC8] | machine->raster_pending) & 3;
    if (reg == 0x20)
        return (uint8_t)((next_machine_read_nextreg(machine, 0xC8) << 6) |
                         (next_machine_read_nextreg(machine, 0xC9) & 0x0F));
    if (reg == 0xCA)
        return machine->nextregs[0xCA] |
               ((machine->nextregs[0xC0] & 1) != 0 ? machine->uart_int_pending : 0);
    if (reg == 0x08)
    {
        return (uint8_t)((machine->nextregs[0x08] & 0x3F) |
                         (machine->ula_contention_disabled ? 0x40 : 0) |
                         (machine->paging_locked ? 0x00 : 0x80));
    }
    if (reg == NEXT_REG_PALETTE_INDEX)
    {
        return machine->palette_index;
    }
    if (reg == NEXT_REG_PALETTE_VALUE_8)
    {
        const unsigned palette =
            (machine->nextregs[NEXT_REG_PALETTE_CONTROL] >> 4) & 7;
        return (uint8_t)(machine->hw_palette[palette][machine->palette_index] >> 1);
    }
    if (reg == NEXT_REG_PALETTE_VALUE_9)
    {
        const unsigned palette =
            (machine->nextregs[NEXT_REG_PALETTE_CONTROL] >> 4) & 7;
        /* Second-byte readback: priority bits 7-6 over colour bit 0. */
        return (uint8_t)(((machine->hw_palette_priority[palette][machine->palette_index] & 3) << 6) |
                         (machine->hw_palette[palette][machine->palette_index] & 1));
    }
    if (reg == NEXT_REG_CPU_SPEED)
    {
        /* Bits 5-4 read back the actual running speed (after any
           expansion-bus cap); bits 7:6 and 3:2 are reserved. */
        const unsigned actual = machine->cpu_speed_multiplier >= 8 ? 3 :
                                machine->cpu_speed_multiplier >= 4 ? 2 :
                                machine->cpu_speed_multiplier >= 2 ? 1 : 0;
        return (uint8_t)((machine->nextregs[reg] & 0x03) | (actual << 4));
    }
    if (reg == 0x22)
    {
        /* The live INT pin includes all sources, even with IFF1 clear. */
        return (uint8_t)((machine->nextregs[reg] & 0x07) |
                         ((machine->cpu_pins & Z80_INT) ? 0x80 : 0));
    }
    if (reg == 0xB0 || reg == 0xB1)
    {
        /* Extended keys are derived from the host keyboard state (the
           Next's extra membrane keys have no classic-matrix equivalent
           for INV/TRUE VIDEO, CAPS LOCK and EXTEND, which read clear).
           Key codes are the shared spectrum_key_down codes. */
        bool pressed[256] = {false};
        for (unsigned i = 0; i < KBD_MAX_PRESSED_KEYS; ++i)
        {
            const key_state_t *key = &machine->keyboard.key_buffer[i];
            if (key->mask != 0 && key->key >= 0 && key->key < KBD_MAX_KEYS)
                pressed[key->key] = true;
        }
        if (reg == 0xB0)
        {
            return (uint8_t)((pressed[';'] ? 0x80 : 0) | (pressed['"'] ? 0x40 : 0) |
                             (pressed[','] ? 0x20 : 0) | (pressed['.'] ? 0x10 : 0) |
                             (pressed[0x0B] ? 0x08 : 0) | (pressed[0x0A] ? 0x04 : 0) |
                             (pressed[0x08] ? 0x02 : 0) | (pressed[0x09] ? 0x01 : 0));
        }
        return (uint8_t)((pressed[0x0C] ? 0x80 : 0) | (pressed[0x07] ? 0x40 : 0) |
                         ((pressed[1] && pressed[' ']) ? 0x20 : 0) |
                         ((pressed[2] && pressed['9']) ? 0x04 : 0));
    }
    if (reg == 0x85 || reg == 0x89)
        /* Bit 7 reset-type selector, bits 6:4 read 0, low nibble enables. */
        return (uint8_t)(machine->nextregs[reg] & 0x8F);
    if (reg == 0x81)
        /* Bit 7 is live ROMCS_n (no peripheral asserts it here), bit 2
           reads 0 and the speed bits are forced to 00 by the FPGA. */
        return (uint8_t)(0x80 | (machine->nextregs[reg] & 0x78));
    if (reg == 0x2F)
        return (uint8_t)(machine->nextregs[reg] & 0x03);
    if (reg == 0x6E || reg == 0x6F)
        return (uint8_t)(machine->nextregs[reg] & 0x3F);
    if (reg >= NEXT_REG_MMU0 && reg <= NEXT_REG_MMU7)
    {
        return machine->mmu[reg - NEXT_REG_MMU0];
    }
    if (reg == NEXT_REG_LAYER2_CONTROL)
    {
        return (uint8_t)(((machine->layer2_control & 0x02) != 0 ? 0x80 : 0) |
                         ((machine->port_7ffd & 0x08) != 0 ? 0x40 : 0) |
                         (machine->timex_video_mode & 0x3F));
    }
    if (reg == NEXT_REG_ROM_MAPPING)
    {
        /* Bit 0 is $1FFD.1 in all-RAM mode, $7FFD.4 otherwise. */
        const unsigned bit0 = (machine->port_1ffd & 1) != 0
            ? (machine->port_1ffd >> 1) & 1
            : (machine->port_7ffd >> 4) & 1;
        return (uint8_t)(((machine->port_dffd & 1) << 7) |
                         ((machine->port_7ffd & 7) << 4) | 0x08 |
                         ((machine->port_1ffd & 1) << 2) |
                         ((machine->port_1ffd & 4) >> 1) |
                         bit0);
    }
    if (reg == NEXT_REG_COPPER_CURSOR_LOW)
    {
        return (uint8_t)(machine->copper_state.write_ptr & 0xFF);
    }
    if (reg == NEXT_REG_COPPER_CURSOR_HIGH)
    {
        return (uint8_t)(((machine->copper_state.write_ptr >> 8) & 0x07) |
                         ((machine->copper_state.mode & 0x03) << 6));
    }
    if (reg == 0x1E || reg == 0x1F)
    {
        const unsigned clock = machine->frame_tstate * 8 /
            (unsigned)machine->cpu_speed_multiplier + machine->raster_subcycle;
        const unsigned row = clock / (machine->raster_dots * 2);
        const unsigned line = (row + machine->raster_lines - machine->raster_paper_row +
                               machine->raster_line_offset) % machine->raster_lines;
        return reg == 0x1E ? (uint8_t)(line >> 8) : (uint8_t)(line & 0xFF);
    }
    if (reg == 0x19)
    {
        return machine->sprite_clip[machine->sprite_clip_index & 3];
    }
    if (reg == 0x18)
    {
        return machine->layer2_clip[machine->layer2_clip_index & 3];
    }
    if (reg == 0x1A)
    {
        return machine->ula_clip[machine->ula_clip_index & 3];
    }
    if (reg == 0x1B)
    {
        return machine->tilemap_clip[machine->tilemap_clip_index & 3];
    }
    if (reg == 0x1C)
    {
        return (uint8_t)(((machine->tilemap_clip_index & 3) << 6) |
                         ((machine->ula_clip_index & 3) << 4) |
                         ((machine->sprite_clip_index & 3) << 2) |
                         (machine->layer2_clip_index & 3));
    }
    if (reg == 0xA2)
        /* Bit 5 reads 0 and the dead slave bit 1 reads 1 (zxnext.vhd). */
        return (uint8_t)((machine->nextregs[reg] & 0xDD) | 0x02);
    if (reg == 0x2C || reg == 0x2D || reg == 0x2E)
    {
        /* Live Pi levels: $2C/$2E return bits 9:2 and latch bits 1:0
           (shared) for $2D. Writes remain the DAC channel registers. */
        NextMachine *mutable_machine = (NextMachine *)machine;
        unsigned left, right;
        next_pi_audio_levels(machine, &left, &right);
        if (reg == 0x2C)
        {
            mutable_machine->pi_i2s_low2 = (uint8_t)(left & 3);
            return (uint8_t)(left >> 2);
        }
        if (reg == 0x2E)
        {
            mutable_machine->pi_i2s_low2 = (uint8_t)(right & 3);
            return (uint8_t)(right >> 2);
        }
        return (uint8_t)(machine->pi_i2s_low2 << 6);
    }
    return machine->nextregs[reg];
}

/* CPU-cycle counters are expressed at the active Z80 clock. Preserve their
   position within the video/audio interval when software changes turbo speed
   part-way through a frame. */
static void next_set_cpu_speed(NextMachine *machine, uint8_t value)
{
    const uint32_t old_multiplier =
        machine->cpu_speed_multiplier > 0
            ? (uint32_t)machine->cpu_speed_multiplier
            : 1u;
    const uint32_t programmed = 1u << (value & 0x03);
    /* The expansion bus caps the CPU at 3.5 MHz while it is enabled
       ($80 bit 7). $81 bit 4 only propagates the clock to the bus; the
       FPGA fixes the bus speed at 00 regardless of $81 bits 1:0. */
    const uint32_t cap = (machine->nextregs[0x80] & 0x80) != 0 ? 1u : 8u;
    const uint32_t new_multiplier = programmed < cap ? programmed : cap;

    if (new_multiplier != old_multiplier)
    {
        const unsigned clock = machine->frame_tstate * (8 / old_multiplier) +
                               machine->raster_subcycle;
        machine->frame_tstate = clock / (8 / new_multiplier);
        machine->raster_subcycle = clock % (8 / new_multiplier);
        if (machine->dma.active_burst && machine->dma.prescaler != 0 &&
            machine->dma.next_due > machine->ticks)
        {
            /* Rescale only when the prescaler wait dominated the byte
               period at the old speed; byte-cycle-bound periods are
               speed-independent in cycle units (dma.vhd prescaler
               timer only inserts wait beyond the byte cycles). */
            const NextDma *dma = &machine->dma;
            const bool fill = !dma->z80_mode && (dma->ddma_flags & 8) != 0;
            const uint32_t byte_cycles = fill
                ? (dma->a_to_b ? dma->b_cycle_len : dma->a_cycle_len)
                : (uint32_t)dma->a_cycle_len + dma->b_cycle_len;
            const uint64_t prescaler_tstates =
                4ull * dma->prescaler * old_multiplier;
            if (prescaler_tstates > byte_cycles)
            {
                machine->dma.next_due = machine->ticks +
                    ((machine->dma.next_due - machine->ticks) * new_multiplier +
                     old_multiplier - 1) / old_multiplier;
            }
        }
        machine->audio_cpu_divider = (int)((uint64_t)(unsigned)machine->audio_cpu_divider * new_multiplier /
                                           old_multiplier);
    }
    machine->nextregs[NEXT_REG_CPU_SPEED] = value & 0x03;
    machine->cpu_speed_multiplier = (int)new_multiplier;
    if (new_multiplier != old_multiplier)
        next_update_line_interrupt(machine);
}

static void next_machine_sync_uart(NextMachine *machine)
{
    next_wifi_advance(machine->wifi, machine->tape_ticks,
                      next_system_clocks[machine->nextregs[0x11] & 7]);
    const uint8_t status = next_wifi_interrupt_status(machine->wifi);
    const uint8_t enabled = machine->nextregs[0xC6];
    uint8_t pending = status & enabled & 0x77;
    if ((enabled & 2) != 0)
        pending &= (uint8_t)~1;
    if ((enabled & 0x20) != 0)
        pending &= (uint8_t)~0x10;
    machine->nextregs[0xCA] |= (status & ~machine->uart_int_levels & 0x77) |
                              (pending & ~machine->uart_int_pending);
    machine->uart_int_levels = status;
    if ((pending & ~machine->uart_int_pending) != 0)
        machine->uart_int_until = machine->tape_ticks + 32;
    machine->uart_int_pending = pending;
}

static void next_write_nextreg(NextMachine *machine, uint8_t reg, uint8_t value)
{
    /* The FPGA core-version bytes are read-only.  Nextoid probes NR$00 by
       writing it, however, so preserve that compatibility behaviour while
       protecting the version it subsequently checks. */
    if (reg == 0x00 || reg == 0x01 || reg == 0x0E || reg == 0x0F)
        return;
    /* $05 joystick modes are stored verbatim per stick (mode 111 is the
       user-defined-keys type); pin I/O mode is $0B, not $05. In Pentagon
       timing the FPGA forces the 50/60 Hz bit to 0 on store. */
    if (reg == 0x05 && (((machine->nextregs[0x03] >> 4) & 7) >= 4))
        value &= (uint8_t)~0x04;
    if (reg == 0x0A)
        value &= (uint8_t)~0x04; /* reserved bit reads back 0 */
    if (reg == 0x0A && !machine->config_mode)
        value = (uint8_t)((value & ~0xE0) | (machine->nextregs[reg] & 0xE0));
    if (reg == 0x11)
    {
        if (!machine->config_mode) return;
        next_machine_sync_uart(machine);
        value &= 7;
        const int old_clock = machine->beeper.period;
        const int new_clock = (int)((next_system_clocks[value] + 4) / 8);
        machine->beeper.counter = (int)((int64_t)machine->beeper.counter * new_clock / old_clock);
        machine->beeper.period = new_clock;
        for (unsigned chip = 0; chip < 3; ++chip)
        {
            ay38910_t *ay = &machine->ay[chip];
            ay->sample_counter = (int)((int64_t)ay->sample_counter * (new_clock / 2) /
                                       ay->sample_period);
            ay->sample_period = new_clock / 2;
        }
    }
    if (reg == 0xC6)
    {
        machine->nextregs[reg] = value & 0x77;
        next_machine_sync_uart(machine);
        return;
    }
    if (reg == 0x2B && (machine->nextregs[0x28] & 0x81) == 0x80)
    {
        const unsigned address = machine->nextregs[0x29]++;
        if (address < 32 && (address & 15) < 12)
            machine->joystick_keys[address >> 4][address & 15] = value & 0x3F;
    }
    if (reg == 0xC5)
    {
        machine->nextregs[reg] = value;
        return;
    }
    if (reg == 0xC0 && ((value ^ machine->nextregs[reg]) & 1) != 0)
    {
        machine->raster_pending = 0;
        machine->ctc_pending = 0;
        machine->im2_in_service = 0;
        machine->ctc_int_until = 0;
    }
    if (reg == 0x20)
    {
        const uint8_t raster = value >> 6;
        machine->nextregs[0xC8] |= raster; /* Status latches unmasked. */
        /* Pending/pulse only for sources $C4 enables, mirroring the
           tick path in next_raster_interrupt. */
        const uint8_t enabled = raster & machine->nextregs[0xC4];
        if (machine->nextregs[0xC0] & 1)
            machine->raster_pending |= enabled;
        else if (enabled)
            next_interrupt_pulse(machine);
        next_ctc_interrupt(machine, value & 0x0F);
        return;
    }
    if (reg == 0xC8)
    {
        machine->nextregs[reg] &= (uint8_t)~value;
        return;
    }
    /* $C4 enables ULA interrupts where $22 disables them. */
    if (reg == 0xC4)
    {
        machine->nextregs[reg] = value & 0x83;
        reg = 0x22;
        value = (machine->nextregs[reg] & 1) | (value & 2) | ((value & 1) ? 0 : 4);
    }
    if (reg == 0x22)
    {
        value &= 7;
        machine->nextregs[0xC4] = (machine->nextregs[0xC4] & 0x80) |
                                  (value & 2) | ((value & 4) ? 0 : 1);
    }
    if (reg == NEXT_REG_LAYER2_BASE || reg == NEXT_REG_LAYER2_SHADOW) value &= 0x7F;
    if (reg == NEXT_REG_LAYER2_MODE) value &= 0x3F;
    if (reg == 0x71) value &= 1;
    if (reg == 0xCA || reg == 0xC9)
    {
        machine->nextregs[reg] &= (uint8_t)~value;
        if (reg == 0xC9)
        {
            /* Clearing a channel also drops its in-service bit so the
               readback (pending | in-service) does not resurrect it. */
            for (unsigned channel = 0; channel < 4; ++channel)
            {
                if ((value & (1u << channel)) != 0)
                    machine->im2_in_service &= (uint16_t)~(1u << (3 + channel));
            }
            machine->ctc_pending &= (uint8_t)~value;
        }
        return;
    }
    if (reg == 0x90) value &= 0xFC;
    if (reg == 0x0B) value &= 0xB1; /* enable, mode bits 5:4, parameter */
    if (reg == 0x93 || reg == 0x9B) value &= 0x0F;
    if (reg == 0xA0) value &= 0x39;
    if (reg == 0xA8) value &= 1;
    if (reg == 0xA9) value = (value & 1) | 4;
    if (reg == 0xA0 || reg == 0x0B)
        next_machine_sync_uart(machine);
    if (reg == NEXT_REG_RESET)
    {
        if (!(value & 2))
        {
            next_machine_sync_uart(machine);
            next_wifi_esp_reset(machine->wifi, (value & 0x80) != 0,
                                !(next_machine_read_nextreg(machine, 0xA9) & 1));
        }
        if ((value & 0x02) != 0)
        {
            /* Guest hard reset asserts the same core reset list as the
               other reset paths: only $06 hotkey bits 7/5, $08 bit 6 and
               $09 sprite-tie are forced; the audio bits of $06/$08/$09
               and $11 survive (zxnext.vhd reset process). */
            const uint8_t saved_06 = machine->nextregs[0x06];
            const uint8_t saved_08 = machine->nextregs[0x08];
            const uint8_t saved_09 = machine->nextregs[0x09];
            const uint8_t saved_11 = machine->nextregs[0x11];
            next_machine_reset(machine);
            machine->nextregs[0x06] = (uint8_t)((saved_06 & (uint8_t)~0xA0) | 0xA0);
            machine->nextregs[0x08] = (uint8_t)(saved_08 & (uint8_t)~0x40);
            machine->nextregs[0x09] = (uint8_t)(saved_09 & (uint8_t)~0x10);
            machine->nextregs[0x11] = saved_11;
            machine->beeper.period = (int)next_machine_base_clock_hz(machine);
            for (unsigned chip = 0; chip < 3; ++chip)
                machine->ay[chip].sample_period = machine->beeper.period / 2;
            {
                const ay38910_type_t type = (saved_06 & 0x01) != 0
                    ? AY38910_TYPE_8912 : AY38910_TYPE_YM2149;
                if (machine->ay[0].type != type)
                {
                    for (unsigned chip = 0; chip < 3; ++chip)
                        ay38910_set_type(&machine->ay[chip], type);
                }
            }
        }
        else if ((value & 0x01) != 0)
        {
            const uint8_t previous = machine->reset_type;
            /* The reset type is a three-bit shift register: the soft
               reset slides the history one step (100 -> 010 -> 001 ->
               000), which NextZXOS reads back to tell its first
               staging pass from the post-staging pass. */
            machine->reset_type = (uint8_t)(previous >> 1);
            machine->nextregs[reg] =
                (uint8_t)((value & 0x80) | (machine->reset_type & 0x03));
            {
                const uint8_t defaults = machine->nextregs[NEXT_REG_ALT_ROM] & 0x0F;
                machine->nextregs[NEXT_REG_ALT_ROM] =
                    (uint8_t)(defaults | (defaults << 4));
            }
            /* A firmware handoff is a CPU reset.  The configured NextRegs,
               MMU and cleared FPGA-loader mask survive it. */
            next_select_sd(machine, 0xFF);
            next_soft_reset(machine);
        }
        else
        {
            /* Bit 3 requests a Multiface NMI and reads back as set while
               the request stands. NextZXOS uses it to hand the final stage
               of a snapshot launch to its Multiface code. Requests are
               ignored while a Multiface NMI is already being serviced. */
            uint8_t nmi_flags = machine->nextregs[reg] & value & 0x0C;
            if ((value & 0x08) != 0 && next_request_nmi(machine, false))
                nmi_flags = 0x08;
            else if ((value & 0x04) != 0 && (machine->nextregs[0x06] & 0x10) != 0 &&
                     next_port_enabled(machine, 8) && next_request_nmi(machine, true))
                nmi_flags = 0x04;
            machine->nextregs[reg] =
                (uint8_t)((value & 0x80) | nmi_flags | (machine->reset_type & 0x03));
        }
        return;
    }
    if (reg == NEXT_REG_MACHINE_TYPE)
    {
        const uint8_t previous = machine->nextregs[reg];
        const uint8_t type = machine->config_mode ? value & 7 : previous & 7;
        const uint8_t timing = (value & 0x80) && !(previous & 8) ? value & 0x70 : previous & 0x70;
        const uint8_t lock = (previous ^ value) & 8;
        if (machine->config_mode)
        {
            machine->loader_active = false;
            machine->config_mode = type == 0 || type == 7;
        }
        value = (uint8_t)(timing | lock | type);
    }
    machine->nextregs[reg] = value;
    if (reg == 0xA2)
    {
        /* Disabling I2S holds the decoder in reset in the FPGA; the
           EAR hysteresis follows the new enable/EAR-mode bits. */
        if (!next_pi_i2s_enabled(machine))
            next_pi_i2s_reset_decoder(machine);
        else
            next_pi_i2s_update_ear(machine);
    }
    if (reg == 0x0A)
        next_select_sd(machine, machine->sd_chip_select);
    if (reg == 0xA0 || reg == 0x0B)
    {
        next_update_pi_inputs(machine);
        next_wifi_redirect_esp(machine->wifi, (machine->nextregs[0x0B] & 0xA1) == 0xA0);
        next_wifi_route_pi_uart(machine->wifi, (machine->nextregs[0xA0] & 0x20) &&
                                              !next_pi_redirected(machine));
    }
    if ((reg == 0x03 || reg == 0x05 || reg == 0x11) && machine->frame_tstate == 0)
    {
        next_update_raster(machine);
        next_update_line_interrupt(machine);
    }
    if (reg == 0x06 || reg == 0x08 || reg == 0x09)
        machine->audio_ay_dirty = true;
    if (reg == 0x09 && (value & 0x08) != 0)
    {
        /* Bit 3 is a write-only pulse: reset the divMMC mapram bit. */
        machine->divmmc_control &= (uint8_t)~0x40;
        machine->nextregs[reg] &= (uint8_t)~0x08;
    }
    if (reg == 0x80 || reg == 0x81)
    {
        /* Re-apply the expansion-bus speed cap with the new values. */
        next_set_cpu_speed(machine, machine->nextregs[NEXT_REG_CPU_SPEED]);
    }
    if (reg == 0x06)
    {
        if ((value & 0x03) == 0x03)
            next_reset_ay(machine);
        else
        {
            /* Keep the shared AY cores' envelope behaviour in step with
               the selected flavour (bit 0: 0 = YM2149, 1 = AY). The FPGA
               muxes tables combinationally, so only a real flavour
               change may restart the envelopes. */
            const ay38910_type_t type = (value & 0x01) != 0
                ? AY38910_TYPE_8912 : AY38910_TYPE_YM2149;
            if (machine->ay[0].type != type)
            {
                for (unsigned chip = 0; chip < 3; ++chip)
                    ay38910_set_type(&machine->ay[chip], type);
            }
        }
    }
    else if (reg == 0x08)
    {
        machine->nextregs[reg] = (uint8_t)(value & 0x7F);
        /* Bit 7 unlocks port 0x7FFD by clearing its lock bit 5. */
        if ((value & 0x80) != 0)
        {
            machine->paging_locked = false;
            machine->port_7ffd &= (uint8_t)~0x20;
        }
        /* Clearing the DAC enable bit asserts the soundrive reset:
           every channel (and our mirrors) return to 0x80, so a later
           re-enable does not resurrect stale samples. */
        if ((value & 0x08) == 0)
        {
            memset(machine->dac, 0x80, sizeof(machine->dac));
            machine->nextregs[0x2C] = 0x80;
            machine->nextregs[0x2D] = 0x80;
            machine->nextregs[0x2E] = 0x80;
        }
    }
    else if ((machine->nextregs[0x08] & 0x08) != 0)
    {
        if (reg == 0x2C)
            machine->dac[1] = value;
        else if (reg == 0x2D)
        {
            machine->dac[0] = value;
            machine->dac[3] = value;
        }
        else if (reg == 0x2E)
            machine->dac[2] = value;
    }
    if (reg == NEXT_REG_CPU_SPEED)
        next_set_cpu_speed(machine, value);
    if (reg == 0x22 || reg == 0x23 || reg == 0x07)
    {
        const uint8_t nr22 = machine->nextregs[0x22];
        machine->frame_int_disabled = (nr22 & 0x04) != 0;
        if ((nr22 & 0x02) == 0)
            machine->line_int_pending = false;
        next_update_line_interrupt(machine);
    }
    if (reg == NEXT_REG_PALETTE_INDEX)
    {
        machine->palette_index = value;
        machine->palette_second_write = false;
    }
    else if (reg == NEXT_REG_PALETTE_CONTROL)
    {
        machine->palette_second_write = false;
    }
    else if (reg == NEXT_REG_PALETTE_VALUE_8)
    {
        const unsigned palette = (machine->nextregs[NEXT_REG_PALETTE_CONTROL] >> 4) & 7;
        machine->hw_palette[palette][machine->palette_index] = next_palette_from_8bit(value);
        machine->hw_palette_priority[palette][machine->palette_index] = 0;
        machine->palette_second_write = false;
        next_palette_advance(machine);
    }
    else if (reg == NEXT_REG_PALETTE_VALUE_9)
    {
        if (!machine->palette_second_write)
        {
            machine->palette_latch = value;
            machine->palette_second_write = true;
        }
        else
        {
            const unsigned palette = (machine->nextregs[NEXT_REG_PALETTE_CONTROL] >> 4) & 7;
            machine->hw_palette[palette][machine->palette_index] =
                (uint16_t)(((uint16_t)machine->palette_latch << 1) | (value & 1));
            machine->hw_palette_priority[palette][machine->palette_index] =
                (uint8_t)((value >> 6) & 3);
            machine->palette_second_write = false;
            next_palette_advance(machine);
        }
    }
    else if (reg == NEXT_REG_LAYER2_CONTROL)
    {
        /* NR$69 aliases port 0x123B bit 1 (Layer 2 display), port 0x7FFD
           bit 3 (ULA shadow screen) and port 0xFF bits 5:0 (Timex modes). */
        machine->layer2_control = (uint8_t)((machine->layer2_control & (uint8_t)~0x02) |
                                            ((value & 0x80) != 0 ? 0x02 : 0));
        machine->port_7ffd = (uint8_t)((machine->port_7ffd & (uint8_t)~0x08) |
                                       ((value & 0x40) != 0 ? 0x08 : 0));
        machine->timex_video_mode = (uint8_t)((machine->timex_video_mode & 0xC0) | (value & 0x3F));
    }
    if (reg >= NEXT_REG_MMU0 && reg <= NEXT_REG_MMU7)
    {
        const unsigned slot = reg - NEXT_REG_MMU0;
        machine->mmu[slot] = value;
    }
    if (reg == NEXT_REG_ROM_MAPPING)
    {
        next_set_rom_bank(machine, value & 3);
        /* Bit 0 drives $1FFD.1 only in all-RAM mode (bit 2 set); in
           normal mode it drives $7FFD.4 instead (below). */
        machine->port_1ffd = (uint8_t)((machine->port_1ffd & 0xF8) |
                                       ((value & 2) << 1) | ((value & 5) == 5 ? 0x02 : 0) |
                                       ((value & 4) >> 2));
        if ((value & 4) == 0)
        {
            machine->port_7ffd = (uint8_t)((machine->port_7ffd & 0xEF) |
                                           ((value & 1) << 4));
        }
        if ((value & 0x08) != 0 && (value & 4) == 0)
        {
            const uint8_t bank = (uint8_t)(((value >> 4) & 7) |
                                           ((value & 0x80) != 0 ? 8 : 0));
            machine->port_7ffd = (uint8_t)((machine->port_7ffd & 0xF8) |
                                           (bank & 7));
            machine->port_dffd = (uint8_t)((value >> 7) & 1);
            machine->mmu[6] = (uint8_t)(bank * 2);
            machine->mmu[7] = (uint8_t)(bank * 2 + 1);
            machine->nextregs[NEXT_REG_MMU0 + 6] = machine->mmu[6];
            machine->nextregs[NEXT_REG_MMU0 + 7] = machine->mmu[7];
        }
    }
    if (reg == 0x04 && machine->config_mode)
    {
        machine->config_page = value;
    }
    if (reg == NEXT_REG_COPPER_DATA)
    {
        next_copper_write_data(&machine->copper_state, value);
    }
    else if (reg == 0x63)
    {
        next_copper_write_data16(&machine->copper_state, value);
    }
    else if (reg == NEXT_REG_COPPER_CURSOR_LOW)
    {
        next_copper_set_write_ptr_low(&machine->copper_state, value);
    }
    else if (reg == NEXT_REG_COPPER_CURSOR_HIGH)
    {
        next_copper_set_write_ptr_high_and_mode(&machine->copper_state, value);
    }
    if (reg == 0x15)
    {
        next_sprite_set_enabled(&machine->sprites, (value & 0x01) != 0);
        next_sprite_set_zero_on_top(&machine->sprites, (value & 0x40) != 0);
        next_sprite_set_over_border(&machine->sprites, (value & 0x02) != 0);
        next_sprite_set_border_clip(&machine->sprites, (value & 0x20) != 0);
    }
    else if (reg == 0x34)
    {
        if ((machine->nextregs[0x09] & 0x10) != 0)
        {
            next_sprite_select_slot(&machine->sprites, value);
            next_sprite_select_sprite(&machine->sprites, value);
        }
        else
        {
            next_sprite_select_sprite(&machine->sprites, value);
        }
        machine->nextregs[reg] = (uint8_t)(value & 0x7F);
    }
    else if (reg >= 0x35 && reg <= 0x39)
    {
        next_sprite_apply_attr_byte(&machine->sprites, (int)(reg - 0x35), value);
    }
    else if (reg >= 0x75 && reg <= 0x79)
    {
        next_sprite_apply_attr_byte(&machine->sprites, (int)(reg - 0x75), value);
        next_sprite_select_sprite(
            &machine->sprites,
            (uint8_t)(next_sprite_selected_sprite(&machine->sprites) + 1));
        machine->nextregs[0x34] = next_sprite_selected_sprite(&machine->sprites);
        if ((machine->nextregs[0x09] & 0x10) != 0)
            next_sprite_select_io_sprite(
                &machine->sprites,
                next_sprite_selected_sprite(&machine->sprites));
        machine->nextregs[0x35 + (reg - 0x75)] = value;
    }
    else if (reg == 0x18)
    {
        machine->layer2_clip[machine->layer2_clip_index & 3] = value;
        machine->layer2_clip_index = (uint8_t)((machine->layer2_clip_index + 1) & 3);
    }
    else if (reg == 0x19)
    {
        machine->sprite_clip[machine->sprite_clip_index & 3] = value;
        machine->sprite_clip_index = (uint8_t)((machine->sprite_clip_index + 1) & 3);
        next_sprite_set_clip(&machine->sprites,
                             machine->sprite_clip[0], machine->sprite_clip[1],
                             machine->sprite_clip[2], machine->sprite_clip[3]);
    }
    else if (reg == 0x1A)
    {
        machine->ula_clip[machine->ula_clip_index & 3] = value;
        machine->ula_clip_index = (uint8_t)((machine->ula_clip_index + 1) & 3);
    }
    else if (reg == 0x1C)
    {
        if ((value & 0x01) != 0)
            machine->layer2_clip_index = 0;
        if ((value & 0x02) != 0)
            machine->sprite_clip_index = 0;
        if ((value & 0x04) != 0)
            machine->ula_clip_index = 0;
        if ((value & 0x08) != 0)
            machine->tilemap_clip_index = 0;
    }
    else if (reg == 0x1B)
    {
        machine->tilemap_clip[machine->tilemap_clip_index & 3] = value;
        machine->tilemap_clip_index = (uint8_t)((machine->tilemap_clip_index + 1) & 3);
    }
    else if (reg == 0x2F)
    {
        machine->tilemap_scroll_x =
            (int)((value & 0x03) << 8) | (int)machine->nextregs[0x30];
    }
    else if (reg == 0x30)
    {
        machine->tilemap_scroll_x =
            (int)((machine->nextregs[0x2F] & 0x03) << 8) | (int)value;
    }
    else if (reg == 0x31)
    {
        machine->tilemap_scroll_y = (int)value;
    }
}

static bool next_is_dffd_port(uint16_t port)
{
    return (port & 0xF003) == 0xD001;
}

static bool next_is_ay_select_port(uint16_t port)
{
    return (port & 0xC007) == 0xC005;
}

static bool next_is_ay_data_port(uint16_t port)
{
    return (port & 0xC007) == 0x8005;
}

/* Internal port-decoding enables ($82-$85, bit = device) ANDed with the
   expansion-bus enables ($86-$89) while the expansion bus is enabled
   ($80 bit 7). A clear bit disables the internal device entirely. */
static bool next_port_enabled(const NextMachine *machine, unsigned bit)
{
    const uint8_t internal = machine->nextregs[0x82 + (bit >> 3)];
    if ((internal & (1u << (bit & 7))) == 0)
        return false;
    if ((machine->nextregs[0x80] & 0x80) != 0)
    {
        const uint8_t expansion = machine->nextregs[0x86 + (bit >> 3)];
        if ((expansion & (1u << (bit & 7))) == 0)
            return false;
    }
    return true;
}

/* NR$0A bits 7:6 select the Multiface model: +3 pages in on 0x3F and out
   on 0xBF, 128 v87.2 swaps those, and 128 v87.12 / Multiface 1 use
   0x9F / 0x1F. */
static uint8_t next_multiface_enable_port(const NextMachine *machine)
{
    static const uint8_t ports[4] = {0x3F, 0xBF, 0x9F, 0x9F};
    return ports[machine->nextregs[0x0A] >> 6];
}

static uint8_t next_multiface_disable_port(const NextMachine *machine)
{
    static const uint8_t ports[4] = {0xBF, 0x3F, 0x1F, 0x1F};
    return ports[machine->nextregs[0x0A] >> 6];
}

static unsigned next_joystick_mode(const NextMachine *machine, unsigned port)
{
    const uint8_t setting = machine->nextregs[0x05];
    return port == 0 ? ((setting >> 6) & 3) | ((setting >> 1) & 4)
                     : ((setting >> 4) & 3) | ((setting << 1) & 4);
}

/* The FPGA only decodes a joystick port when at least one connector is
   in a Kempston/MD mode for it (port_*_hw_en); otherwise the read floats. */
static bool next_joystick_port_present(const NextMachine *machine, uint8_t port)
{
    for (unsigned index = 0; index < 2; ++index)
    {
        const unsigned mode = next_joystick_mode(machine, index);
        if (port == 0x1F && (mode == 1 || mode == 5))
            return true;
        if (port == 0x37 && (mode == 4 || mode == 6))
            return true;
    }
    return false;
}

static uint8_t next_read_joystick(const NextMachine *machine, uint8_t port)
{
    /* The Next's FPGA inverts the DE-9 pins internally, so these ports
       read active-high (1 = pressed), unlike a classic Kempston
       interface. Both connectors selected to the same port combine by
       OR. Kempston modes expose bits 0-5 (directions + two fires);
       MD modes add A on bit 6 and START on bit 7. */
    uint8_t result = 0;
    /* In $0B pin I/O mode the FPGA exposes only the raw connector pins
       (direction/fire lines), so MD-only A/START bits read clear. */
    const uint16_t pin_mask = (machine->nextregs[0x0B] & 0x80) != 0 ? 0x3F : 0xFFFF;
    for (unsigned index = 0; index < 2; ++index)
    {
        const unsigned mode = next_joystick_mode(machine, index);
        const uint16_t mask = machine->joystick_mask[index] & pin_mask;
        if (port == 0x1F && (mode == 1 || mode == 5))
            result |= (uint8_t)(mask & (mode == 1 ? 0x3F : 0xFF));
        else if (port == 0x37 && (mode == 4 || mode == 6))
            result |= (uint8_t)(mask & (mode == 4 ? 0x3F : 0xFF));
    }
    return result;
}

static uint16_t next_joystick_key_lines(const NextMachine *machine, uint16_t columns)
{
    /* $0B I/O mode stops keyboard-type joystick readings entirely
       (membrane_stick holds all columns inactive while it is enabled). */
    if ((machine->nextregs[0x0B] & 0x80) != 0)
        return 0;
    /* Direction order is right, left, down, up, fire. */
    static const char keys[4][6] = {"21345", "", "85670", "76890"};
    uint16_t lines = 0;
    for (unsigned index = 0; index < 2; ++index)
    {
        const unsigned mode = next_joystick_mode(machine, index);
        const uint16_t mask = machine->joystick_mask[index];
        if (mode == 0 || mode == 2 || mode == 3)
        {
            for (unsigned button = 0; button < 5; ++button)
            {
                const uint32_t key = machine->keyboard.key_masks[(uint8_t)keys[mode][button]];
                if ((mask & (1u << button)) != 0 &&
                    ((key >> KBD_MAX_LINES) & columns) != 0)
                    lines |= (uint16_t)(key & 0x1F);
            }
        }
        else
        {
            /* membrane_stick: Kempston excess keys start at button 5,
               MD excess at button 8, user-defined at button 0. */
            const unsigned first_button = mode == 7 ? 0 :
                                          (mode == 1 || mode == 4 ? 5 : 8);
            for (unsigned button = first_button; button < 12; ++button)
            {
                const uint8_t key = machine->joystick_keys[index][button];
                if ((mask & (1u << button)) != 0 && (key & 7) < 5 &&
                    (columns & (1u << (key >> 3))) != 0)
                    lines |= (uint16_t)(1u << (key & 7));
            }
        }
    }
    return lines;
}

/* The raster's horizontal zero is the first displayed ULA pixel.
   Memory fetch and contention signals start in the preceding border. */
static unsigned next_ula_phase(const NextMachine *machine, unsigned lead,
                               unsigned *paper_line)
{
    const unsigned line_clocks = machine->raster_dots * 2;
    const unsigned beam = machine->frame_tstate * (8u / machine->cpu_speed_multiplier) +
                          machine->raster_subcycle + lead;
    const unsigned row = (beam / line_clocks) % machine->raster_lines;
    *paper_line = (row + machine->raster_lines - machine->raster_paper_row) %
                  machine->raster_lines;
    return beam % line_clocks;
}

static unsigned next_ula_bitmap_offset(unsigned column, unsigned y)
{
    return ((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2) | column;
}

static bool next_ula_bus_fetch(const NextMachine *machine, uint8_t *value)
{
    unsigned y;
    const unsigned clock = next_ula_phase(machine, 12, &y);
    const unsigned phase = clock / 8;
    if (y >= 192 || phase >= 128 || (phase & 7) >= 4)
        return false;

    const unsigned beam = machine->frame_tstate * (8u / machine->cpu_speed_multiplier) +
                          machine->raster_subcycle;
    if (machine->ula_float_clock == beam - (clock & 7))
    {
        *value = machine->ula_float_byte;
        return true;
    }

    const bool shadow = (machine->port_7ffd & 8) != 0;
    const unsigned mode = shadow ? 0 : machine->timex_video_mode & 7;
    const unsigned x = ((phase >> 3) * 16 + ((phase & 2) != 0 ? 8 : 0) +
                        machine->nextregs[0x26]) & 255;
    const unsigned column = x >> 3;
    y = (y + machine->nextregs[0x27]) % 192;
    unsigned offset = next_ula_bitmap_offset(column, y);
    if ((phase & 1) != 0)
        offset = (mode & 2) != 0 ? offset + 0x2000 : 0x1800 + (y >> 3) * 32 + column;
    if ((mode & 1) != 0 && ((phase & 1) == 0 || (mode & 2) == 0))
        offset += 0x2000;
    *value = machine->ram[(shadow ? 7u : 5u) * 0x4000 + offset];
    return true;
}

static bool next_ula_contends_page(unsigned timing, uint8_t page)
{
    if (timing == 3) return page >= 8 && page < 16;
    if (timing == 2) return page < 16 && (page & 2) != 0;
    return timing < 2 && (page == 10 || page == 11);
}

/* The 128K ULA partially decodes 7FFD. A decoded 1FFD takes priority. */
static bool next_paging_port(const NextMachine *machine, uint16_t port)
{
    if (!next_port_enabled(machine, 1) ||
        (next_port_enabled(machine, 3) && (port & 0xF003) == 0x1001))
        return false;
    return next_ula_timing(machine) == 2 ? (port & 0x8003) == 1 : (port & 0xC003) == 0x4001;
}

static uint8_t next_contention_delay(const NextMachine *machine, uint64_t pins)
{
    const unsigned timing = next_ula_timing(machine);
    if (timing >= 4 || machine->ula_contention_disabled)
        return 0;
    const uint16_t address = Z80_GET_ADDR(pins);
    if ((pins & Z80_MREQ) != 0)
    {
        uint8_t page = machine->mmu[address >> 13];
        size_t offset;
        const bool layer2 = (machine->layer2_map_control & ((pins & Z80_WR) != 0 ? 1 : 4)) != 0;
        if (address < 0x4000 &&
            (machine->loader_active || machine->multiface_paged || machine->divmmc_automap ||
             (machine->divmmc_control & 0x80) != 0 || machine->config_mode))
            return 0;
        if (layer2)
            next_layer2_redirect(machine, address, &page, &offset);
        if (!next_ula_contends_page(timing, page))
            return 0;
    }
    else
    {
        const bool paging_port = timing == 2 && next_paging_port(machine, address);
        const bool ulaplus_port = next_port_enabled(machine, 24) &&
                                 (address == 0xBF3B || address == 0xFF3B);
        if ((pins & (Z80_IORQ | Z80_M1)) != Z80_IORQ || timing == 3 ||
            ((address & 1) != 0 && !paging_port && !ulaplus_port))
            return 0;
    }

    unsigned line;
    /* The ULA counter starts 12 dots before pixel zero. Test the wait
       signal at each 3.5 MHz clock, including the end of the active line. */
    unsigned hc = next_ula_phase(machine, 48, &line) / 4;
    if (line >= 192)
        return 0;
    uint8_t delay = 0;
    while (hc < 256)
    {
        const unsigned phase = (hc + 1) & 15;
        if (phase < 4 && !(timing == 3 && phase < 2))
            break;
        ++delay;
        hc += 2;
    }
    return delay;
}

/* ULA contention wait (FPGA wait_n) for a DMA memory cycle at this
   address right now; 0 when the cycle can proceed immediately. */
uint8_t next_machine_dma_wait(const NextMachine *machine, uint16_t address, bool is_write)
{
    uint64_t pins = Z80_MREQ | (is_write ? Z80_WR : Z80_RD) |
                    ((uint64_t)address << 16);
    return next_contention_delay(machine, pins);
}

uint8_t next_machine_read_port(NextMachine *machine, uint16_t port)
{
    const uint8_t port_lsb = (uint8_t)port;
    if ((port & 0xF8FF) == 0x183B && next_port_enabled(machine, 27))
    {
        const unsigned channel = (port >> 8) & 7;
        return channel < 4 ? (uint8_t)machine->ctc[channel].count : 0;
    }
    /* Mouse decode is A11:A8 = A/B/F with low byte DF (upper nibble and
       A15:A12 ignored), per zxnext.vhd port_fadf/fbdf/ffdf. */
    if (next_port_enabled(machine, 13) && port_lsb == 0xDF)
    {
        if (((port >> 8) & 0x0F) == 0x0B)
            return machine->mouse_x;
        if (((port >> 8) & 0x0F) == 0x0F)
            return machine->mouse_y;
        if (((port >> 8) & 0x0F) == 0x0A)
        {
            /* zxnext.vhd: port = wheel & '1' & !BTN2 & !BTN0 & !BTN1 -
               buttons are active-low (bit0=right, bit1=left, bit2=middle,
               bit3 fixed 1), matching the ZX button encoding used here. */
            uint8_t buttons = machine->mouse_buttons;
            if ((machine->nextregs[0x0A] & 8) != 0)
                buttons = (uint8_t)((buttons & 0x0C) | ((buttons & 1) << 1) | ((buttons & 2) >> 1));
            /* The wheel counter is cumulative (ps2_mouse zcount); reads
               do not clear it. */
            return (uint8_t)((machine->mouse_wheel << 4) | (~buttons & 0x0F));
        }
    }
    if (port_lsb == next_multiface_disable_port(machine) &&
        next_port_enabled(machine, 9))
    {
        machine->multiface_paged = false;
    }
    else if (port_lsb == next_multiface_enable_port(machine) &&
             next_port_enabled(machine, 9) &&
             !machine->multiface_invisible)
    {
        machine->multiface_paged = true;
        /* The +3 Multiface reads back the paging registers so its code can
           restore them on exit. */
        if ((machine->nextregs[0x0A] >> 6) == 0)
        {
            switch (port >> 12)
            {
            case 0x1:
                return machine->port_1ffd;
            case 0x7:
                return machine->port_7ffd;
            case 0xD:
                return machine->port_dffd;
            default:
                return 0xFF;
            }
        }
    }
    if (port_lsb == 0x6B || port_lsb == 0x0B)
    {
        if (!next_port_enabled(machine, port_lsb == 0x0B ? 25 : 5))
            return 0xFF;
        next_dma_set_z80_mode(&machine->dma, port_lsb == 0x0B);
        return next_dma_read_command(machine);
    }
    if (port == 0x243B)
        return machine->selected_nextreg;
    if (port == 0x253B)
    {
        if (machine->selected_nextreg == 0xCA || machine->selected_nextreg == 0x99 || machine->selected_nextreg == 0x9A)
            next_machine_sync_uart(machine);
        return next_machine_read_nextreg(machine, machine->selected_nextreg);
    }
    if (port == 0x303B)
        return next_port_enabled(machine, 14) ? next_sprite_read_status(&machine->sprites) : 0xFF;
    if (port == 0x123B)
        return next_port_enabled(machine, 15) ? machine->layer2_control : 0xFF;
    if (port >= 0x133B && port <= 0x163B && port_lsb == 0x3B)
        next_machine_sync_uart(machine);
    if (port == 0x133B)
        return next_port_enabled(machine, 12) ? next_wifi_read_status(machine->wifi) : 0xFF;
    if (port == 0x143B)
    {
        if (!next_port_enabled(machine, 12))
            return 0xFF;
        const uint8_t byte = next_wifi_read_rx(machine->wifi);
        next_machine_sync_uart(machine);
        return byte;
    }
    if (port == 0x153B)
        return next_port_enabled(machine, 12) ? next_wifi_read_control(machine->wifi) : 0xFF;
    if (port == 0x163B)
        return next_port_enabled(machine, 12) ? next_wifi_read_frame(machine->wifi) : 0xFF;
    if (port == 0x113B)
    {
        if (!next_port_enabled(machine, 10))
            return 0xFF;
        /* The RTC and Pi share the open-drain SDA line. */
        const bool sda = (machine->nextregs[0xA0] & 8) ?
            (next_pi_gpio(machine, 0x98) & 4) != 0 : next_rtc_read_sda(&machine->rtc);
        return sda ? 0xFF : 0xFE;
    }
    if (port == 0xBFF5)
    {
        static const uint8_t chip_bits[3] = {0xC0, 0x80, 0x40};
        if (!next_port_enabled(machine, 16))
            return 0xFF;
        return (uint8_t)(chip_bits[machine->selected_ay] |
                         (machine->ay[machine->selected_ay].addr & 0x1F));
    }
    if (next_is_ay_select_port(port) || next_is_ay_data_port(port))
    {
        if (!next_port_enabled(machine, 16))
            return 0xFF;
        const ay38910_t *ay = &machine->ay[machine->selected_ay];
        if (ay->addr >= AY38910_NUM_REGISTERS)
            return 0xFF;
        /* I/O port registers follow the core's pin semantics: input
           mode returns the external pin value (tied high here), output
           mode returns the latch ANDed with the pins. */
        if (ay->addr == AY38910_REG_IO_PORT_A || ay->addr == AY38910_REG_IO_PORT_B)
        {
            const int port_id = ay->addr == AY38910_REG_IO_PORT_A
                                    ? AY38910_PORT_A : AY38910_PORT_B;
            const uint8_t direction_bit = ay->addr == AY38910_REG_IO_PORT_A
                                              ? (uint8_t)(1 << 6) : (uint8_t)(1 << 7);
            const uint8_t external = ay->in_cb
                ? ay->in_cb(port_id, ay->user_data) : 0xFF;
            return (ay->enable & direction_bit)
                ? (uint8_t)(ay->reg[ay->addr] & external) : external;
        }
        /* AY modes mask unused register bits to zero on readback; the
           YM2149 returns the full stored byte (ym2149.vhd p_rdata). */
        if (ay->type != AY38910_TYPE_YM2149)
        {
            static const uint8_t ay_read_mask[AY38910_NUM_REGISTERS] = {
                0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF,
                0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF};
            return (uint8_t)(ay->reg[ay->addr] & ay_read_mask[ay->addr]);
        }
        return ay->reg[ay->addr];
    }
    if ((uint8_t)port == 0xE3)
        return next_port_enabled(machine, 8) ? machine->divmmc_control : 0xFF;
    if ((uint8_t)port == 0xEB)
    {
        if (!next_port_enabled(machine, 11))
            return 0xFF;
        if (next_pi_spi_selected(machine))
            return next_pi_spi_transfer(machine, 0xFF);
        return machine->sd_card_2.selected ? next_sd_read_data(&machine->sd_card_2)
                                           : next_sd_read_data(&machine->sd_card);
    }
    if ((port_lsb == 0x1F && next_port_enabled(machine, 6)) ||
        (port_lsb == 0x37 && next_port_enabled(machine, 7)))
        return next_joystick_port_present(machine, port_lsb)
            ? next_read_joystick(machine, port_lsb) : 0xFF;
    /* $DF is a joystick-1 alias only while the mouse ports are disabled
       and port-enable bit 23 (SpecDrum DAC/$DF alias) is set, matching
       the FPGA's port_1f decode. */
    if (port_lsb == 0xDF && !next_port_enabled(machine, 13) &&
        next_port_enabled(machine, 23) && next_port_enabled(machine, 6))
        return next_joystick_port_present(machine, 0x1F)
            ? next_read_joystick(machine, 0x1F) : 0xFF;
    if (port_lsb == 0xFF && next_port_enabled(machine, 0))
    {
        if ((machine->nextregs[0x08] & 0x04) != 0)
            return machine->timex_video_mode;
        uint8_t data;
        return next_ula_timing(machine) < 3 && next_ula_bus_fetch(machine, &data) ? data : 0xFF;
    }
    if ((port & 0xF003) == 1 && next_ula_timing(machine) == 3 &&
        !machine->paging_locked && next_port_enabled(machine, 4))
    {
        uint8_t data = machine->ula_bus_latch;
        return next_ula_bus_fetch(machine, &data) ? (uint8_t)(data | 1) : data;
    }
    if ((port & 1) == 0)
    {
        const uint16_t columns = (uint16_t)(~(port >> 8)) & 0xFF;
        const uint16_t lines = kbd_test_lines(&machine->keyboard, columns) |
                               next_joystick_key_lines(machine, columns);
        const bool ear_high = machine->pi_fe_ear || machine->tape_input == NULL ||
            machine->tape_input(machine->tape_user_data, machine->tape_ticks);
        return (uint8_t)(0xA0 | (ear_high ? 0x40 : 0) | ((~lines) & 0x1F));
    }
    return 0xFF;
}

static void next_set_legacy_mmu_page(
    NextMachine *machine, unsigned slot, uint8_t page)
{
    machine->mmu[slot] = page;
    machine->nextregs[NEXT_REG_MMU0 + slot] = page;
}

static void next_apply_normal_paging(NextMachine *machine)
{
    const uint8_t bank = (uint8_t)(((machine->port_dffd & 0x0F) << 3) |
                                   (machine->port_7ffd & 7));
    static const uint8_t fixed_pages[6] = {0xFF, 0xFF, 10, 11, 4, 5};

    for (unsigned slot = 0; slot < 6; ++slot)
        next_set_legacy_mmu_page(machine, slot, fixed_pages[slot]);
    next_set_legacy_mmu_page(machine, 6, (uint8_t)(bank * 2));
    next_set_legacy_mmu_page(machine, 7, (uint8_t)(bank * 2 + 1));
}

static void next_apply_all_ram_paging(NextMachine *machine)
{
    static const uint8_t configurations[4][4] = {
        {0, 1, 2, 3},
        {4, 5, 6, 7},
        {4, 5, 6, 3},
        {4, 7, 6, 3}};
    const unsigned configuration = (machine->port_1ffd >> 1) & 3;

    for (unsigned slot = 0; slot < NEXT_MMU_SLOT_COUNT; ++slot)
    {
        const uint8_t bank = configurations[configuration][slot >> 1];
        next_set_legacy_mmu_page(
            machine, slot, (uint8_t)(bank * 2 + (slot & 1)));
    }
}

void next_machine_write_nextreg(NextMachine *machine, uint8_t reg, uint8_t value)
{
    if ((reg >= 0x12 && reg <= 0x1C) ||
        reg == 0x26 || reg == 0x27 ||
        (reg >= 0x2F && reg <= 0x39) ||
        (reg >= 0x40 && reg <= 0x4B) ||
        (reg >= 0x68 && reg <= 0x71))
        next_flush_before_video_write(machine);
    next_write_nextreg(machine, reg, value);
}

void next_machine_write_port(NextMachine *machine, uint16_t port, uint8_t value)
{
    const uint8_t port_lsb = (uint8_t)port;
    if ((port & 0xF8FF) == 0x183B && next_port_enabled(machine, 27))
    {
        const unsigned channel = (port >> 8) & 7;
        if (channel < 4)
            next_ctc_write(machine, channel, value);
        return;
    }
    /* Writing either Multiface port hides it until the next NMI, so later
       software reading those ports cannot page it in by accident. The
       page-out itself completes at the handler's RETN: MF code writes
       the disable port and then fetches RETN from MF ROM, so unmapping
       here would derail the exit sequence (verified against NextZXOS
       SNX loading, which hangs if the MF unmaps on OUT). */
    if (next_port_enabled(machine, 9) &&
        (port_lsb == next_multiface_enable_port(machine) ||
         port_lsb == next_multiface_disable_port(machine)))
    {
        machine->multiface_invisible = true;
    }
    if (port_lsb == 0x6B || port_lsb == 0x0B)
    {
        if (!next_port_enabled(machine, port_lsb == 0x0B ? 25 : 5))
            return;
        next_dma_set_z80_mode(&machine->dma, port_lsb == 0x0B);
        next_dma_write_command(machine, value);
        return;
    }
    if (port == 0x303B && next_port_enabled(machine, 14))
    {
        next_sprite_select_slot(&machine->sprites, value);
        if ((machine->nextregs[0x09] & 0x10) != 0)
        {
            next_sprite_select_sprite(&machine->sprites, value);
            machine->nextregs[0x34] = (uint8_t)(value & 0x7F);
        }
        return;
    }
    if (port >= 0x133B && port <= 0x163B && port_lsb == 0x3B)
        next_machine_sync_uart(machine);
    if (port == 0x133B)
    {
        if (next_port_enabled(machine, 12))
        {
            next_wifi_write_tx(machine->wifi, value);
            next_machine_sync_uart(machine);
        }
        return;
    }
    if (port == 0x143B)
    {
        if (next_port_enabled(machine, 12))
            next_wifi_write_prescaler(machine->wifi, value);
        return;
    }
    if (port == 0x153B)
    {
        if (next_port_enabled(machine, 12))
            next_wifi_write_control(machine->wifi, value);
        return;
    }
    if (port == 0x163B)
    {
        if (next_port_enabled(machine, 12))
        {
            next_wifi_write_frame(machine->wifi, value);
            next_machine_sync_uart(machine);
        }
        return;
    }
    if (port_lsb == 0x3B && (port >> 8) == 0x10)
    {
        if (next_port_enabled(machine, 10))
            next_rtc_write_scl(&machine->rtc, (value & 0x01) != 0);
        return;
    }
    if (port_lsb == 0x3B && (port >> 8) == 0x11)
    {
        if (next_port_enabled(machine, 10))
            next_rtc_write_sda(&machine->rtc, (value & 0x01) != 0);
        return;
    }
    if (next_is_ay_select_port(port) && !next_is_dffd_port(port) &&
        next_port_enabled(machine, 16))
    {
        if (next_ay_held(machine))
            return;
        machine->audio_ay_dirty = true;
        if ((value & 0x80) != 0 && (value & 0x1C) == 0x1C)
        {
            if ((machine->nextregs[0x08] & 0x02) != 0)
            {
                /* turbosound.vhd: selections 00 and 11 both select AY0
                   (and update its pan); 10 -> AY1, 01 -> AY2. */
                const uint8_t selection = value & 3;
                machine->selected_ay = selection == 2 ? 1 : selection == 1 ? 2 : 0;
                machine->ay_pan[machine->selected_ay] =
                    (uint8_t)((value >> 5) & 3);
            }
        }
        else if ((value & 0xE0) == 0)
        {
            /* Registers 16-31 deselect the AY, so later data writes are ignored. */
            ay38910_set_addr_latch(&machine->ay[machine->selected_ay], value & 0x1F);
        }
        return;
    }
    if (next_is_ay_data_port(port) && next_port_enabled(machine, 16))
    {
        if (next_ay_held(machine))
            return;
        machine->audio_ay_dirty = true;
        ay38910_t *ay = &machine->ay[machine->selected_ay];
        ay38910_set_register(ay, ay->addr, value);
        return;
    }
    /* DAC port decoding is gated per sound-drive mode bit ($84 bits
       1-7 = overall bits 17-23); a port answers if any of its mapped
       mode bits is enabled. */
    {
        uint32_t dac_bits = 0;
        switch (port_lsb)
        {
        case 0x0F: case 0x4F: dac_bits = (1u << 17) | (1u << 20); break;
        case 0x1F: dac_bits = 1u << 17; break;
        case 0x5F: dac_bits = (1u << 17) | (1u << 19); break;
        case 0xF1: case 0xF3: case 0xF9: dac_bits = 1u << 18; break;
        case 0x3F: dac_bits = 1u << 19; break;
        case 0xFB: dac_bits = (1u << 18) | (1u << 21); break;
        case 0xB3: dac_bits = 1u << 22; break;
        case 0xDF: dac_bits = 1u << 23; break;
        default: break;
        }
        bool dac_allowed = false;
        for (unsigned bit = 17; bit <= 23; ++bit)
        {
            if ((dac_bits & (1u << bit)) != 0 && next_port_enabled(machine, bit))
                dac_allowed = true;
        }
        if (dac_allowed && (machine->nextregs[0x08] & 0x08) != 0)
        {
        switch (port_lsb)
        {
        case 0x1F:
        case 0xF1:
        case 0x3F:
            machine->dac[0] = value;
            machine->nextregs[0x2D] = value;
            return;
        case 0x0F:
        case 0xF3:
            machine->dac[1] = value;
            machine->nextregs[0x2C] = value;
            return;
        case 0x4F:
        case 0xF9:
            machine->dac[2] = value;
            machine->nextregs[0x2E] = value;
            return;
        case 0x5F:
            machine->dac[3] = value;
            return;
        case 0xDF:
            machine->dac[0] = value;
            machine->dac[3] = value;
            machine->nextregs[0x2D] = value;
            return;
        case 0xFB: {
            /* $FB reaches A only via the Pentagon/ATM mono path
               (enable 21 AND NOT enable 18); D also hears SoundDrive-2
               writes (enable 18) on this port. */
            const bool mono_ad = next_port_enabled(machine, 21) &&
                                 !next_port_enabled(machine, 18);
            if (mono_ad)
                machine->dac[0] = value;
            if (mono_ad || next_port_enabled(machine, 18))
                machine->dac[3] = value;
            machine->nextregs[0x2D] = value;
            return;
        }
        case 0xB3:
            machine->dac[1] = value;
            machine->dac[2] = value;
            machine->nextregs[0x2C] = value;
            machine->nextregs[0x2E] = value;
            return;
        default:
            break;
        }
        }
    }
    if (port_lsb == 0x5B && next_port_enabled(machine, 14))
    {
        next_sprite_write_pattern_byte(&machine->sprites, value);
        return;
    }
    if (port_lsb == 0x57 && next_port_enabled(machine, 14))
    {
        if (next_sprite_write_attr(&machine->sprites, value) &&
            (machine->nextregs[0x09] & 0x10) != 0)
        {
            const uint8_t selected =
                next_sprite_selected_io_sprite(&machine->sprites);
            next_sprite_select_sprite(&machine->sprites, selected);
            machine->nextregs[0x34] = selected;
        }
        return;
    }
    if (port == 0x243B)
    {
        machine->selected_nextreg = value;
    }
    else if (port == 0x253B)
    {
        next_machine_write_nextreg(machine, machine->selected_nextreg, value);
    }
    else if ((uint8_t)port == 0xE7)
    {
        if (next_port_enabled(machine, 11))
            next_select_sd(machine, value);
    }
    else if ((uint8_t)port == 0xE3)
    {
        if (next_port_enabled(machine, 8))
            machine->divmmc_control = (uint8_t)(value | (machine->divmmc_control & 0x40));
    }
    else if ((uint8_t)port == 0xEB)
    {
        if (next_port_enabled(machine, 11))
        {
            if (next_pi_spi_selected(machine))
                (void)next_pi_spi_transfer(machine, value);
            else
                next_sd_write_data(machine->sd_card_2.selected ? &machine->sd_card_2 :
                                   &machine->sd_card, value);
        }
    }
    else if (port_lsb == 0xFF)
    {
        next_flush_before_video_write(machine);
        machine->timex_video_mode = value;
    }
    else if (port == 0x123B && next_port_enabled(machine, 15))
    {
        /* With bit 4 set the write only carries the 16K bank offset. */
        if ((value & 0x10) == 0)
        {
            next_flush_before_video_write(machine);
            machine->layer2_control = value & 0xCF;
            machine->layer2_map_control = machine->layer2_control;
        }
        else
        {
            machine->layer2_map_offset = value & 0x07;
        }
    }
    else if (next_port_enabled(machine, 2) && next_is_dffd_port(port) && !machine->paging_locked)
    {
        const uint8_t bank = (uint8_t)(((value & 0x0F) << 3) |
                                       (machine->port_7ffd & 7));
        machine->port_dffd = value & 0x0F;
        if ((machine->port_1ffd & 1) == 0)
        {
            next_set_legacy_mmu_page(machine, 6, (uint8_t)(bank * 2));
            next_set_legacy_mmu_page(machine, 7, (uint8_t)(bank * 2 + 1));
        }
    }
    else if (next_port_enabled(machine, 3) && (port & 0xF003) == 0x1001 && !machine->paging_locked)
    {
        const bool was_all_ram = (machine->port_1ffd & 1) != 0;
        machine->port_1ffd = value;
        next_set_rom_bank(machine, (uint8_t)(((value & 4) >> 1) |
                                             ((machine->port_7ffd & 0x10) >> 4)));
        if ((value & 1) != 0)
            next_apply_all_ram_paging(machine);
        else if (was_all_ram)
            next_apply_normal_paging(machine);
    }
    else if (next_paging_port(machine, port) && next_port_enabled(machine, 1) &&
             !machine->paging_locked)
    {
        const uint8_t bank = (uint8_t)(((machine->port_dffd & 0x0F) << 3) |
                                       (value & 7));
        if ((machine->port_7ffd ^ value) & 8)
            next_flush_before_video_write(machine);
        machine->port_7ffd = value;
        next_set_rom_bank(machine, (uint8_t)(((machine->port_1ffd & 4) >> 1) |
                                             ((value >> 4) & 1)));
        if ((machine->port_1ffd & 1) == 0)
        {
            next_set_legacy_mmu_page(machine, 6, (uint8_t)(bank * 2));
            next_set_legacy_mmu_page(machine, 7, (uint8_t)(bank * 2 + 1));
        }
        machine->paging_locked = (value & 0x20) != 0;
    }
    else if ((port & 1) == 0)
    {
        if (machine->border_color != (value & 7))
            next_flush_before_video_write(machine);
        machine->border_color = value & 7;
        const bool mic = (value & 8) != 0;
        if (mic != machine->mic_level && machine->tape_output != NULL)
            machine->tape_output(machine->tape_user_data, mic, machine->tape_ticks);
        machine->mic_level = mic;
        beeper_set(&machine->beeper, (value & 0x10) != 0);
    }
}

/* Polled sources still latch status. Only enabled sources queue an IM2
   request, which survives the end of the pulse until acknowledged. */
static void next_raster_interrupt(NextMachine *machine, uint8_t sources)
{
    machine->nextregs[0xC8] |= sources;
    if (machine->nextregs[0xC0] & 1)
        machine->raster_pending |= sources & machine->nextregs[0xC4];
}

/* One CPU clock. Inlined into the frame loop: this is the emulator's hot
   path, so rarely-changing state is tested as cheaply as possible. */
#if defined(_MSC_VER)
#define NEXT_FORCE_INLINE __forceinline
#else
#define NEXT_FORCE_INLINE inline __attribute__((always_inline))
#endif
static NEXT_FORCE_INLINE uint64_t next_machine_tick_inline(NextMachine *machine)
{
    uint64_t pins;
    uint64_t sampled_io = 0;
    bool delay_bus = false;
    const bool hardware_im2 = (machine->nextregs[0xC0] & 1) != 0;
    bool interrupt_pauses_dma = false;

    /* DMA state is tested inline: this runs every T-state. */
    if (machine->dma.active_burst)
    {
        /* DMA-stop-on-NMI ($CC bit 7) applies whether or not the
           hardware-IM2 raster/CTC/UART sources are routed; only the
           maskable-interrupt terms below need hardware IM2. */
        const bool dma_nmi = (machine->nextregs[0xCC] & 0x80) != 0 &&
            (machine->nmi_request || machine->multiface_nmi_active || machine->divmmc_nmi_active);
        interrupt_pauses_dma = dma_nmi;
        if (hardware_im2 && !interrupt_pauses_dma)
        {
            const unsigned in_service = machine->im2_in_service;
            const unsigned uart_in_service = ((in_service & 2) != 0 ? 3 : 0) |
                ((in_service & 4) != 0 ? 0x30 : 0) |
                ((in_service & (1u << 12)) != 0 ? 4 : 0) |
                ((in_service & (1u << 13)) != 0 ? 0x40 : 0);
            const unsigned raster_pending = machine->raster_pending;
            const unsigned raster_in_service = ((in_service & 1) != 0 ? 2 : 0) |
                ((in_service & (1u << 11)) != 0 ? 1 : 0);
            const bool dma_irq =
                (((raster_pending | raster_in_service) & machine->nextregs[0xCC] & 3) |
                 ((machine->ctc_pending | (in_service >> 3)) & machine->nextregs[0xCD] & 0x0F) |
                 ((machine->uart_int_pending | uart_in_service) & machine->nextregs[0xCE] & 0x77)) != 0;
            interrupt_pauses_dma = machine->cpu.im == 2 && dma_irq;
        }
        if (interrupt_pauses_dma)
            ++machine->dma.next_due;
        else
            next_dma_step(machine, machine->ticks);
    }
    /* The Z80 latches NMI on a rising edge, so a one-tick pulse suffices. */
    if (machine->nmi_request && machine->contention_wait == 0 &&
        !(machine->dma.active_burst && machine->dma.hold_cpu &&
          !interrupt_pauses_dma))
    {
        machine->cpu_pins |= Z80_NMI;
        machine->nmi_request = false;
    }
    else if ((machine->cpu_pins & Z80_NMI) != 0)
    {
        machine->cpu_pins &= ~Z80_NMI;
    }
    if (machine->dma.active_burst && machine->dma.hold_cpu && !interrupt_pauses_dma)
    {
        /* A continuous DMA transfer owns the bus: the CPU is frozen and
           drives no bus cycles, but time, interrupts and audio carry on. */
        pins = machine->cpu_pins;
        delay_bus = true;
    }
    else if (machine->contention_wait != 0)
    {
        pins = machine->cpu_pins;
        delay_bus = --machine->contention_wait != 0;
    }
    else
    {
        /* The classic ROM exchange-and-load entry can also be mapped by
           NextZXOS. Identify it before bypassing the pulse loader. */
        if (machine->tape_load_trap != NULL && machine->cpu.step == 192 &&
            machine->cpu.pc == 0x056C &&
            next_machine_read_memory(machine, 0x0568) == 0x02 &&
            next_machine_read_memory(machine, 0x0569) == 0x4F &&
            next_machine_read_memory(machine, 0x056A) == 0xBF &&
            next_machine_read_memory(machine, 0x056C) == 0xCD &&
            next_machine_read_memory(machine, 0x056D) == 0xE7 &&
            next_machine_read_memory(machine, 0x056E) == 0x05 &&
            machine->tape_load_trap(machine->tape_user_data, machine))
            machine->cpu_pins = z80_prefetch(&machine->cpu, machine->cpu.pc);
        if ((machine->cpu_pins & (Z80_IORQ | Z80_RD | Z80_M1)) == (Z80_IORQ | Z80_RD))
        {
            /* Sample on the clock where the Z80 consumes the byte, after
               any contention, rather than when the I/O strobe starts. */
            const uint8_t data = next_machine_read_port(machine, Z80_GET_ADDR(machine->cpu_pins));
            Z80_SET_DATA(machine->cpu_pins, data);
            sampled_io = machine->cpu_pins;
        }
        pins = z80_tick(&machine->cpu, machine->cpu_pins);
        if (machine->cpu_speed_multiplier == 1 &&
            (pins & (Z80_RD | Z80_WR)) != 0)
        {
            machine->contention_wait = next_contention_delay(machine, pins);
            delay_bus = machine->contention_wait != 0;
        }
    }
    const unsigned timing = next_ula_timing(machine);
    const uint32_t pulse_ticks = timing == 2 || timing >= 4 ? 36u : 32u;
    uint32_t line_remaining = 0;
    /* Evaluate against raster time so DMA stalls can neither miss the start
       of a pulse that's still active nor stretch its end. */
    if ((machine->nextregs[0x22] & 0x02) != 0 &&
        machine->frame_tstate >= machine->line_int_offset_tstates &&
        machine->frame_tstate <
            machine->line_int_offset_tstates + pulse_ticks)
    {
        line_remaining = (uint32_t)(machine->line_int_offset_tstates + pulse_ticks -
                                    machine->frame_tstate);
    }
    const uint32_t irq_start =
        (machine->raster_irq_dot * (uint32_t)machine->cpu_speed_multiplier + 3) / 4;
    if (machine->frame_tstate == irq_start)
        next_raster_interrupt(machine, 1);
    if (machine->frame_tstate == machine->line_int_offset_tstates)
        next_raster_interrupt(machine, 2);
    const uint32_t frame_remaining = !machine->frame_int_disabled &&
                                     machine->frame_tstate >= irq_start &&
                                     machine->frame_tstate < irq_start + pulse_ticks
                                         ? irq_start + pulse_ticks - machine->frame_tstate : 0;
    machine->line_int_pending = line_remaining != 0;
    machine->int_counter = (int)(line_remaining > frame_remaining ? line_remaining : frame_remaining);
    unsigned im2_source = 16;
    bool interrupt = frame_remaining != 0;
    if (hardware_im2 && machine->cpu.im == 2)
    {
        if (machine->raster_pending & 2)
            im2_source = 0;
        else if ((machine->uart_int_pending & 3) != 0)
            im2_source = 1;
        else if ((machine->uart_int_pending & 0x30) != 0)
            im2_source = 2;
        else if (machine->ctc_pending != 0)
        {
            unsigned channel = 0;
            while ((machine->ctc_pending & (1u << channel)) == 0)
                ++channel;
            im2_source = 3 + channel;
        }
        else if (machine->raster_pending & 1)
            im2_source = 11;
        else if ((machine->uart_int_pending & 4) != 0)
            im2_source = 12;
        else if ((machine->uart_int_pending & 0x40) != 0)
            im2_source = 13;
        if (machine->im2_in_service != 0 &&
            (machine->im2_in_service & ((1u << (im2_source + 1)) - 1)) != 0)
            im2_source = 16;
        interrupt = im2_source < 16;
    }
    else if (!hardware_im2)
    {
        interrupt = machine->int_counter != 0 ||
                    machine->tape_ticks < machine->uart_int_until ||
                    machine->ticks < machine->ctc_int_until;
    }
    if (interrupt)
        pins |= Z80_INT;
    else
        pins &= ~Z80_INT;
    /* A paged Multiface owns the bottom 16K, so its own interrupt handler at
       0x0038 must not arm divMMC automap. NextZXOS's snapshot launcher ends
       with RETN to a RET in the 48K ROM, which an armed divMMC would hide. */
    if (!delay_bus &&
        (pins & (Z80_M1 | Z80_MREQ | Z80_RD)) == (Z80_M1 | Z80_MREQ | Z80_RD) &&
        !machine->loader_active && !machine->multiface_paged &&
        (machine->nextregs[0x0A] & 0x10) != 0)
    {
        const uint16_t address = Z80_GET_ADDR(pins);
        /* A selected ROM bank can be hidden by an 8K RAM mapping.
           NR $B9 unconditional entries still apply in that case. */
        const bool rom3_eligible = address < 0x4000 && !machine->config_mode &&
                                   machine->rom_bank == 3 && machine->mmu[address >> 13] == 0xFF;

        if (machine->divmmc_automap_pending)
        {
            machine->divmmc_automap = true;
            machine->divmmc_automap_pending = false;
        }
        if ((address & 7) == 0 && address <= 0x0038)
        {
            const unsigned entry = address >> 3;
            const uint8_t mask = (uint8_t)(1u << entry);
            if ((machine->nextregs[0xB8] & mask) != 0)
            {
                const bool main_entry = (machine->nextregs[0xB9] & mask) != 0;
                if (main_entry || rom3_eligible)
                {
                    if ((machine->nextregs[0xBA] & mask) != 0)
                    {
                        machine->divmmc_automap = true;
                    }
                    else
                    {
                        machine->divmmc_automap_pending = true;
                    }
                }
            }
        }
        else if (rom3_eligible &&
                 (((machine->nextregs[0xBB] & 0x04) != 0 && address == 0x04C6) ||
                  ((machine->nextregs[0xBB] & 0x08) != 0 && address == 0x0562) ||
                  ((machine->nextregs[0xBB] & 0x10) != 0 && address == 0x04D7) ||
                  ((machine->nextregs[0xBB] & 0x20) != 0 && address == 0x056A)))
        {
            machine->divmmc_automap_pending = true;
        }
        else if (rom3_eligible && (machine->nextregs[0xBB] & 0x80) != 0 &&
                 (address & 0xFF00) == 0x3D00)
        {
            machine->divmmc_automap = true;
        }
    }
    if (delay_bus)
    {
        /* The bus transaction is serviced once when the stall ends. */
    }
    else if ((pins & (Z80_M1 | Z80_IORQ)) == (Z80_M1 | Z80_IORQ))
    {
        uint8_t vector = 0xFF;
        if (im2_source < 16)
        {
            machine->im2_in_service |= (uint16_t)(1u << im2_source);
            if (im2_source == 0)
                machine->raster_pending &= (uint8_t)~2;
            else if (im2_source == 11)
                machine->raster_pending &= (uint8_t)~1;
            if (im2_source >= 3 && im2_source <= 6)
                machine->ctc_pending &= (uint8_t)~(1u << (im2_source - 3));
            vector = (uint8_t)((machine->nextregs[0xC0] & 0xE0) | (im2_source << 1));
        }
        Z80_SET_DATA(pins, vector);
    }
    else if (pins & Z80_MREQ)
    {
        const uint16_t address = Z80_GET_ADDR(pins);
        const bool opcode_fetch = (pins & (Z80_M1 | Z80_RD)) == (Z80_M1 | Z80_RD);
        /* The Multiface pages in as the NMI handler's first opcode is
           fetched from 0x0066, so that opcode already comes from its ROM. */
        if (opcode_fetch && address == 0x0066 && machine->nmi_ack_pending)
        {
            next_nmi_acknowledged(machine);
            if (machine->multiface_nmi_active)
                machine->multiface_paged = true;
            else if ((machine->nextregs[0x0A] & 0x10) != 0)
            {
                if ((machine->nextregs[0xBB] & 2) != 0)
                    machine->divmmc_automap = true;
                else if ((machine->nextregs[0xBB] & 1) != 0)
                    machine->divmmc_automap_pending = true;
            }
        }
        if (pins & Z80_RD)
        {
            /* Plain RAM above 16K is read inline; the full decoder handles
               ROM, divMMC, Multiface, config mode and Layer 2 mapping. */
            uint8_t read_value =
                address >= 0x4000 &&
                        (address >= 0xC000 || (machine->layer2_map_control & 0xC4) != 0xC4)
                    ? machine->ram[(size_t)machine->mmu[address >> 13] * NEXT_MMU_SLOT_SIZE +
                                   (address & (NEXT_MMU_SLOT_SIZE - 1))]
                    : next_machine_read_memory(machine, address);
            if (!opcode_fetch && machine->nmi_retn_reads > 0)
            {
                /* A stackless RETN pops the address saved in NR$C2/C3. */
                read_value = machine->nextregs[machine->nmi_retn_reads == 2 ? 0xC2 : 0xC3];
                --machine->nmi_retn_reads;
            }
            Z80_SET_DATA(pins, read_value);
            if (timing == 3 && next_ula_contends_page(timing, machine->mmu[address >> 13]))
                machine->ula_bus_latch = read_value;
            if (opcode_fetch)
            {
                /* RETN (ED 45 and its mirrors, but not RETI) ends the
                   Multiface NMI and pages it out. */
                const bool retn = machine->last_m1_ed_prefix &&
                                  (read_value & 0xC7) == 0x45 &&
                                  read_value != 0x4D;
                if (machine->last_m1_ed_prefix && read_value == 0x4D &&
                    hardware_im2 && machine->cpu.im == 2)
                    machine->im2_in_service &= (uint16_t)(machine->im2_in_service - 1);
                machine->last_m1_ed_prefix =
                    !machine->last_m1_ed_prefix && read_value == 0xED;
                if (retn && machine->nmi_stackless_retn)
                {
                    machine->nmi_stackless_retn = false;
                    machine->nmi_retn_reads = 2;
                }
                if (retn && machine->multiface_nmi_active)
                {
                    machine->multiface_nmi_active = false;
                    machine->multiface_paged = false;
                    /* Exit hides the Multiface again: a later port read
                       must not page it back in without a fresh NMI. */
                    machine->multiface_invisible = true;
                }
                if (retn && machine->divmmc_nmi_active)
                {
                    machine->divmmc_nmi_active = false;
                    machine->divmmc_automap = false;
                    machine->divmmc_automap_pending = false;
                }
            }
        }
        else if (pins & Z80_WR)
        {
            if (timing == 3 && next_ula_contends_page(timing, machine->mmu[address >> 13]))
                machine->ula_bus_latch = Z80_GET_DATA(pins);
            if (machine->nmi_ack_pending)
            {
                /* Remember what the NMI acknowledge overwrites. */
                machine->nmi_write_address[0] = machine->nmi_write_address[1];
                machine->nmi_write_old_value[0] = machine->nmi_write_old_value[1];
                machine->nmi_write_address[1] = address;
                machine->nmi_write_old_value[1] = next_machine_read_memory(machine, address);
                if (machine->nmi_write_count < 2)
                    ++machine->nmi_write_count;
            }
            if (address >= 0x4000 &&
                (address >= 0xC000 || (machine->layer2_map_control & 0xC1) != 0xC1))
            {
                next_write_ram(machine, machine->mmu[address >> 13],
                               address & (NEXT_MMU_SLOT_SIZE - 1), Z80_GET_DATA(pins));
            }
            else
            {
                next_machine_write_memory(machine, address, Z80_GET_DATA(pins));
            }
        }
        /* When enabled, the exit window unmaps after the divMMC opcode read. */
        if (opcode_fetch && address >= 0x1FF8 && address <= 0x1FFF &&
            (machine->nextregs[0xBB] & 0x40) != 0)
        {
            machine->divmmc_automap = false;
            machine->divmmc_automap_pending = false;
        }
    }
    else if ((pins & (Z80_IORQ | Z80_WR | Z80_M1)) == (Z80_IORQ | Z80_WR))
    {
        const uint16_t port = Z80_GET_ADDR(pins);
        next_machine_write_port(machine, port, Z80_GET_DATA(pins));
    }
    machine->cpu_pins = pins;
    ++machine->ticks;
    {
        const uint64_t charge =
            machine->dma.pending_charge != 0 ? next_dma_take_charge(&machine->dma) : 0;
        if (charge == 0)
        {
            if (++machine->audio_cpu_divider >= machine->cpu_speed_multiplier)
            {
                machine->audio_cpu_divider = 0;
                next_audio_tick(machine);
            }
        }
        else
        {
            /* Cycles the DMA steals from the CPU still pass for audio. */
            next_audio_advance(machine, 1 + charge);
        }
        machine->ticks += charge;
        if (machine->ctc_clocked != 0)
            next_ctc_advance(machine, (charge + 1) * (8u / machine->cpu_speed_multiplier));
        next_advance_raster(machine, (uint32_t)(charge + 1));
    }
    if (machine->debug.callback.func != NULL)
    {
        const bool unsampled_io = (pins & (Z80_IORQ | Z80_RD | Z80_M1)) == (Z80_IORQ | Z80_RD);
        uint64_t debug_pins = delay_bus || unsampled_io ? pins & ~Z80_CTRL_PIN_MASK : pins;
        if (sampled_io != 0)
            debug_pins = (sampled_io & ~Z80_INT) | (pins & Z80_INT);
        machine->debug.callback.func(machine->debug.callback.user_data, debug_pins);
    }
    return pins;
}

/* True once a debugger hook has asked execution to stop. */
static bool next_machine_debug_stopped(const NextMachine *machine)
{
    return machine->debug.stopped != NULL && *machine->debug.stopped;
}

void next_machine_exec_frame(NextMachine *machine)
{
    uint64_t target;

    if (machine == NULL || !machine->initialized)
        return;
    next_wifi_poll_pi(machine->wifi);
    target = machine->frame_count + 1;
    if (machine->debug.callback.func != NULL)
    {
        /* The next call resumes from the same beam and CPU position. */
        while (machine->frame_count < target)
        {
            next_machine_tick_inline(machine);
            if (next_machine_debug_stopped(machine))
                return;
        }
    }
    else
    {
        while (machine->frame_count < target)
            next_machine_tick_inline(machine);
    }
    next_machine_sync_uart(machine);
    kbd_update(&machine->keyboard, 20000);
}

void next_machine_key_down(NextMachine *machine, int key_code)
{
    if (machine != NULL && machine->initialized)
    {
        kbd_key_down(&machine->keyboard, key_code);
    }
}

void next_machine_key_up(NextMachine *machine, int key_code)
{
    if (machine != NULL && machine->initialized)
    {
        kbd_key_up(&machine->keyboard, key_code);
    }
}

void next_machine_set_joystick_mask(NextMachine *machine, unsigned port, uint16_t mask)
{
    if (machine == NULL || port >= 2)
        return;
    machine->joystick_mask[port] = mask;
}

void next_machine_move_mouse(NextMachine *machine, int dx, int dy)
{
    if (machine == NULL || !machine->initialized)
        return;
    static const int scale[] = {1, 2, 3, 4};
    const int sensitivity = scale[machine->nextregs[0x0A] & 3];
    if (dx > 1000000) dx = 1000000;
    if (dx < -1000000) dx = -1000000;
    if (dy > 1000000) dy = 1000000;
    if (dy < -1000000) dy = -1000000;
    machine->mouse_x_remainder += dx * sensitivity;
    machine->mouse_y_remainder += dy * sensitivity;
    machine->mouse_x = (uint8_t)(machine->mouse_x + machine->mouse_x_remainder / 2);
    machine->mouse_y = (uint8_t)(machine->mouse_y + machine->mouse_y_remainder / 2);
    machine->mouse_x_remainder %= 2;
    machine->mouse_y_remainder %= 2;
}

void next_machine_set_mouse_buttons(NextMachine *machine, uint8_t buttons)
{
    if (machine == NULL || !machine->initialized)
        return;
    machine->mouse_buttons = buttons & 0x0F;
}

void next_machine_scroll_mouse(NextMachine *machine, int steps)
{
    if (machine == NULL || !machine->initialized)
        return;
    machine->mouse_wheel = (uint8_t)((machine->mouse_wheel + steps) & 15);
}

void next_machine_set_host_networking(NextMachine *machine, bool enabled)
{
    if (machine != NULL && machine->initialized)
        next_wifi_set_enabled(machine->wifi, enabled);
}

bool next_machine_host_networking_enabled(const NextMachine *machine)
{
    return machine != NULL && machine->initialized &&
           next_wifi_is_enabled(machine->wifi);
}

static uint8_t next_ula_palette_index(uint8_t attribute, bool ink)
{
    const uint8_t bright = (attribute >> 6) & 1;
    const uint8_t color = ink ? (attribute & 7) : ((attribute >> 3) & 7);
    return (uint8_t)(color + bright * 8);
}

static uint8_t next_timex_hires_attribute(uint8_t video_mode)
{
    const uint8_t ink = (video_mode >> 3) & 7;
    const uint8_t paper = ink ^ 7;
    return (uint8_t)(0x40 | (paper << 3) | ink);
}

static const uint8_t *next_tilemap_bank(
    const NextMachine *machine, uint8_t base, size_t *length)
{
    if ((base & 0x80) != 0)
    {
        *length = NEXT_MMU_SLOT_SIZE;
        return machine->ram + 7 * NEXT_NEX_BANK_SIZE;
    }
    *length = NEXT_NEX_BANK_SIZE;
    return machine->ram + 5 * NEXT_NEX_BANK_SIZE;
}

static int next_render_tilemap_scanline(
    const NextMachine *machine,
    int y,
    uint8_t *indices,
    uint8_t *present,
    uint8_t *below_ula,
    int max_width)
{
    const uint8_t control = machine->nextregs[0x6B];
    const int tiles_per_row = (control & 0x40) != 0 ? 80 : 40;
    const int width = tiles_per_row * 8;
    size_t map_len;
    size_t tiles_len;
    const uint8_t *map_buf;
    const uint8_t *tiles_buf;
    int map_offset_base;
    int tiles_offset_base;
    int xscale;
    int clip_x_start;
    int clip_x_end;
    bool strip_flags;
    int bytes_per_tile;
    int abs_y;
    int tile_y;
    int pixel_row;
    bool textmode;
    bool mode512;
    int x;

    for (x = 0; x < width && x < max_width; ++x)
    {
        indices[x] = 0;
        present[x] = 0;
        below_ula[x] = 0;
    }
    if (y < machine->tilemap_clip[2] || y > machine->tilemap_clip[3])
    {
        return width;
    }
    map_buf = next_tilemap_bank(machine, machine->nextregs[0x6E], &map_len);
    tiles_buf = next_tilemap_bank(machine, machine->nextregs[0x6F], &tiles_len);
    map_offset_base = (int)(machine->nextregs[0x6E] & 0x3F) << 8;
    tiles_offset_base = (int)(machine->nextregs[0x6F] & 0x3F) << 8;
    xscale = tiles_per_row == 80 ? 2 : 1;
    clip_x_start = (int)machine->tilemap_clip[0] * 2 * xscale;
    clip_x_end = ((int)machine->tilemap_clip[1] * 2 + 1) * xscale + (xscale - 1);
    strip_flags = (control & 0x20) != 0;
    bytes_per_tile = strip_flags ? 1 : 2;
    /* The scroll fields are signed; a negative value would flow through
       the modulo below into a negative index into map_buf. All current
       writers keep them non-negative, but clamp defensively. */
    const int scroll_x = machine->tilemap_scroll_x > 0 ? machine->tilemap_scroll_x : 0;
    const int scroll_y = machine->tilemap_scroll_y > 0 ? machine->tilemap_scroll_y : 0;
    abs_y = y + scroll_y;
    tile_y = (abs_y / 8) % 32;
    pixel_row = abs_y % 8;
    textmode = (control & 0x08) != 0;
    mode512 = (control & 0x02) != 0;

    for (x = 0; x < width && x < max_width; ++x)
    {
        int abs_x;
        int tile_x;
        int map_entry;
        uint8_t attr;
        int tile_index;
        int pixel_in_tile;
        if (x < clip_x_start || x > clip_x_end)
            continue;
        abs_x = x + scroll_x;
        tile_x = (abs_x / 8) % tiles_per_row;
        map_entry = (map_offset_base + (tile_y * tiles_per_row + tile_x) * bytes_per_tile) % (int)map_len;
        attr = machine->nextregs[0x6C];
        if (!strip_flags)
            attr = map_buf[(map_entry + 1) % (int)map_len];
        tile_index = map_buf[map_entry];
        if (mode512)
            tile_index |= (int)(attr & 0x01) << 8;
        below_ula[x] = (uint8_t)(((attr & 0x01) != 0 || mode512) && (control & 0x01) == 0);
        pixel_in_tile = abs_x % 8;

        if (textmode)
        {
            const int def_addr = (tiles_offset_base + tile_index * 8 + pixel_row) % (int)tiles_len;
            const int bit = (tiles_buf[def_addr] >> (7 - pixel_in_tile)) & 1;
            indices[x] = (uint8_t)((attr & 0xFE) | (uint8_t)bit);
            present[x] = 1;
            continue;
        }

        {
            int tx = pixel_in_tile;
            int ty = pixel_row;
            int palette_offset;
            int tile_data_base;
            uint8_t b;
            uint8_t nibble;
            if (((attr >> 3) & 1) != ((attr >> 1) & 1))
                tx = 7 - tx;
            if ((attr & 0x04) != 0)
                ty = 7 - ty;
            if ((attr & 0x02) != 0)
            {
                const int t = tx;
                tx = ty;
                ty = t;
            }
            palette_offset = (attr >> 4) & 0x0F;
            tile_data_base = (tiles_offset_base + tile_index * 32 + ty * 4) % (int)tiles_len;
            b = tiles_buf[(tile_data_base + tx / 2) % (int)tiles_len];
            nibble = (tx & 1) == 0 ? (uint8_t)((b >> 4) & 0x0F) : (uint8_t)(b & 0x0F);
            indices[x] = (uint8_t)((palette_offset << 4) | nibble);
            present[x] = 1;
        }
    }
    return width;
}

typedef struct NextMixerInput
{
    uint16_t ula_rgb;
    uint16_t tile_rgb;
    uint16_t sprite_rgb;
    uint16_t layer2_rgb;
    bool ula_enabled;
    bool ula_clipped;
    bool ula_classic_palette;
    bool border;
    bool tile_enabled;
    bool tile_pixel_enabled;
    bool tile_textmode;
    bool tile_below;
    bool sprite_enabled;
    bool layer2_enabled;
    bool layer2_priority;
    uint8_t transparency;
    uint8_t fallback;
    uint8_t blend_mode;
    uint8_t priority;
    bool stencil_mode;
} NextMixerInput;

static uint16_t next_fallback_color(uint8_t value)
{
    return next_palette_from_8bit(value);
}

static uint16_t next_mix_pixel(const NextMixerInput *in,
                               bool *classic_ula_output)
{
    const uint8_t transparency = in->transparency;
    const bool ula_mix_transparent =
        (uint8_t)(in->ula_rgb >> 1) == transparency || in->ula_clipped;
    const uint16_t ula_mix_rgb = ula_mix_transparent ? 0 : in->ula_rgb;
    const bool ula_transparent = ula_mix_transparent || !in->ula_enabled;
    const uint16_t ula_rgb = ula_transparent ? 0 : in->ula_rgb;
    const bool tile_transparent = !in->tile_pixel_enabled ||
                                  (in->tile_textmode && (uint8_t)(in->tile_rgb >> 1) == transparency) ||
                                  !in->tile_enabled;
    const uint16_t tile_rgb = tile_transparent ? 0 : in->tile_rgb;
    const bool stencil_transparent = ula_transparent || tile_transparent;
    const uint16_t stencil_rgb = stencil_transparent ? 0 : (uint16_t)(ula_rgb & tile_rgb);
    const uint16_t ulatm_rgb =
        !tile_transparent && (!in->tile_below || ula_transparent)
            ? tile_rgb
            : ula_rgb;
    const bool ulatm_transparent = ula_transparent && tile_transparent;
    const bool sprite_transparent = !in->sprite_enabled;
    const bool layer2_transparent =
        (uint8_t)(in->layer2_rgb >> 1) == transparency || !in->layer2_enabled;
    const bool layer2_priority = in->layer2_priority && !layer2_transparent;
    uint16_t ula_final_rgb;
    bool ula_final_transparent;
    bool ula_final_classic_ula;
    uint16_t mix_rgb = 0;
    uint16_t mix_top_rgb = 0;
    uint16_t mix_bottom_rgb = 0;
    bool mix_transparent = true;
    bool mix_top_transparent = true;
    bool mix_bottom_transparent = true;
    bool mix_top_classic_ula = false;
    bool mix_bottom_classic_ula = false;
    uint16_t out = next_fallback_color(in->fallback);
    const bool ula_border_sprite_mask =
        in->border && tile_transparent && !sprite_transparent;

    *classic_ula_output = false;

    if (in->stencil_mode && in->ula_enabled && in->tile_enabled)
    {
        ula_final_rgb = stencil_rgb;
        ula_final_transparent = stencil_transparent;
        ula_final_classic_ula = false;
    }
    else
    {
        ula_final_rgb = ulatm_rgb;
        ula_final_transparent = ulatm_transparent;
        ula_final_classic_ula = in->ula_classic_palette &&
                                (tile_transparent || (in->tile_below && !ula_transparent));
    }

    switch (in->blend_mode & 3)
    {
    case 0:
        mix_rgb = ula_mix_rgb;
        mix_transparent = ula_mix_transparent;
        mix_top_rgb = tile_rgb;
        mix_top_transparent = tile_transparent || in->tile_below;
        mix_bottom_rgb = tile_rgb;
        mix_bottom_transparent = tile_transparent || !in->tile_below;
        break;
    case 2:
        mix_rgb = ula_final_rgb;
        mix_transparent = ula_final_transparent;
        break;
    case 3:
        mix_rgb = tile_rgb;
        mix_transparent = tile_transparent;
        mix_top_rgb = ula_rgb;
        mix_top_transparent = ula_transparent || !in->tile_below;
        mix_top_classic_ula = in->ula_classic_palette && !ula_transparent;
        mix_bottom_rgb = ula_rgb;
        mix_bottom_transparent = ula_transparent || in->tile_below;
        mix_bottom_classic_ula = in->ula_classic_palette && !ula_transparent;
        break;
    default:
        if (in->tile_below)
        {
            mix_top_rgb = ula_rgb;
            mix_top_transparent = ula_transparent;
            mix_top_classic_ula = in->ula_classic_palette && !ula_transparent;
            mix_bottom_rgb = tile_rgb;
            mix_bottom_transparent = tile_transparent;
        }
        else
        {
            mix_top_rgb = tile_rgb;
            mix_top_transparent = tile_transparent;
            mix_bottom_rgb = ula_rgb;
            mix_bottom_transparent = ula_transparent;
            mix_bottom_classic_ula = in->ula_classic_palette && !ula_transparent;
        }
        break;
    }

    switch (in->priority & 7)
    {
    case 0:
        if (layer2_priority)
            out = in->layer2_rgb;
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        else if (!layer2_transparent)
            out = in->layer2_rgb;
        else if (!ula_final_transparent)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        break;
    case 1:
        if (!layer2_transparent)
            out = in->layer2_rgb;
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        else if (!ula_final_transparent)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        break;
    case 2:
        if (layer2_priority)
            out = in->layer2_rgb;
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        else if (!ula_final_transparent)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        else if (!layer2_transparent)
            out = in->layer2_rgb;
        break;
    case 3:
        if (!layer2_transparent)
            out = in->layer2_rgb;
        else if (!ula_final_transparent && !ula_border_sprite_mask)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        break;
    case 4:
        if (layer2_priority)
            out = in->layer2_rgb;
        else if (!ula_final_transparent && !ula_border_sprite_mask)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        else if (!layer2_transparent)
            out = in->layer2_rgb;
        break;
    case 5:
        if (layer2_priority)
            out = in->layer2_rgb;
        else if (!ula_final_transparent && !ula_border_sprite_mask)
        {
            out = ula_final_rgb;
            *classic_ula_output = ula_final_classic_ula;
        }
        else if (!layer2_transparent)
            out = in->layer2_rgb;
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        break;
    case 6:
    case 7:
    {
        int r = (int)((in->layer2_rgb >> 6) & 7) + (int)((mix_rgb >> 6) & 7);
        int g = (int)((in->layer2_rgb >> 3) & 7) + (int)((mix_rgb >> 3) & 7);
        int b = (int)(in->layer2_rgb & 7) + (int)(mix_rgb & 7);
        if ((in->priority & 7) == 6)
        {
            if (r > 7)
                r = 7;
            if (g > 7)
                g = 7;
            if (b > 7)
                b = 7;
        }
        else if (!mix_transparent)
        {
            r = r <= 4 ? 0 : (r >= 12 ? 7 : (r - 5));
            g = g <= 4 ? 0 : (g >= 12 ? 7 : (g - 5));
            b = b <= 4 ? 0 : (b >= 12 ? 7 : (b - 5));
        }
        const uint16_t blended =
            (uint16_t)(((r & 7) << 6) | ((g & 7) << 3) | (b & 7));
        if (layer2_priority)
            out = blended;
        else if (!mix_top_transparent)
        {
            out = mix_top_rgb;
            *classic_ula_output = mix_top_classic_ula;
        }
        else if (!sprite_transparent)
            out = in->sprite_rgb;
        else if (!mix_bottom_transparent)
        {
            out = mix_bottom_rgb;
            *classic_ula_output = mix_bottom_classic_ula;
        }
        else if (!layer2_transparent)
            out = blended;
        break;
    }
    }
    return out;
}

/* Number of INK bits in a ULANext mask (NR$42), or -1 when the mask is 255
   or not a contiguous run of low bits; PAPER then uses the NR$4A fallback. */
static int next_ulanext_ink_bits(uint8_t mask)
{
    int bits = 0;
    while (bits < 7 && (mask & (1u << bits)) != 0)
        ++bits;
    return mask == (uint8_t)((1u << bits) - 1u) && bits > 0 && bits < 8 ? bits : -1;
}

/* ULANext packs INKs from palette index 0 and PAPERs from index 128.
   ink_bits is next_ulanext_ink_bits(NR$42). */
static uint8_t next_ula_palette_entry(
    const NextMachine *machine, uint8_t attribute, bool ink, int ink_bits,
    bool *use_fallback)
{
    *use_fallback = false;
    if ((machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x01) != 0)
    {
        const uint8_t mask = machine->nextregs[0x42];
        if (ink)
            return (uint8_t)(attribute & mask);
        if (ink_bits < 0)
        {
            *use_fallback = true;
            return 0;
        }
        return (uint8_t)(0x80 + (attribute >> ink_bits));
    }
    return next_ula_palette_index(attribute, ink);
}

static uint8_t next_layer2_read(const NextMachine *machine, unsigned base_bank,
                                size_t offset)
{
    const unsigned bank = (base_bank + (unsigned)(offset / NEXT_NEX_BANK_SIZE)) & 0x7F;
    const size_t in_bank = offset & (NEXT_NEX_BANK_SIZE - 1);
    const uint8_t page = (uint8_t)(bank * 2 + (in_bank >= NEXT_MMU_SLOT_SIZE));
    return next_sram_ram_page(machine, page)[in_bank & (NEXT_MMU_SLOT_SIZE - 1)];
}

static bool next_layer2_pixel(const NextMachine *machine, int x, int y,
                              uint8_t *index, bool *priority)
{
    const unsigned mode = (machine->nextregs[NEXT_REG_LAYER2_MODE] >> 4) & 3;
    const unsigned base_bank = machine->nextregs[NEXT_REG_LAYER2_BASE] & 0x7F;
    const int width = mode == 2 ? 640 : (mode == 1 ? 320 : 256);
    const int height = mode == 0 ? 192 : 256;
    int sx;
    int sy;
    int clip_x = x;
    size_t offset;
    uint8_t raw;

    if (mode == 3 || x < 0 || y < 0 || x >= width || y >= height)
        return false;
    if (mode == 1)
        clip_x >>= 1;
    else if (mode == 2)
        clip_x >>= 2;
    if (clip_x < machine->layer2_clip[0] || clip_x > machine->layer2_clip[1] ||
        y < machine->layer2_clip[2] || y > machine->layer2_clip[3])
        return false;

    /* The X offset counts byte columns, each holding two 4bpp pixels. */
    const int scroll = machine->nextregs[0x16] | ((machine->nextregs[0x71] & 1) << 8);
    sx = (x + scroll * (mode == 2 ? 2 : 1)) % width;
    sy = (y + (int)machine->nextregs[0x17]) % height;
    if (mode == 0)
    {
        offset = (size_t)sy * 256 + (size_t)sx;
        raw = next_layer2_read(machine, base_bank, offset);
    }
    else if (mode == 1)
    {
        offset = (size_t)sx * 256 + (size_t)sy;
        raw = next_layer2_read(machine, base_bank, offset);
    }
    else
    {
        offset = (size_t)(sx >> 1) * 256 + (size_t)sy;
        raw = next_layer2_read(machine, base_bank, offset);
        raw = (sx & 1) == 0 ? (uint8_t)(raw >> 4) : (uint8_t)(raw & 0x0F);
    }
    *index = (uint8_t)(((((raw >> 4) +
                          (machine->nextregs[NEXT_REG_LAYER2_MODE] & 0x0F)) &
                         0x0F)
                        << 4) |
                       (raw & 0x0F));
    {
        const unsigned palette =
            (machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x04) ? 5 : 1;
        *priority = (machine->hw_palette_priority[palette][*index] & 2) != 0;
    }
    return true;
}

static uint16_t next_classic_palette_rgb(uint8_t index)
{
    const unsigned level = (index & 8) != 0 ? 7 : 6;
    return (uint16_t)(((index & 2) != 0 ? level << 6 : 0) |
                      ((index & 4) != 0 ? level << 3 : 0) |
                      ((index & 1) != 0 ? level : 0));
}

/* True when a 9-bit ULA palette entry holds the standard Spectrum colour for
   classic index 0-15, at either the 5/7 or 6/7 intensity convention.
   NextZXOS also adds one level of green to bright magenta so that it is not
   the default transparent colour. */
static bool next_ula_entry_is_standard(uint16_t entry, uint8_t index)
{
    const unsigned red = (entry >> 6) & 7;
    const unsigned green = (entry >> 3) & 7;
    const unsigned blue = entry & 7;
    const bool bright = (index & 8) != 0;
    const unsigned levels[3] = {red, green, blue};
    const bool present[3] = {(index & 2) != 0, (index & 4) != 0, (index & 1) != 0};

    for (unsigned channel = 0; channel < 3; ++channel)
    {
        const unsigned level = levels[channel];
        if (!present[channel])
        {
            const bool magenta_green = channel == 1 && bright && (index & 7) == 3 && level == 1;
            if (level != 0 && !magenta_green)
                return false;
        }
        else if (bright ? level != 7 : (level != 5 && level != 6))
        {
            return false;
        }
    }
    return true;
}

static uint32_t next_classic_palette_rgba(uint8_t index)
{
    const uint8_t level = (index & 8) != 0 ? 0xFF : 0xCD;
    return 0xFF000000u |
           ((index & 2) != 0 ? (uint32_t)level << 16 : 0) |
           ((index & 4) != 0 ? (uint32_t)level << 8 : 0) |
           ((index & 1) != 0 ? level : 0);
}

static uint8_t next_ula_screen_read(const NextMachine *machine, bool shadow,
                                    unsigned offset)
{
    if (!shadow)
        return machine->ram[5 * NEXT_NEX_BANK_SIZE + (offset & 0x3FFF)];
    return next_runtime_ram_page_const(
        machine, (uint8_t)(0x0E + ((offset & 0x3FFF) >> 13)))[offset & 0x1FFF];
}

static void next_prepare_ula_cell(const NextMachine *machine, NextUlaCell *cell,
                                  unsigned x, unsigned y)
{
    const unsigned scroll = machine->nextregs[0x26];
    cell->shadow = (machine->port_7ffd & 8) != 0;
    cell->timex = cell->shadow ? 0 : machine->timex_video_mode;
    cell->scroll = (uint8_t)((scroll & 7) * 2 + ((machine->nextregs[0x68] >> 2) & 1));
    cell->row = (uint8_t)((y + machine->nextregs[0x27]) % 192);
    cell->column = (uint8_t)((x + (scroll >> 3)) & 31);
}

static void next_fetch_ula_byte(const NextMachine *machine, NextUlaCell *cell, unsigned byte)
{
    const unsigned index = byte >> 1;
    const unsigned column = (cell->column + index) & 31;
    const unsigned bitmap = next_ula_bitmap_offset(column, cell->row);
    const unsigned mode = cell->timex & 7;
    const unsigned base = (mode & 1) != 0 ? 0x2000 : 0;
    if ((byte & 1) == 0)
        cell->pixels[index] = next_ula_screen_read(machine, cell->shadow, base + bitmap);
    else
    {
        const unsigned attr = (mode & 2) != 0 ? 0x2000 + bitmap
                             : base + 0x1800 + (cell->row >> 3) * 32 + column;
        cell->attributes[index] = next_ula_screen_read(machine, cell->shadow, attr);
    }
}

static NextUlaCell next_fetch_ula_cell(const NextMachine *machine, unsigned x, unsigned y)
{
    NextUlaCell cell;
    next_prepare_ula_cell(machine, &cell, x, y);
    for (unsigned byte = 0; byte < 4; ++byte)
        next_fetch_ula_byte(machine, &cell, byte);
    return cell;
}

static void next_fetch_ula_until(NextMachine *machine, unsigned beam)
{
    while (machine->ula_fetch_index < 192 * 32 && machine->ula_fetch_clock < beam)
    {
        const unsigned y = machine->ula_fetch_index / 32;
        const unsigned cell = machine->ula_fetch_index % 32;
        NextUlaCell *sample = &machine->ula_cells[y & 1][cell];
        if (machine->ula_fetch_phase == 0)
            next_prepare_ula_cell(machine, sample, cell, y);
        /* The first cell of each pair fetches its neighbour first. */
        const unsigned byte = machine->ula_fetch_phase ^ ((cell & 1) != 0 ? 0 : 2);
        next_fetch_ula_byte(machine, sample, byte);
        if (byte < 2)
        {
            machine->ula_float_clock = machine->ula_fetch_clock;
            machine->ula_float_byte = byte == 0 ? sample->pixels[0] : sample->attributes[0];
        }
        machine->ula_fetch_clock += 8;
        if (++machine->ula_fetch_phase == 4)
        {
            machine->ula_fetch_phase = 0;
            ++machine->ula_fetch_index;
            if (cell == 31)
                machine->ula_fetch_clock += machine->raster_dots * 2 - 32 * 32;
        }
    }
    if (machine->ula_fetch_index == 192 * 32)
        machine->ula_fetch_clock = UINT32_MAX;
}

static uint8_t next_lores_index(const NextMachine *machine, int x, int y)
{
    const bool radastan = (machine->nextregs[0x6A] & 0x20) != 0;
    const uint8_t px = (uint8_t)(x + machine->nextregs[0x32]);
    const uint16_t y_pre = (uint16_t)(y + machine->nextregs[0x33]) & 0x1FF;
    uint8_t py = (uint8_t)y_pre;
    uint16_t address;
    uint8_t data;

    if (y_pre >= 192)
        py = (uint8_t)(((((y_pre >> 6) + 1) & 3) << 6) | (y_pre & 0x3F));
    if (radastan)
    {
        address = (uint16_t)(((uint16_t)(py >> 1) << 6) | (px >> 2));
        /* Radastan display-file select is timex bit 0 XOR $6A bit 4. */
        if (((machine->timex_video_mode & 1) != 0) !=
            ((machine->nextregs[0x6A] & 0x10) != 0))
            address |= 0x2000;
        data = machine->ram[5 * NEXT_NEX_BANK_SIZE + (address & 0x3FFF)];
        return (uint8_t)(((machine->nextregs[0x6A] & 0x0F) << 4) |
                         ((px & 2) == 0 ? data >> 4 : data & 0x0F));
    }
    address = (uint16_t)(((uint16_t)(py >> 1) << 7) | (px >> 1));
    if (py >= 96)
        address = (uint16_t)((((((address >> 11) + 1) & 7) << 11) |
                              (address & 0x7FF)) &
                             0x3FFF);
    data = machine->ram[5 * NEXT_NEX_BANK_SIZE + address];
    return (uint8_t)((((((data >> 4) + (machine->nextregs[0x6A] & 0x0F)) &
                        0x0F)
                       << 4) |
                      (data & 0x0F)));
}

static void next_render_span(NextMachine *machine, int y, int width, int start, int end,
                             bool raster)
{
    const uint8_t tile_control = machine->nextregs[0x6B];
    const bool tile_enabled = (tile_control & 0x80) != 0;
    const bool tile_textmode = (tile_control & 0x08) != 0;
    const bool ula_enabled = (machine->nextregs[0x68] & 0x80) == 0;
    const bool lores_enabled = (machine->nextregs[0x15] & 0x80) != 0;
    const bool layer2_master_enabled = (machine->layer2_control & 0x02) != 0;
    const unsigned l2_mode =
        (machine->nextregs[NEXT_REG_LAYER2_MODE] >> 4) & 3;
    const bool timex_hires = (machine->port_7ffd & 8) == 0 &&
                            (machine->timex_video_mode & 7) == 6;
    const uint8_t hires_attr = next_timex_hires_attribute(machine->timex_video_mode);
    const unsigned ula_palette =
        (machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x02) != 0 ? 4 : 0;
    const unsigned layer2_palette =
        (machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x04) != 0 ? 5 : 1;
    const unsigned sprite_palette =
        (machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 0x08) != 0 ? 6 : 2;
    const unsigned tile_palette = (tile_control & 0x10) != 0 ? 7 : 3;
    const bool ula_next = (machine->nextregs[NEXT_REG_PALETTE_CONTROL] & 1) != 0;
    uint8_t tm_indices[NEXT_TILEMAP_MAX_WIDTH] = {0};
    uint8_t tm_present[NEXT_TILEMAP_MAX_WIDTH] = {0};
    uint8_t tm_below[NEXT_TILEMAP_MAX_WIDTH] = {0};
    uint8_t sprite_indices[NEXT_SPRITE_DISPLAY_WIDTH];
    uint8_t sprite_present[NEXT_SPRITE_DISPLAY_WIDTH] = {0};
    int tm_width = 0;
    uint32_t *row = machine->framebuffer + (size_t)y * (size_t)width;
    const int ulanext_ink_bits = next_ulanext_ink_bits(machine->nextregs[0x42]);
    const bool classic_ula_lookup = !ula_next && !lores_enabled;
    bool ula_standard[32];
    NextMixerInput input;
    NextUlaCell sampled_cell = {0};
    int last_cell = -1;

    if (classic_ula_lookup)
    {
        for (unsigned i = 0; i < 32; ++i)
            ula_standard[i] = next_ula_entry_is_standard(
                machine->hw_palette[ula_palette][i], (uint8_t)(i & 0x0F));
    }
    input.ula_enabled = ula_enabled;
    input.tile_enabled = tile_enabled;
    input.tile_textmode = tile_textmode;
    input.transparency = machine->nextregs[NEXT_REG_GLOBAL_TRANSPARENCY];
    input.fallback = machine->nextregs[0x4A];
    input.blend_mode = (machine->nextregs[0x68] >> 5) & 3;
    input.priority = (machine->nextregs[0x15] >> 2) & 7;
    input.stencil_mode = (machine->nextregs[0x68] & 1) != 0;

    if (tile_enabled)
        tm_width = next_render_tilemap_scanline(machine, y, tm_indices,
                                                tm_present, tm_below, NEXT_TILEMAP_MAX_WIDTH);
    memset(sprite_indices, 0, sizeof(sprite_indices));
    if (machine->sprites.enabled)
        next_sprite_render_scanline(&machine->sprites, y,
                                    machine->nextregs[0x4B], sprite_indices,
                                    sprite_present, NEXT_SPRITE_DISPLAY_WIDTH);

    for (int fb_x = start; fb_x < end; ++fb_x)
    {
        const int frame_x = width == 640 ? fb_x >> 1 : fb_x;
        const bool border = frame_x < 32 || frame_x >= 288 || y < 32 || y >= 224;
        int paper_x = frame_x - 32;
        int paper_y = y - 32;
        uint8_t ula_index = machine->border_color & 7;
        bool ula_fallback = false;
        bool ula_standard_colour = false;
        uint8_t l2_index = 0;
        uint8_t tile_index = 0;
        uint8_t sprite_index = 0;
        bool ink = false;
        bool l2_priority = false;
        bool layer2_enabled = false;
        bool tile_pixel_enabled = false;
        bool sprite_enabled = false;
        bool ula_clipped = false;
        bool classic_ula_output = false;

        if (!border)
        {
            const int sample_x = width == 640 ? fb_x - 64 : paper_x * 2;
            const int cell = paper_x >> 3;
            if (last_cell != cell)
            {
                const unsigned index = (unsigned)(paper_y * 32 + cell);
                sampled_cell = raster && index < machine->ula_fetch_index
                                   ? machine->ula_cells[paper_y & 1][cell]
                                   : next_fetch_ula_cell(machine, (unsigned)cell, (unsigned)paper_y);
                last_cell = cell;
            }
            const unsigned dot = (sample_x & 15) + sampled_cell.scroll;
            const unsigned column = dot >> 4;
            ula_clipped = paper_x < machine->ula_clip[0] ||
                          paper_x > machine->ula_clip[1] || paper_y < machine->ula_clip[2] ||
                          paper_y > machine->ula_clip[3];
            if (lores_enabled && !ula_clipped)
            {
                ula_index = next_lores_index(machine, paper_x, paper_y);
            }
            else if ((sampled_cell.timex & 7) == 6)
            {
                const uint8_t bits = (dot & 8) != 0 ? sampled_cell.attributes[column]
                                                   : sampled_cell.pixels[column];
                ink = (bits & (0x80 >> (dot & 7))) != 0;
                ula_index = next_ula_palette_entry(machine, next_timex_hires_attribute(sampled_cell.timex), ink,
                                                   ulanext_ink_bits, &ula_fallback);
            }
            else
            {
                const uint8_t attr = sampled_cell.attributes[column];
                ink = (sampled_cell.pixels[column] & (0x80 >> ((dot >> 1) & 7))) != 0;
                /* In ULANext mode bit 7 belongs to INK/PAPER, not FLASH. */
                if (!ula_next && (attr & 0x80) != 0 && (machine->frame_count & 16) != 0)
                    ink = !ink;
                ula_index = next_ula_palette_entry(machine, attr, ink,
                                                   ulanext_ink_bits, &ula_fallback);
            }
        }
        if (tile_enabled)
        {
            const int tx = tm_width == 640
                               ? (width == 640 ? fb_x : fb_x * 2)
                               : (width == 640 ? fb_x >> 1 : fb_x);
            if (tx >= 0 && tx < tm_width && tm_present[tx] != 0)
            {
                tile_index = tm_indices[tx];
                tile_pixel_enabled = tile_textmode ||
                                     (tile_index & 0x0F) != (machine->nextregs[0x4C] & 0x0F);
            }
        }
        if (machine->sprites.enabled && frame_x >= 0 && frame_x < NEXT_SPRITE_DISPLAY_WIDTH)
        {
            sprite_index = sprite_indices[frame_x];
            sprite_enabled = sprite_present[frame_x] != 0;
        }
        if (layer2_master_enabled)
        {
            const int lx = l2_mode == 2 ? fb_x : (l2_mode == 1 ? frame_x : paper_x);
            const int ly = l2_mode == 0 ? paper_y : y;
            layer2_enabled = next_layer2_pixel(
                machine, lx, ly, &l2_index, &l2_priority);
        }

        if (border && timex_hires && !lores_enabled)
        {
            ula_index = next_ula_palette_entry(machine, hires_attr, false,
                                               ulanext_ink_bits, &ula_fallback);
        }
        else if (ula_next && border && !lores_enabled)
        {
            /* The border takes the PAPER colour of the same value. */
            ula_fallback = ulanext_ink_bits < 0;
            ula_index = (uint8_t)(0x80 + (ula_fallback ? 0 : (machine->border_color & 7)));
        }
        input.ula_rgb = ula_fallback
                            ? next_fallback_color(machine->nextregs[0x4A])
                            : machine->hw_palette[ula_palette][ula_index];
        if (!ula_fallback && classic_ula_lookup)
        {
            /* The standard ULA looks up INKs at 0-15 and PAPERs (and the
               border) at 16-31. Transparency follows the real entry, while
               standard colours keep the classic Spectrum RGB on screen. */
            const uint8_t palette_index = (uint8_t)((ink ? 0 : 16) + (ula_index & 0x0F));
            input.ula_rgb = machine->hw_palette[ula_palette][palette_index];
            ula_standard_colour = ula_standard[palette_index];
        }
        input.tile_rgb = machine->hw_palette[tile_palette][tile_index];
        input.sprite_rgb = machine->hw_palette[sprite_palette][sprite_index];
        input.layer2_rgb = machine->hw_palette[layer2_palette][l2_index];
        input.ula_clipped = ula_clipped;
        input.ula_classic_palette = ula_standard_colour;
        input.border = border;
        input.tile_pixel_enabled = tile_pixel_enabled;
        input.tile_below = tile_enabled && tm_width > 0 &&
                           tm_below[tm_width == 640 ? (width == 640 ? fb_x : fb_x * 2) : (width == 640 ? fb_x >> 1 : fb_x)] != 0;
        input.sprite_enabled = sprite_enabled;
        input.layer2_enabled = layer2_enabled;
        /* Only palette entries with the priority bit set (NR$44) are priority. */
        input.layer2_priority = l2_priority;
        if (!tile_enabled && !sprite_enabled && !layer2_enabled &&
            ula_standard_colour && ula_enabled && !ula_clipped &&
            (uint8_t)(input.ula_rgb >> 1) != input.transparency)
        {
            row[fb_x] = next_classic_palette_rgba(ula_index & 0x0F);
        }
        else
        {
            const uint16_t color = next_mix_pixel(&input, &classic_ula_output);
            row[fb_x] = classic_ula_output
                            ? next_classic_palette_rgba(ula_index & 0x0F)
                            : next_palette_to_rgba(color);
        }
    }
}

static bool next_display_is_wide(const NextMachine *machine)
{
    const unsigned mode = (machine->nextregs[NEXT_REG_LAYER2_MODE] >> 4) & 3;
    const bool tilemap_80_columns = (machine->nextregs[0x6B] & 0xC0) == 0xC0;
    const bool half_scroll = (machine->nextregs[0x68] & 0x04) != 0 &&
                             (machine->nextregs[NEXT_REG_LAYER_SYSTEM] & 0x80) == 0;
    return mode == 2 || (machine->timex_video_mode & 7) == 6 ||
           tilemap_80_columns || half_scroll;
}

static void next_flush_raster_span(NextMachine *machine, unsigned row, unsigned clock)
{
    const unsigned start = machine->raster_span_start / 2;
    const unsigned end = clock / 2;
    machine->raster_span_start = clock;
    if (end <= start) return;
    const unsigned lines = machine->raster_lines;
    const unsigned y = (row + lines + 32 - machine->raster_paper_row) % lines;
    const unsigned next_y = (y + 1) % lines;
    const unsigned left = machine->raster_dots - 64;
    const bool draw_right = y < NEXT_DISPLAY_HEIGHT && start < 576;
    const bool draw_left = next_y < NEXT_DISPLAY_HEIGHT && end > left;
    if (!draw_right && !draw_left) return;
    machine->raster_wide_frame |= next_display_is_wide(machine);
    if (machine->framebuffer_width == 320 && machine->raster_wide_frame)
    {
        for (int i = 320 * NEXT_DISPLAY_HEIGHT; i-- > 0;)
        {
            machine->framebuffer[i * 2 + 1] = machine->framebuffer[i];
            machine->framebuffer[i * 2] = machine->framebuffer[i];
        }
        machine->framebuffer_width = 640;
    }
    const int width = machine->framebuffer_width;
    const int scale = 640 / width;
    if (draw_right)
    {
        const unsigned right = end < 576 ? end : 576;
        next_render_span(machine, y, width, (start + 64) / scale, (right + 64) / scale, true);
    }
    if (draw_left)
    {
        const unsigned first = start > left ? start : left;
        next_render_span(machine, next_y, width, (first - left) / scale, (end - left) / scale, true);
    }
}

static void next_flush_before_video_write(NextMachine *machine)
{
    const unsigned line_clocks = machine->raster_dots * 2;
    const unsigned beam = machine->frame_tstate * (8u / (unsigned)machine->cpu_speed_multiplier) +
                          machine->raster_subcycle;
    if (beam != 0)
        next_flush_raster_span(machine, beam / line_clocks, beam % line_clocks);
}

static void next_advance_raster(NextMachine *machine, uint32_t ticks)
{
    const unsigned clocks_per_tick = 8u / (unsigned)machine->cpu_speed_multiplier;
    unsigned line_clocks = machine->raster_dots * 2;
    unsigned frame_clocks = line_clocks * machine->raster_lines;
    unsigned beam = machine->frame_tstate * clocks_per_tick + machine->raster_subcycle;
    unsigned remaining = ticks * clocks_per_tick;
    if (beam >= frame_clocks)
        beam %= frame_clocks;
    while (remaining != 0)
    {
        const unsigned row = beam / line_clocks;
        const unsigned clock = beam % line_clocks;
        const unsigned lines = machine->raster_lines;
        unsigned advance = line_clocks - clock;
        if (clock == 0 && row == machine->raster_paper_row)
        {
            machine->raster_line_offset = machine->nextregs[0x64];
            next_update_line_interrupt(machine);
        }
        if (!next_copper_idle(&machine->copper_state))
        {
            const unsigned line = (row + lines - machine->raster_paper_row +
                                   machine->raster_line_offset) % lines;
            if (machine->copper_debt != 0)
                --machine->copper_debt;
            else
            {
                const NextCopperInstruction inst =
                    next_copper_step(&machine->copper_state, (uint16_t)line, (uint16_t)clock);
                if (inst.op == NEXT_COPPER_OP_MOVE)
                {
                    next_flush_raster_span(machine, row, clock);
                    next_write_nextreg(machine, inst.reg, inst.value);
                    machine->copper_debt = 1;
                }
            }
            advance = 1;
        }
        if (advance > remaining) advance = remaining;
        /* A DMA charge can skip CPU sample points inside this span. */
        if (ticks > 1)
        {
            const unsigned start = beam + (remaining == ticks * clocks_per_tick ? 1 : 0);
            const unsigned end = beam + advance;
            const unsigned ula = ((machine->raster_irq_dot * 2 + clocks_per_tick - 1) /
                                  clocks_per_tick) * clocks_per_tick;
            const uint64_t line = machine->line_int_offset_tstates * clocks_per_tick;
            if (start <= ula && ula < end)
                next_raster_interrupt(machine, 1);
            if (start <= line && line < end)
                next_raster_interrupt(machine, 2);
        }
        if (machine->ula_fetch_clock < beam + advance)
            next_fetch_ula_until(machine, beam + advance);
        if (clock + advance >= 1024)
            machine->ula_contention_disabled = (machine->nextregs[0x08] & 0x40) != 0;
        if (clock + advance == line_clocks)
        {
            next_flush_raster_span(machine, row, line_clocks);
            machine->raster_span_start = 0;
        }
        beam += advance;
        remaining -= advance;
        if (beam == frame_clocks)
        {
            beam = 0;
            if (machine->framebuffer_width == 640 && !machine->raster_wide_frame)
            {
                for (int i = 0; i < 320 * NEXT_DISPLAY_HEIGHT; ++i)
                    machine->framebuffer[i] = machine->framebuffer[i * 2];
                machine->framebuffer_width = 320;
            }
            machine->raster_wide_frame = false;
            ++machine->frame_count;
            machine->line_int_pending = false;
            machine->int_counter = 0;
            next_update_raster(machine);
            next_update_line_interrupt(machine);
            line_clocks = machine->raster_dots * 2;
            frame_clocks = line_clocks * machine->raster_lines;
        }
    }
    const unsigned new_clocks_per_tick = 8u / (unsigned)machine->cpu_speed_multiplier;
    machine->frame_tstate = beam / new_clocks_per_tick;
    machine->raster_subcycle = beam % new_clocks_per_tick;
}

#include "next_state.inc"

void next_machine_render_frame(NextMachine *machine)
{
    const int width = next_display_is_wide(machine) ? 640 : 320;
    machine->framebuffer_width = width;
    for (int y = 0; y < NEXT_DISPLAY_HEIGHT; ++y)
        next_render_span(machine, y, width, 0, width, false);
}

bool next_machine_load_nex_data(
    NextMachine *machine,
    const uint8_t *data,
    size_t data_size,
    NextNexLoadResult *result,
    char *error_buffer,
    size_t error_buffer_size)
{
    NextNexVersion version;
    bool has_palette;
    bool has_copper;
    size_t screen_size;
    size_t offset = NEXT_NEX_HEADER_SIZE;
    unsigned bank_count;
    unsigned loaded = 0;

    if (machine == NULL || !machine->initialized || machine->ram == NULL ||
        data == NULL || result == NULL)
    {
        next_set_error(error_buffer, error_buffer_size, "Invalid NEX load request.");
        return false;
    }
    if (data_size < NEXT_NEX_HEADER_SIZE || memcmp(data, "Next", 4) != 0)
    {
        next_set_error(error_buffer, error_buffer_size, "Not a valid NEX file.");
        return false;
    }
    if (!next_nex_version(data, &version))
    {
        next_set_error(error_buffer, error_buffer_size, "Unsupported NEX version.");
        return false;
    }
    if (data[8] > 1 || data[9] > NEXT_NEX_BANK_COUNT ||
        data[139] >= NEXT_NEX_BANK_COUNT)
    {
        next_set_error(error_buffer, error_buffer_size, "Invalid NEX memory requirements.");
        return false;
    }

    bank_count = next_nex_flagged_bank_count(data);
    /* Some programs shipped on the official System/Next image have a stale
       byte-9 count but a correct bank bitmap and payload. The distro loader
       follows the bitmap, so do the same for compatibility. */

    screen_size = next_nex_screen_size(data, version, &has_palette, &has_copper);
    if (has_palette && !next_add_size(&offset, NEXT_NEX_PALETTE_SIZE, data_size))
    {
        next_set_error(error_buffer, error_buffer_size, "Truncated NEX palette.");
        return false;
    }
    if (!next_add_size(&offset, screen_size, data_size))
    {
        next_set_error(error_buffer, error_buffer_size, "Truncated NEX loading screen.");
        return false;
    }
    if (has_copper && !next_add_size(&offset, NEXT_COPPER_SIZE, data_size))
    {
        next_set_error(error_buffer, error_buffer_size, "Truncated NEX copper program.");
        return false;
    }

    if (version == NEXT_NEX_VERSION_1_3)
    {
        const uint32_t declared_offset = next_read_u32(data + 144);
        if (declared_offset != 0 && declared_offset != offset)
        {
            next_set_error(error_buffer, error_buffer_size,
                           "NEX bank-data offset does not match its optional blocks.");
            return false;
        }
    }
    if ((size_t)bank_count * NEXT_NEX_BANK_SIZE > data_size - offset)
    {
        next_set_error(error_buffer, error_buffer_size, "Truncated NEX bank data.");
        return false;
    }

    if (data[134] == 0)
    {
        next_machine_reset(machine);
        /* NEX programs are launched by NextZXOS with the upper ROM-select bit
           set. Programs such as Spectron then select the 48K ROM by writing
           bit 4 to port 7FFD and expect physical ROM 3. */
        machine->port_1ffd = 0x04;
        machine->rom_bank = 2;
        machine->loader_active = false;
        machine->config_mode = false;
        machine->nextregs[0x0A] &= (uint8_t)~0x10;
    }
    if (has_palette)
    {
        memcpy(machine->palette, data + NEXT_NEX_HEADER_SIZE, NEXT_NEX_PALETTE_SIZE);
        for (unsigned index = 0; index < 256; ++index)
        {
            machine->hw_palette[1][index] = (uint16_t)(((uint16_t)machine->palette[index * 2] << 1) |
                                                       (machine->palette[index * 2 + 1] & 1));
            machine->hw_palette_priority[1][index] =
                (uint8_t)((machine->palette[index * 2 + 1] >> 6) & 3);
        }
    }

    {
        size_t screen_offset = NEXT_NEX_HEADER_SIZE +
                               (has_palette ? NEXT_NEX_PALETTE_SIZE : 0);
        next_copy_loading_screens(machine, data, &screen_offset, data, version);
        if (has_copper)
        {
            memcpy(machine->copper, data + screen_offset, NEXT_COPPER_SIZE);
            next_copper_set_write_ptr_low(&machine->copper_state, 0);
            next_copper_set_write_ptr_high_and_mode(&machine->copper_state, 0);
            for (size_t i = 0; i < NEXT_COPPER_SIZE; ++i)
            {
                next_copper_write_data(&machine->copper_state, data[screen_offset + i]);
            }
            next_copper_set_write_ptr_low(&machine->copper_state, 0);
            next_copper_set_write_ptr_high_and_mode(
                &machine->copper_state,
                (uint8_t)(NEXT_COPPER_START_ON_VBL << 6));
        }
    }

    {
        static const uint8_t first_banks[] = {5, 2, 0, 1, 3, 4};
        for (unsigned order = 0; order < NEXT_NEX_BANK_COUNT; ++order)
        {
            const unsigned bank = order < sizeof(first_banks)
                                      ? first_banks[order]
                                      : order;
            uint8_t *dest;
            if (data[18 + bank] == 0)
                continue;
            dest = machine->ram + (size_t)bank * NEXT_NEX_BANK_SIZE;
            memcpy(dest,
                   data + offset + (size_t)loaded * NEXT_NEX_BANK_SIZE,
                   NEXT_NEX_BANK_SIZE);
            ++loaded;
        }
    }

    machine->initial_sp = next_read_u16(data + 12);
    machine->initial_pc = next_read_u16(data + 14);
    machine->mmu[6] = (uint8_t)(data[139] * 2);
    machine->mmu[7] = (uint8_t)(data[139] * 2 + 1);
    machine->nextregs[NEXT_REG_MMU0 + 6] = machine->mmu[6];
    machine->nextregs[NEXT_REG_MMU0 + 7] = machine->mmu[7];
    if ((data[10] & 0x01) != 0)
    {
        machine->nextregs[NEXT_REG_LAYER2_BASE] = 9;
        machine->layer2_control |= 0x02;
    }
    if (version == NEXT_NEX_VERSION_1_3 && (data[10] & 0x40) != 0)
    {
        if (data[152] == 1)
            machine->nextregs[NEXT_REG_LAYER2_MODE] = 0x10 | (data[138] & 0x0F);
        else if (data[152] == 2)
            machine->nextregs[NEXT_REG_LAYER2_MODE] = 0x20 | (data[138] & 0x0F);
        if (data[152] == 1 || data[152] == 2)
        {
            machine->nextregs[NEXT_REG_LAYER2_BASE] = 9;
            machine->layer2_control |= 0x02;
        }
    }
    machine->cpu_pins = z80_reset(&machine->cpu);
    machine->cpu.sp = machine->initial_sp;
    machine->cpu_pins = z80_prefetch(&machine->cpu, machine->initial_pc);

    memset(result, 0, sizeof(*result));
    result->version = version;
    result->stack_pointer = machine->initial_sp;
    result->program_counter = machine->initial_pc;
    result->file_handle_address = next_read_u16(data + 140);
    result->entry_bank = data[139];
    result->border_color = data[11] & 0x07;
    result->banks_loaded = (uint8_t)loaded;
    result->preserve_nextregs = data[134] != 0;
    result->runnable = machine->initial_pc != 0;
    result->appended_data_offset = offset + (size_t)loaded * NEXT_NEX_BANK_SIZE;
    return true;
}

bool next_machine_load_snx_data(
    NextMachine *machine,
    const uint8_t *data,
    size_t data_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    enum {
        SNX_HEADER_SIZE = 27,
        SNX_BANK_SIZE = 0x4000,
        SNX_48K_SIZE = SNX_HEADER_SIZE + 3 * SNX_BANK_SIZE,
        SNX_TRAILER_SIZE = 4,
        SNX_128K_SIZE = SNX_48K_SIZE + SNX_TRAILER_SIZE + 5 * SNX_BANK_SIZE
    };
    uint8_t snapshot_mmu[NEXT_MMU_SLOT_COUNT] = {
        0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
    uint8_t paged_page[0x4000];
    uint16_t stack_pointer;
    uint16_t program_counter = 0;
    uint8_t selected_bank = 0;
    bool is_128k;

    /* A 128K snapshot stores the five remaining banks, or six when the paged
       bank is 2 or 5 (that bank then also appears in the 48K section). */
    if (machine == NULL || !machine->initialized || data == NULL ||
        (data_size != SNX_48K_SIZE && data_size != SNX_128K_SIZE &&
         data_size != SNX_128K_SIZE + SNX_BANK_SIZE))
    {
        next_set_error(error_buffer, error_buffer_size,
                       "Unsupported or corrupt SNX snapshot.");
        return false;
    }
    if (data[25] > 2)
    {
        next_set_error(error_buffer, error_buffer_size,
                       "Invalid interrupt mode in SNX snapshot.");
        return false;
    }
    stack_pointer = next_read_u16(data + 23);
    if (data_size == SNX_48K_SIZE && (stack_pointer < 0x4000 || stack_pointer == 0xFFFF))
    {
        next_set_error(error_buffer, error_buffer_size,
                       "Invalid SNX program-counter stack address.");
        return false;
    }

    is_128k = data_size != SNX_48K_SIZE;
    if (is_128k)
    {
        const uint8_t *trailer = data + SNX_48K_SIZE;
        program_counter = next_read_u16(trailer);
        if (trailer[3] != 0)
        {
            next_set_error(error_buffer, error_buffer_size,
                           "TR-DOS-paged SNX snapshots require a Beta Disk ROM.");
            return false;
        }
        selected_bank = (uint8_t)(trailer[2] & 0x07);
        if (data_size != ((selected_bank == 2 || selected_bank == 5)
                              ? SNX_128K_SIZE + SNX_BANK_SIZE
                              : SNX_128K_SIZE))
        {
            next_set_error(error_buffer, error_buffer_size,
                           "128K SNX snapshot has the wrong RAM-bank count.");
            return false;
        }
        snapshot_mmu[6] = (uint8_t)(selected_bank * 2);
        snapshot_mmu[7] = (uint8_t)(selected_bank * 2 + 1);
    }

    /* An SNX is a SNA whose surrounding NextZXOS/divMMC state must stay
       alive.  Replace only the legacy address space and CPU state; the
       SD controller, divMMC RAM and open filesystem context are preserved. */
    memcpy(machine->ram + 5 * NEXT_NEX_BANK_SIZE,
           data + SNX_HEADER_SIZE, SNX_BANK_SIZE);
    memcpy(machine->ram + 4 * NEXT_MMU_SLOT_SIZE,
           data + SNX_HEADER_SIZE + SNX_BANK_SIZE, SNX_BANK_SIZE);
    memcpy(paged_page, data + SNX_HEADER_SIZE + 2 * SNX_BANK_SIZE, SNX_BANK_SIZE);

    if (is_128k)
    {
        const uint8_t *trailer = data + SNX_48K_SIZE;
        size_t offset = SNX_48K_SIZE + SNX_TRAILER_SIZE;

        memcpy(next_runtime_ram_page(machine, (uint8_t)(selected_bank * 2)),
               paged_page, NEXT_MMU_SLOT_SIZE);
        memcpy(next_runtime_ram_page(machine, (uint8_t)(selected_bank * 2 + 1)),
               paged_page + NEXT_MMU_SLOT_SIZE, NEXT_MMU_SLOT_SIZE);
        for (uint8_t bank = 0; bank < 8; ++bank)
        {
            if (bank == 5 || bank == 2 || bank == selected_bank)
                continue;
            memcpy(next_runtime_ram_page(machine, (uint8_t)(bank * 2)),
                   data + offset, NEXT_MMU_SLOT_SIZE);
            memcpy(next_runtime_ram_page(machine, (uint8_t)(bank * 2 + 1)),
                   data + offset + NEXT_MMU_SLOT_SIZE, NEXT_MMU_SLOT_SIZE);
            offset += SNX_BANK_SIZE;
        }
        machine->port_7ffd = trailer[2];
    }
    else
    {
        memcpy(machine->ram, paged_page, SNX_BANK_SIZE);
        machine->port_7ffd = 0x10;
    }

    memcpy(machine->mmu, snapshot_mmu, sizeof(snapshot_mmu));
    for (unsigned slot = 0; slot < NEXT_MMU_SLOT_COUNT; ++slot)
        machine->nextregs[NEXT_REG_MMU0 + slot] = snapshot_mmu[slot];

    machine->port_1ffd = 0x04;
    machine->port_dffd = 0;
    machine->paging_locked = is_128k && (machine->port_7ffd & 0x20) != 0;
    machine->rom_bank = (uint8_t)(((machine->port_1ffd & 0x04) >> 1) |
                                  ((machine->port_7ffd & 0x10) >> 4));
    machine->loader_active = false;
    machine->config_mode = false;
    machine->divmmc_automap = false;
    machine->divmmc_automap_pending = false;
    machine->border_color = data[26] & 7;

    machine->cpu_pins = z80_reset(&machine->cpu);
    machine->cpu.i = data[0];
    machine->cpu.hl2 = next_read_u16(data + 1);
    machine->cpu.de2 = next_read_u16(data + 3);
    machine->cpu.bc2 = next_read_u16(data + 5);
    machine->cpu.af2 = next_read_u16(data + 7);
    machine->cpu.hl = next_read_u16(data + 9);
    machine->cpu.de = next_read_u16(data + 11);
    machine->cpu.bc = next_read_u16(data + 13);
    machine->cpu.iy = next_read_u16(data + 15);
    machine->cpu.ix = next_read_u16(data + 17);
    machine->cpu.iff2 = (data[19] & 0x04) != 0;
    machine->cpu.iff1 = machine->cpu.iff2;
    machine->cpu.r = data[20];
    machine->cpu.af = next_read_u16(data + 21);
    machine->cpu.sp = stack_pointer;
    machine->cpu.im = data[25];
    if (!is_128k)
    {
        program_counter =
            (uint16_t)(next_machine_read_memory(machine, stack_pointer) |
                       ((uint16_t)next_machine_read_memory(
                            machine, (uint16_t)(stack_pointer + 1))
                        << 8));
        machine->cpu.sp = (uint16_t)(stack_pointer + 2);
    }
    machine->initial_pc = program_counter;
    machine->initial_sp = machine->cpu.sp;
    machine->cpu_pins = z80_prefetch(&machine->cpu, program_counter);
    z80_set_z80n_enabled(&machine->cpu, true);
    z80_set_z80n_nextreg_callback(&machine->cpu,
                                  next_z80n_write_reg, machine);
    return true;
}

