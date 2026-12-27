#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*tab5_audio_done_fn)(uint8_t *pcm, size_t bytes);
bool tab5_audio_start(tab5_audio_done_fn done);
void tab5_audio_stop(void);
unsigned tab5_recorded_ms(void);
unsigned tab5_mic_peak(void);
bool tab5_audio_play(uint8_t *pcm, size_t bytes, void (*done)(bool));
bool tab5_audio_playing(void);
void tab5_audio_play_stop(void);

void tab5_set_volume(unsigned level);
