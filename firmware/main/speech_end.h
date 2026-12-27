#pragma once
#include <stdbool.h>

// 4096 bytes at 16 kHz / mono / 16 bit = 128 ms per block.
enum { STARTUP_BLOCKS = 2, MIN_RECORD_BLOCKS = 24, QUIET_BLOCKS = 14, TRIM_BLOCKS = 7 };

typedef struct {
    unsigned blocks, loud, quiet, strongest;
    bool started;
} speech_end_t;

static inline bool speech_startup_clip(const speech_end_t *s, unsigned peak) {
    return s->blocks < STARTUP_BLOCKS && peak >= 32767;
}

static inline bool speech_end_block(speech_end_t *s, unsigned level) {
    // Do not let codec startup arm the silence timer or set its reference level.
    if (++s->blocks <= STARTUP_BLOCKS) return false;
    if (level > s->strongest) s->strongest = level;
    if (!s->started) {
        s->loud = level >= 120 ? s->loud + 1 : 0;
        s->started = s->loud >= 2;
        return false;
    }
    unsigned threshold = s->strongest / 10;
    if (threshold < 60) threshold = 60;
    if (threshold > 120) threshold = 120;
    s->quiet = level < threshold ? s->quiet + 1 : 0;
    return s->blocks >= MIN_RECORD_BLOCKS && s->quiet >= QUIET_BLOCKS;
}
