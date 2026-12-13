#pragma once
/*
    sp0256.h    -- General Instrument SP0256-AL2 Narrator speech processor

    Pull model: call sp0256_tick() once per 10 kHz output sample and mix
    the returned float (about -1..1). The vocal-tract filter steps and the
    allophone filter data are adapted from the MIT-licensed pico-speek
    project (see sp0256_data.h / sp0256_LICENSE.txt for the licence and
    provenance); the playback, queuing, repeat-tail and intonation logic
    here follows the Currah uSpeech hardware behaviour:

    - LRQ/busy is asserted from loading an allophone until it finishes;
      a further allophone written in that window is queued (one deep).
    - When an allophone finishes and nothing follows, the chip sustains
      the final frame indefinitely ("shhhhh...") until a new allophone
      is loaded; busy reads clear during the sustained tail.
    - Intonation (the Currah 3000h/3001h oscillator switch) raises the
      pitch about 7%; the change settles over a fraction of a second.

    #include "sp0256.h" and define CHIPS_IMPL in one file, like the other
    chips headers. The state is plain data so the zx snapshot code can
    copy it verbatim.
*/
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t rnd;             /* noise LFSR */
    int32_t delay[2][6];      /* vocal-tract filter delay lines */
    int32_t out;              /* last filter output, about +-2047 */
    uint32_t frame_index;     /* index into the voice table */
    uint32_t last_frame_index;
    uint32_t frames_left;
    uint32_t cycles_left;
    uint32_t samples_left;    /* samples left in the current pitch cycle */
    uint32_t cycle_period;    /* latched pitch-cycle length at cycle start */
    uint8_t delay_index;
    uint8_t queued_allophone;
    bool active;              /* an allophone is playing */
    bool queued_valid;
    bool tail_loop;           /* sustaining the final frame, not busy */
    bool intonation_high;
    float pitch_scale;        /* current pitch-period multiplier */
} sp0256_t;

void sp0256_init(sp0256_t *chip);
void sp0256_reset(sp0256_t *chip);
/* Load an allophone (0..63). Starts immediately when idle (including
   during a sustained tail), otherwise queues one allophone deep. */
void sp0256_set_allophone(sp0256_t *chip, uint8_t allophone);
/* LRQ as seen by the Currah status port bit 0: true while a loaded
   allophone is still playing. */
bool sp0256_busy(const sp0256_t *chip);
void sp0256_set_intonation(sp0256_t *chip, bool high);
/* Advance one 10 kHz sample; returns the output in about [-1,1]. */
float sp0256_tick(sp0256_t *chip);

#ifdef __cplusplus
}
#endif

/*-- IMPLEMENTATION ----------------------------------------------------------*/
#ifdef CHIPS_IMPL
#include <string.h>
#include "sp0256_data.h"

enum { SP0256_SAMPLE_HZ = 10000, SP0256_ALLAPHONES = 64 };

static uint32_t sp0256_frame_period(const sp0256_t *chip, const voice_t *frame)
{
    float period = (float)(frame->tim != 0 ? frame->tim : 64) * chip->pitch_scale;
    if (period < 1.0f)
        period = 1.0f;
    return (uint32_t)(period + 0.5f);
}

static void sp0256_begin_frame(sp0256_t *chip)
{
    const voice_t *frame = &voice[chip->frame_index];
    chip->cycles_left = frame->ncy;
    chip->samples_left = sp0256_frame_period(chip, frame);
    chip->cycle_period = chip->samples_left;
    chip->last_frame_index = chip->frame_index;
}

static void sp0256_start(sp0256_t *chip, uint8_t allophone)
{
    chip->frame_index = al_ptr[allophone];
    chip->frames_left = al_ptr[allophone + 1] - al_ptr[allophone];
    chip->active = true;
    chip->tail_loop = false;
    sp0256_begin_frame(chip);
}

void sp0256_init(sp0256_t *chip)
{
    memset(chip, 0, sizeof(*chip));
    chip->rnd = 1;
    chip->pitch_scale = 1.0f;
}

