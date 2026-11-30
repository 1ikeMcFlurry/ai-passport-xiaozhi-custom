#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned extra_q8;  // Additional linear gain in 1/256 steps.
} xz_playback_level_t;

typedef enum { XZ_PLAYBACK_SPEECH, XZ_PLAYBACK_RADIO } xz_playback_source_t;

// Apply once per decoded mono frame, before sending its samples to the speaker.
void xz_playback_level_apply(xz_playback_level_t *level, int16_t *pcm,
                             size_t samples, unsigned rate, unsigned volume, xz_playback_source_t source);
