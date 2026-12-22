/*
 * Built-in test tune for the Bluetooth A2DP source.
 *
 * A sine wavetable plus a short second harmonic, per-note attack/release
 * envelope, fixed point phase accumulation: no libm, no audio files.
 */
#include <string.h>
#include "melody.h"

#define MELODY_SAMPLE_RATE 44100u
/* 128-entry sine table, one full cycle, peak +/-16000 (~-6 dBFS). */
#define MELODY_LUT_BITS 7
#define MELODY_LUT_SIZE (1u << MELODY_LUT_BITS)
#define MELODY_ATTACK_SAMPLES (MELODY_SAMPLE_RATE * 8u / 1000u)
#define MELODY_RELEASE_SAMPLES (MELODY_SAMPLE_RATE * 30u / 1000u)

typedef struct {
    uint16_t freq; /* Hz, 0 = rest */
    uint16_t ms;   /* note length */
} melody_note_t;

/* "Frere Jacques"-like phrase in C major, loops forever. */
static const melody_note_t s_notes[] = {
    {523, 300}, {587, 300}, {659, 300}, {523, 300},
    {523, 300}, {587, 300}, {659, 300}, {523, 300},
    {659, 300}, {698, 300}, {784, 600},
    {659, 300}, {698, 300}, {784, 600},
    {784, 150}, {880, 150}, {784, 150}, {698, 150}, {659, 300}, {523, 300},
    {784, 150}, {880, 150}, {784, 150}, {698, 150}, {659, 300}, {523, 300},
    {523, 300}, {392, 300}, {523, 600},
    {0, 500},
};

#define MELODY_NOTE_COUNT (sizeof(s_notes) / sizeof(s_notes[0]))

static const int16_t s_sine[MELODY_LUT_SIZE] = {
        0,    785,   1568,   2348,   3121,   3888,   4645,   5390,
     6123,   6841,   7542,   8226,   8889,   9531,  10150,  10745,
    11314,  11855,  12368,  12851,  13304,  13724,  14111,  14464,
    14782,  15065,  15311,  15521,  15693,  15827,  15923,  15981,
    16000,  15981,  15923,  15827,  15693,  15521,  15311,  15065,
    14782,  14464,  14111,  13724,  13304,  12851,  12368,  11855,
    11314,  10745,  10150,   9531,   8889,   8226,   7542,   6841,
     6123,   5390,   4645,   3888,   3121,   2348,   1568,    785,
        0,   -785,  -1568,  -2348,  -3121,  -3888,  -4645,  -5390,
    -6123,  -6841,  -7542,  -8226,  -8889,  -9531, -10150, -10745,
   -11314, -11855, -12368, -12851, -13304, -13724, -14111, -14464,
   -14782, -15065, -15311, -15521, -15693, -15827, -15923, -15981,
   -16000, -15981, -15923, -15827, -15693, -15521, -15311, -15065,
   -14782, -14464, -14111, -13724, -13304, -12851, -12368, -11855,
   -11314, -10745, -10150,  -9531,  -8889,  -8226,  -7542,  -6841,
    -6123,  -5390,  -4645,  -3888,  -3121,  -2348,  -1568,   -785,
};

static uint32_t s_phase;       /* 32-bit phase accumulator of the current note */
static uint32_t s_note;        /* index into s_notes[] */
static uint32_t s_note_pos;    /* samples already generated for s_note */
static uint32_t s_note_len;    /* total samples of s_note */

static uint32_t note_length(uint32_t note)
{
    uint32_t len = (uint32_t)s_notes[note].ms * MELODY_SAMPLE_RATE / 1000u;
    return len > 0 ? len : 1u;
}

void melody_reset(void)
{
    s_phase = 0;
    s_note = 0;
    s_note_pos = 0;
    s_note_len = note_length(0);
}

void melody_fill(int16_t *dst, size_t frames, uint8_t channels)
{
    if (dst == NULL || frames == 0) {
        return;
    }
    if (channels == 0) {
        channels = 1;
    }
    if (s_note_len == 0) {
        melody_reset();
    }

    for (size_t f = 0; f < frames; f++) {
        int16_t value = 0;
        const uint16_t freq = s_notes[s_note].freq;

        if (freq != 0) {
            s_phase += (uint32_t)(((uint64_t)freq << 32) / MELODY_SAMPLE_RATE);
            const uint32_t idx = s_phase >> (32 - MELODY_LUT_BITS);
            const uint32_t idx2 = (s_phase >> (32 - MELODY_LUT_BITS - 1)) & (MELODY_LUT_SIZE - 1);
            int32_t sample = s_sine[idx] + (s_sine[idx2] >> 2);

            /* Attack at the start of the note, release towards its end. */
            uint32_t env = 255;
            if (s_note_pos < MELODY_ATTACK_SAMPLES) {
                env = s_note_pos * 255u / MELODY_ATTACK_SAMPLES;
            }
            const uint32_t remain = s_note_len - s_note_pos;
            if (remain < MELODY_RELEASE_SAMPLES) {
                const uint32_t rel = remain * 255u / MELODY_RELEASE_SAMPLES;
                if (rel < env) {
                    env = rel;
                }
            }
            value = (int16_t)((sample * (int32_t)env) / 255);
        }

        for (uint8_t c = 0; c < channels; c++) {
            dst[f * channels + c] = value;
        }

        if (++s_note_pos >= s_note_len) {
            s_note_pos = 0;
            s_phase = 0;
            if (++s_note >= MELODY_NOTE_COUNT) {
                s_note = 0;
            }
            s_note_len = note_length(s_note);
        }
    }
}