void sp0256_reset(sp0256_t *chip)
{
    const bool high = chip->intonation_high;
    sp0256_init(chip);
    chip->intonation_high = high;
    chip->pitch_scale = high ? 0.935f : 1.0f;
}

void sp0256_set_allophone(sp0256_t *chip, uint8_t allophone)
{
    allophone &= 0x3F;
    if (chip->active && !chip->tail_loop)
    {
        chip->queued_allophone = allophone;
        chip->queued_valid = true;
        return;
    }
    memset(chip->delay, 0, sizeof(chip->delay));
    chip->queued_valid = false;
    sp0256_start(chip, allophone);
}

bool sp0256_busy(const sp0256_t *chip)
{
    if (!chip->active)
    {
        return false;
    }
    if (!chip->tail_loop)
    {
        return true;
    }
    /* Sustained tail: measured hardware pulses busy briefly at each
       repeat of the final frame (Maziac), so report busy through the
       first pitch cycle of every repeat. */
    return chip->cycles_left >= voice[chip->frame_index].ncy;
}

void sp0256_set_intonation(sp0256_t *chip, bool high)
{
    chip->intonation_high = high;
}

float sp0256_tick(sp0256_t *chip)
{
    /* Intonation settles gradually, like the switched oscillator+RC
       network on the real unit. */
    const float target = chip->intonation_high ? 0.935f : 1.0f;
    chip->pitch_scale += (target - chip->pitch_scale) * (1.0f / 1500.0f);

    if (!chip->active)
        return 0.0f;

    const voice_t *frame = &voice[chip->frame_index];
    if (frame->tim == 0)
    {
        /* Unvoiced: noise exciter on every sample. */
        chip->out = frame->vol;
        const uint32_t lsb = chip->rnd & 1;
        chip->rnd >>= 1;
        if (lsb != 0)
        {
            chip->rnd ^= 0x4001;
            chip->out = -(int32_t)frame->vol;
        }
    }
    else if (chip->samples_left == chip->cycle_period)
    {
        /* Exactly one excitation impulse per pitch cycle, against the
           period latched at cycle start (live pitch changes must not
           re-trigger it within the same cycle). */
        chip->out = frame->vol;
    }
    else
    {
        chip->out = 0;
    }

    for (int i = 0; i < NSPFLT; ++i)
    {
        chip->out += ((int32_t)frame->fa[i] * chip->delay[chip->delay_index][i] >> 8) +
                     ((int32_t)frame->fb[i] * chip->delay[1 - chip->delay_index][i] >> 9);
        chip->delay[1 - chip->delay_index][i] = chip->out;
    }
    chip->delay_index ^= 1;
    if (chip->out > 2047)
        chip->out = 2047;
    else if (chip->out < -2047)
        chip->out = -2047;

    if (--chip->samples_left == 0)
    {
        if (--chip->cycles_left == 0)
        {
            if (!chip->tail_loop && --chip->frames_left == 0)
            {
                if (chip->queued_valid)
                {
                    const uint8_t next = chip->queued_allophone;
                    memset(chip->delay, 0, sizeof(chip->delay));
                    chip->queued_valid = false;
                    sp0256_start(chip, next);
                    return (float)chip->out / 2047.0f;
                }
                /* Sustain the final frame until the next load, but
                   report not-busy so software can write again. */
                chip->tail_loop = true;
                chip->frame_index = chip->last_frame_index;
                chip->frames_left = 1;
                sp0256_begin_frame(chip);
                return (float)chip->out / 2047.0f;
            }
            if (!chip->tail_loop)
            {
                ++chip->frame_index;
                sp0256_begin_frame(chip);
                return (float)chip->out / 2047.0f;
            }
            sp0256_begin_frame(chip);
            return (float)chip->out / 2047.0f;
        }
        chip->samples_left = sp0256_frame_period(chip, frame);
        chip->cycle_period = chip->samples_left;
    }
    return (float)chip->out / 2047.0f;
}

#endif /* CHIPS_IMPL */
