#include "tab5_audio.h"
#include "speech_end.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RECORD_MAX_BYTES 320000
#define RECORD_BLOCK 4096

static atomic_int audio_mode;
static atomic_uint output_level = 35;

void tab5_set_volume(unsigned level) {
    if (level <= 100) atomic_store(&output_level, level);
}

static atomic_uint recorded_ms, mic_peak;

unsigned tab5_recorded_ms(void) { return atomic_load(&recorded_ms); }
unsigned tab5_mic_peak(void) { return atomic_load(&mic_peak); }

static atomic_bool stop_requested, play_stop_requested;
static tab5_audio_done_fn completed;
static esp_codec_dev_handle_t microphone;
static esp_codec_dev_handle_t speaker;

static void record_task(void *unused) {
    (void)unused;
    uint8_t *pcm = heap_caps_malloc(RECORD_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t used = 0;
    speech_end_t speech = {0};
    if (pcm && !microphone) microphone = bsp_audio_codec_microphone_init();
    esp_codec_dev_sample_info_t format = {.sample_rate = 16000, .channel = 1, .bits_per_sample = 16};
    if (pcm && microphone && esp_codec_dev_open(microphone, &format) == 0) {
        esp_codec_dev_set_in_gain(microphone, 30.0);
        while (!atomic_load(&stop_requested) && used + RECORD_BLOCK <= RECORD_MAX_BYTES) {
            if (esp_codec_dev_read(microphone, pcm + used, RECORD_BLOCK) != 0) { used = 0; break; }
            const int16_t *samples = (const int16_t *)(pcm + used);
            unsigned peak = 0, sum = 0;
            for (size_t i = 0; i < RECORD_BLOCK / sizeof(int16_t); i++) {
                unsigned level = abs((int)samples[i]);
                sum += level;
                if (level > peak) peak = level;
            }
            // Keep normal early speech. A clipped startup block would also
            // defeat the bridge's peak-based gain correction.
            if (speech_startup_clip(&speech, peak)) {
                memset(pcm + used, 0, RECORD_BLOCK);
                peak = sum = 0;
            }
            used += RECORD_BLOCK;
            atomic_store(&mic_peak, peak);
            atomic_store(&recorded_ms, used / 32);
            if (speech_end_block(&speech, sum / (RECORD_BLOCK / sizeof(int16_t)))) {
                used -= TRIM_BLOCKS * RECORD_BLOCK; // Keep a short tail for the recognizer.
                break;
            }
        }
        esp_codec_dev_close(microphone);
    }
    bool accept = speech.started || (atomic_load(&stop_requested) && speech.strongest >= 40);
    completed(pcm, accept ? used : 0);
    atomic_store(&audio_mode, 0);
    vTaskDelete(NULL);
}

bool tab5_audio_start(tab5_audio_done_fn done) {
    int expected = 0;
    if (!done || !atomic_compare_exchange_strong(&audio_mode, &expected, 1)) return false;
    atomic_store(&mic_peak, 0);
    atomic_store(&recorded_ms, 0);
    completed = done;
    atomic_store(&stop_requested, false);
    if (xTaskCreate(record_task, "tab5_record", 8192, NULL, 4, NULL) != pdPASS) {
        atomic_store(&audio_mode, 0);
        return false;
    }
    return true;
}

void tab5_audio_stop(void) { atomic_store(&stop_requested, true); }

typedef struct { uint8_t *pcm; size_t bytes; void (*done)(bool); } playback_t;

static void playback_task(void *arg) {
    playback_t *play = arg;
    bool success = false;
    if (!speaker) speaker = bsp_audio_codec_speaker_init();
    esp_codec_dev_sample_info_t format = {.sample_rate = 16000, .channel = 1, .bits_per_sample = 16};
    if (speaker && esp_codec_dev_open(speaker, &format) == 0) {
        unsigned applied = 101;
        success = true;
        for (size_t offset = 0; offset < play->bytes && !atomic_load(&play_stop_requested);) {
            size_t length = play->bytes - offset;
            if (length > RECORD_BLOCK) length = RECORD_BLOCK;
            // Only this task touches the open codec. A muted block still
            // advances playback even on codecs whose minimum gain is audible.
            unsigned level = atomic_load(&output_level);
            if (level != applied) {
                if (esp_codec_dev_set_out_vol(speaker, level) != 0) { success = false; break; }
                applied = level;
            }
            if (!level) memset(play->pcm + offset, 0, length);
            if (esp_codec_dev_write(speaker, play->pcm + offset, length) != 0) { success = false; break; }
            offset += length;
        }
        esp_codec_dev_close(speaker);
    }
    free(play->pcm);
    void (*done)(bool) = play->done;
    free(play);
    atomic_store(&audio_mode, 0);
    done(success);
    vTaskDelete(NULL);
}

bool tab5_audio_play(uint8_t *pcm, size_t bytes, void (*done)(bool)) {
    int expected = 0;
    if (!pcm || !bytes || bytes > RECORD_MAX_BYTES || bytes % 2 || !done ||
        !atomic_compare_exchange_strong(&audio_mode, &expected, 2)) return false;
    playback_t *play = malloc(sizeof(*play));
    if (!play) { atomic_store(&audio_mode, 0); return false; }
    *play = (playback_t){.pcm = pcm, .bytes = bytes, .done = done};
    atomic_store(&play_stop_requested, false);
    if (xTaskCreate(playback_task, "tab5_playback", 8192, play, 4, NULL) != pdPASS) {
        free(play); atomic_store(&audio_mode, 0); return false;
    }
    return true;
}

bool tab5_audio_playing(void) { return atomic_load(&audio_mode) == 2; }
void tab5_audio_play_stop(void) { atomic_store(&play_stop_requested, true); }
