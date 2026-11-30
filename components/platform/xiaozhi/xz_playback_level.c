#include "xz_playback_level.h"
#include <stdlib.h>

enum { unity = 256, peak_ceiling = 19660 };

static unsigned min_u(unsigned a, unsigned b) { return a < b ? a : b; }

static unsigned headroom(unsigned input, unsigned ceiling) {
    return input >= ceiling ? 0 : ceiling * unity / input - unity;
}

void xz_playback_level_apply(xz_playback_level_t *level, int16_t *pcm,
                             size_t samples, unsigned rate, unsigned volume, xz_playback_source_t source) {
    if (volume <= 80 || !samples || !rate) {
        level->extra_q8 = 0;
        return;
    }

    // Both decoders supply an entire frame (at most 1440 samples). Use its
    // actual peak and mean magnitude; no lookahead buffer or added latency.
    unsigned peak = 0, sum = 0;
    for (size_t i = 0; i < samples; ++i) {
        unsigned magnitude = (unsigned)abs(pcm[i]);
        sum += magnitude;
        if (magnitude > peak) peak = magnitude;
    }
    unsigned mean = sum / samples;
    if (peak <= 512 || mean <= 48) {
        level->extra_q8 = 0;
        return;
    }
    // Lower-level broadcasts can use the 8 dB difference to City Radio's
    // maximum. The calibrated DAC and the peak guard apply to both sources.
    unsigned max_extra = source == XZ_PLAYBACK_RADIO ? 384 : unity;
    unsigned target_mean = source == XZ_PLAYBACK_RADIO ? 5400 : 3600;
    unsigned wanted = (min_u(volume, 100) - 80) * max_extra / 20;
    if (peak < 1024) wanted = wanted * (peak - 512) / 512;
    unsigned safe = headroom(peak, peak_ceiling);
    wanted = min_u(wanted, min_u(safe, headroom(mean, target_mean)));

    unsigned start = level->extra_q8;
    if (!start && !wanted) return;
    unsigned ramp = wanted == start ? 0 : samples;
    if (wanted > start) {
        // Rise to full boost over ~200 ms. Avoid pumping between syllables.
        unsigned rise = ((unsigned)samples * max_extra * 5 + rate - 1) / rate;
        wanted = min_u(wanted, start + rise);
    } else if (wanted < start) {
        ramp = min_u(ramp, rate / 100);  // Back off within 10 ms.
        if (start > safe) {
            // Finish the ramp before the first peak the old gain would push
            // over the ceiling. Already loud peaks pass through at unity.
            for (unsigned i = 0; i < ramp; ++i) {
                if ((unsigned)abs(pcm[i]) * (unity + start) > peak_ceiling * unity) {
                    ramp = i;
                    break;
                }
            }
        }
    }
    int gain = (int)start * 65536;
    int step = ramp && wanted != start ? ((int)wanted - (int)start) * 65536 / (int)ramp : 0;
    for (unsigned i = 0; i < ramp; ++i) {
        gain += step;
        pcm[i] += pcm[i] * (gain / 65536) / unity;
    }
    if (wanted) {
        for (size_t i = ramp; i < samples; ++i)
            pcm[i] += pcm[i] * (int)wanted / unity;
    }
    level->extra_q8 = wanted;
}
