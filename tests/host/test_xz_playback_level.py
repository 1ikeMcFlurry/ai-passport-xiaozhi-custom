"""Exercise high-volume playback gain and its peak guard on decoded PCM frames."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_ble_advertising import function

ROOT = Path(__file__).resolve().parents[2]
CASES = r'''
#include "xz_playback_level.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void constant(int16_t *pcm, unsigned n, int sample) {
    for (unsigned i = 0; i < n; ++i) pcm[i] = i % 2 ? -sample : sample;
}

static void check_source(xz_playback_source_t mode) {
    unsigned max_extra = mode == XZ_PLAYBACK_RADIO ? 384 : 256;
    int16_t pcm[1440], input[1440];
    const unsigned rates[] = {8000, 16000, 24000, 32000, 44100, 48000};
    for (unsigned k = 0; k < sizeof rates / sizeof *rates; ++k) {
        unsigned rate = rates[k], n = rate <= 24000 ? rate * 60 / 1000 : 1152;
        xz_playback_level_t state = {0};
        for (unsigned v = 0; v <= 100; v += 5) {
            for (unsigned round = 0; round < 24; ++round) {
                constant(pcm,n,1600);
                xz_playback_level_apply(&state,pcm,n,rate,v,mode);
            }
            unsigned measured = abs(pcm[n-1]);
            int expected = v <= 80 ? 1600 : 1600 + 1600 * ((v-80)*max_extra/20) / 256;
            assert((int)measured == expected);
        }
        // Spot transients at the start, middle and end of a fully boosted frame.
        const int positions[] = {0, 1, 17, (int)n-1};
        const int extremes[] = {-32768, -30000, -19661, 19660, 25001, 32767};
        for (unsigned p = 0; p < sizeof positions / sizeof *positions; ++p) {
            for (unsigned e = 0; e < sizeof extremes / sizeof *extremes; ++e) {
                state.extra_q8 = max_extra; constant(pcm,n,1600);
                pcm[positions[p]] = extremes[e];
                xz_playback_level_apply(&state,pcm,n,rate,100,mode);
                assert(pcm[positions[p]] == extremes[e] && state.extra_q8 == 0);
            }
        }
        constant(pcm,n,1600); memcpy(input,pcm,n*sizeof *pcm);
        state.extra_q8=max_extra; xz_playback_level_apply(&state,pcm,n,rate,80,mode);
        assert(!memcmp(input,pcm,n*sizeof *pcm) && !state.extra_q8);
        for(unsigned level=0;level<=512;level+=64) {
            constant(pcm,n,level); memcpy(input,pcm,n*sizeof *pcm);
            state.extra_q8=max_extra; xz_playback_level_apply(&state,pcm,n,rate,100,mode);
            assert(!memcmp(input,pcm,n*sizeof *pcm) && !state.extra_q8);
        }
        constant(pcm,n,14000); memcpy(input,pcm,n*sizeof *pcm);
        xz_playback_level_apply(&state,pcm,n,rate,100,mode);
        assert(!memcmp(input,pcm,n*sizeof *pcm));
    }
    // A loud transient among quiet samples must never wrap or exceed its original
    // magnitude. While applying extra gain, absolute output stays below the ceiling.
    uint32_t noise = 181; xz_playback_level_t s={0};
    for (unsigned frame=0;frame<500;++frame) {
        for (unsigned i=0;i<1440;++i) {
            noise = noise*1664525u+1013904223u;
            input[i] = frame%9==8 ? (int16_t)(noise>>16) : (int16_t)((noise>>16)%4401-2200);
        }
        memcpy(pcm,input,sizeof pcm);
        xz_playback_level_apply(&s,pcm,1440,24000,100,mode);
        for(unsigned i=0;i<1440;i++) {
            assert(abs(pcm[i]) >= abs(input[i]));
            assert(abs(input[i]) >= 19660 ? pcm[i] == input[i] : abs(pcm[i]) <= 19660);
            assert((int32_t)input[i]*pcm[i]>=0);
        }
    }
}

int main(void) {
    check_source(XZ_PLAYBACK_SPEECH);
    check_source(XZ_PLAYBACK_RADIO);
    puts("Speech and radio passed six rates, sliders, gain limits, transients and 500 mixed frames each.");
}
'''


class PlaybackLevel(unittest.TestCase):
    def test_level_and_peaks(self):
        component = ROOT/'components/platform/xiaozhi'
        with tempfile.TemporaryDirectory() as temp:
            src, exe = Path(temp)/'level.c', Path(temp)/'level'
            src.write_text(CASES)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined,address', '-I', str(component), str(src),
                            str(component/'xz_playback_level.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_radio_fade_preserves_both_polarities(self):
        # Capture the production write path on startup and after a refill.
        source = (ROOT / 'components/platform/xiaozhi/xz_radio_player.c').read_text()
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define HAL_AUDIO_DUPLEX_FRAMES 120
typedef struct { void *audio; } config_t;
typedef struct {
    config_t *config;
    int16_t pcm[360], output[120];
    unsigned fade, output_used, output_samples, write_peak;
    uint64_t write_us;
} player_t;
static int16_t played[360];
static size_t pos;
static bool xz_online_cancelled(void) { return false; }
static int64_t esp_timer_get_time(void) { return 0; }
static int hal_audio_write(void *dev, const void *data, size_t n, size_t *written) {
    (void)dev;
    assert(n == 120 * sizeof(int16_t) && pos + 120 <= 360);
    memcpy(played + pos, data, n);
    pos += 120;
    *written = n;
    return 0;
}
'''
        main = r'''
int main(void) {
    config_t config = {0};
    player_t p = {.config = &config};
    const int16_t signal[] = {-32768, 32767, -1000, 1000, -1, 1};
    const int chunks[] = {13, 119, 228};
    for (int run = 0; run < 2; ++run) {
        pos = 0;
        p.fade = HAL_AUDIO_DUPLEX_FRAMES;
        int offset = 0;
        for (int k = 0; k < 3; ++k) {
            for (int i = 0; i < chunks[k]; ++i) p.pcm[i] = signal[(offset+i) % 6];
            assert(write_pcm(&p, chunks[k]));
            offset += chunks[k];
        }
        assert(pos == 360 && !p.fade && !p.output_used);
        for (int i = 0; i < 360; ++i) {
            int sample = signal[i % 6];
            assert(played[i] == (i < 120 ? sample * i / 120 : sample));
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as temp:
            src, exe = Path(temp)/'fade.c', Path(temp)/'fade'
            src.write_text(harness + function(source, 'write_pcm') + main)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined,address', str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
