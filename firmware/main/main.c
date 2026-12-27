#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef TAB5_PREVIEW
#include "preview_port.h"
#else
#include "bsp/esp-bsp.h"
#include "driver/usb_serial_jtag.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "tab5_network.h"
#include "tab5_audio.h"
#endif
#include "cJSON.h"
#include "lvgl.h"
#include "tab5_keyboard.h"
#include "tab5_face.h"

LV_FONT_DECLARE(font_jp);
#define MAX_FRAME 49152
#define MAX_INPUT_BYTES 2048
static lv_obj_t *status_label, *user_label, *reply_label, *input, *send_button, *new_button, *keyboard;
static lv_obj_t *keyboard_toggle, *keyboard_toggle_label;
static lv_obj_t *ime_bar, *ime_label, *ime_mode_label, *candidate_row;
static lv_obj_t *candidate_buttons[16], *candidate_labels[16];
static lv_obj_t *reply_area, *input_row;
static lv_obj_t *avatar_area, *avatar_image, *avatar_name;
static lv_obj_t *audio_button_label, *speak_button_label;
static bool avatar_mode;
static bool face_requested;
static lv_obj_t *face_button_label, *face_status_label;
static bool avatar_mic_supported;
static bool avatar_tts_supported;
static bool avatar_mouth_available;
static char avatar_reply[12001];
static uint8_t avatar_pixels[96 * 96 * 2];
static uint8_t avatar_mouth_pixels[96 * 96 * 2];
static lv_image_dsc_t avatar_descriptor = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 96, .h = 96, .stride = 192},
    .data_size = sizeof(avatar_pixels), .data = avatar_pixels,
};
static lv_image_dsc_t avatar_mouth_descriptor = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 96, .h = 96, .stride = 192},
    .data_size = sizeof(avatar_mouth_pixels), .data = avatar_mouth_pixels,
};
static void show_keyboard(bool show);
static bool busy, connected, physical_keyboard, japanese = true, ime_ready, ime_convert_pending;
static char ime_raw[97], ime_id[24], ime_reading[384], ime_preview[384], ime_words[16][257];
static int ime_count, ime_choice = -1;
static bool ime_commit(void);
static void ime_request(void);
static uint32_t keyboard_events;
static int64_t last_seen;
static char audio_capture_id[24];
static bool narrating, narration_stopped;
static char pending_id[24], active_agent[97], chosen_agent[97];
static lv_obj_t *agent_page;
static void agents_close(lv_event_t *event);
static uint32_t boot_id, sequence;
static atomic_bool current_network;
#ifndef TAB5_PREVIEW
static SemaphoreHandle_t transport_write_lock;
static bool audio_recording, audio_stop_requested;
static uint8_t *audio_pending;
static size_t audio_pending_size;
static bool audio_cancelled;
static int64_t audio_deadline;
static uint8_t *play_pending;
static size_t play_expected, play_used;
static int play_index;
static bool play_waiting;
#endif

#include "desk.h"

static void controls(void) {
    if (busy || !connected) {
        lv_obj_add_state(send_button, LV_STATE_DISABLED);
        lv_obj_add_state(new_button, LV_STATE_DISABLED);
        lv_obj_add_state(input, LV_STATE_DISABLED);
        lv_obj_add_state(keyboard, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(send_button, LV_STATE_DISABLED);
        lv_obj_remove_state(new_button, LV_STATE_DISABLED);
        lv_obj_remove_state(input, LV_STATE_DISABLED);
        lv_obj_remove_state(keyboard, LV_STATE_DISABLED);
    }
}

static bool menu_available(void) {
    if (!connected) {
        lv_label_set_text(status_label, "PCのUSBブリッジ、またはTailscaleに接続してください");
        return false;
    }
    if (busy) {
        lv_label_set_text(status_label, "処理中です。完了してから操作してください");
        return false;
    }
    return true;
}

static bool send_json_transport(cJSON *message, int expected_network) {
    char *line = cJSON_PrintUnformatted(message);
    if (!line) return false;
    size_t len = strlen(line);
    if (len + 1 > MAX_FRAME) { free(line); return false; }
#ifndef TAB5_PREVIEW
    bool network = atomic_load(&current_network);
    if ((expected_network >= 0 && network != (bool)expected_network) || network != tab5_network_online()) {
        free(line); return false;
    }
    if (!transport_write_lock || xSemaphoreTake(transport_write_lock, pdMS_TO_TICKS(3000)) != pdTRUE) {
        free(line); return false;
    }
    if (network) {
        bool sent = tab5_network_send(line, len);
        xSemaphoreGive(transport_write_lock);
        free(line);
        return sent;
    }
#endif
#ifdef TAB5_PREVIEW
    (void)expected_network;
#endif
    // The USB TX ring accepts a whole write or rejects it. Keep the transport
    // lock through the newline so other tasks cannot interleave JSON frames.
    size_t written = 0;
    while (written < len) {
        size_t part = len - written;
        if (part > 1024) part = 1024;
        int count = usb_serial_jtag_write_bytes(line + written, part, pdMS_TO_TICKS(3000));
        if (count <= 0) break;
        written += (size_t)count;
    }
    int end = usb_serial_jtag_write_bytes("\n", 1, pdMS_TO_TICKS(100));
#ifndef TAB5_PREVIEW
    xSemaphoreGive(transport_write_lock);
#endif
    free(line);
    return written == len && end == 1;
}

static bool send_json(cJSON *message) { return send_json_transport(message, -1); }

static void submit(lv_event_t *event) {
    if (busy || !connected) return;
    bool fresh = event && lv_event_get_user_data(event) != NULL;
    if (!fresh && ime_raw[0]) { ime_commit(); return; }
    const char *text = lv_textarea_get_text(input);
    if (!fresh && (!text[0] || strlen(text) > MAX_INPUT_BYTES)) {
        lv_label_set_text(status_label, "入力は1〜2048バイトにしてください");
        return;
    }
    snprintf(pending_id, sizeof(pending_id), "%08lx-%08lx",
             (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *message = cJSON_CreateObject();
    cJSON_AddStringToObject(message, "type", avatar_mode ? (fresh ? "avatar_new" : "avatar_submit") : (fresh ? "new" : "submit"));
    cJSON_AddStringToObject(message, "id", pending_id);
    if (avatar_mode && *active_agent) cJSON_AddStringToObject(message, "agentId", active_agent);
    if (!fresh) cJSON_AddStringToObject(message, "text", text);
    if (avatar_mode && !fresh) {
        cJSON_AddBoolToObject(message, "stream", true);
        narration_stopped = false;
    }
    bool sent = send_json(message);
    cJSON_Delete(message);
    busy = sent;
    if (sent && !fresh) {
        if (avatar_mode) strcpy(desk_turn_id, pending_id);
        lv_label_set_text_fmt(user_label, "あなた: %s", text);
        lv_obj_remove_flag(user_label, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(reply_label, "xangi: 返事を待っています…");
        lv_obj_scroll_to_y(lv_obj_get_parent(reply_label), 0, LV_ANIM_OFF);
    }
    lv_label_set_text(status_label, sent ? "送信中…" : "送信失敗。再接続してください");
    controls();
}

static bool decode_avatar_pixels(const cJSON *pixels, uint8_t *output, size_t size);
#include "pet.h"
#include "usage.h"

static char home_id[24], opening_id[24];
static int64_t opening_deadline, home_deadline;
static bool home_start, home_loaded;

static void reset_home_link(void) {
    agents_close(NULL);
    home_deadline = opening_deadline = 0;
    home_loaded = false;
    home_id[0] = 0;
    pet_clear();
    avatar_mode = false;
    lv_obj_add_flag(avatar_area, LV_OBJ_FLAG_HIDDEN);
}
static void desk_refresh(lv_event_t *event);

static void avatar_open_for(const char *agent);

static void avatar_toggle(lv_event_t *event) {
    (void)event;
    if (!menu_available()) return;
    if (avatar_mode) {
#ifndef TAB5_PREVIEW
        if (tab5_audio_playing()) tab5_audio_play_stop();
#endif
        pet_clear();
        avatar_mode = false;
        usage_request(NULL);
        lv_obj_add_flag(avatar_area, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(user_label, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(reply_label, "通常の会話です");
        lv_label_set_text(status_label, "通常の会話に切り替えました");
        return;
    }
    avatar_open_for(chosen_agent);
}

static void avatar_open_for(const char *agent) {
    snprintf(pending_id, sizeof(pending_id), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "avatar_open");
    if (*agent) cJSON_AddStringToObject(request, "agentId", agent);
    cJSON_AddBoolToObject(request, "pet", true);
    cJSON_AddBoolToObject(request, "pull", true);
    strcpy(opening_id, pending_id);
    opening_deadline = esp_timer_get_time() + 20000000;
    cJSON_AddStringToObject(request, "id", pending_id);
    busy = send_json(request);
    cJSON_Delete(request);
    lv_label_set_text(status_label, busy ? "アバターを取得中…" : "送信失敗");
    controls();
}

#include "agents.h"

#ifndef TAB5_PREVIEW
typedef struct { uint8_t *pcm; size_t length; char id[24]; bool network; } audio_transfer_t;

static void audio_transfer_task(void *arg) {
    audio_transfer_t *transfer = arg;
    char *hex = malloc(8193);
    bool sent = hex != NULL;
    static const char digits[] = "0123456789abcdef";
    for (size_t offset = 0, index = 0; sent && offset < transfer->length; ++index) {
        size_t length = transfer->length - offset;
        if (length > 4096) length = 4096;
        for (size_t i = 0; i < length; ++i) {
            uint8_t value = transfer->pcm[offset + i];
            hex[i * 2] = digits[value >> 4]; hex[i * 2 + 1] = digits[value & 15];
        }
        hex[length * 2] = 0;
        cJSON *chunk = cJSON_CreateObject();
        cJSON_AddStringToObject(chunk, "type", "audio_chunk");
        cJSON_AddStringToObject(chunk, "id", transfer->id);
        cJSON_AddNumberToObject(chunk, "index", index);
        cJSON_AddStringToObject(chunk, "data", hex);
        sent = send_json_transport(chunk, transfer->network);
        cJSON_Delete(chunk);
        offset += length;
    }
    cJSON *end = cJSON_CreateObject();
    cJSON_AddStringToObject(end, "type", sent ? "audio_commit" : "audio_abort");
    cJSON_AddStringToObject(end, "id", transfer->id);
    if (!send_json_transport(end, transfer->network)) sent = false;
    cJSON_Delete(end);
    if (!sent && bsp_display_lock(0)) {
        if (!strcmp(pending_id, transfer->id)) {
            busy = false; lv_label_set_text(status_label, "録音の送信に失敗しました"); controls();
        }
        bsp_display_unlock();
    }
    free(hex); free(transfer->pcm); free(transfer);
    vTaskDelete(NULL);
}

static void audio_done(uint8_t *pcm, size_t bytes) {
    if (!bsp_display_lock(0)) { free(pcm); return; }
    audio_recording = false;
    audio_stop_requested = false;
    lv_label_set_text(audio_button_label, "録音");
    lv_label_set_text(speak_button_label, "読み上げ");
    if (audio_cancelled && !strcmp(pending_id, audio_capture_id)) {
        free(pcm);
        busy = false;
        pending_id[0] = audio_capture_id[0] = 0;
        lv_label_set_text(status_label, "録音を取り消しました");
        controls();
        bsp_display_unlock();
        return;
    }
    if (!bytes || !connected || !busy || strcmp(pending_id, audio_capture_id)) {
        free(pcm);
        if (!bytes && !strcmp(pending_id, audio_capture_id)) {
            busy = false; lv_label_set_text(status_label, "録音できませんでした"); controls();
        }
        bsp_display_unlock(); return;
    }
    audio_pending = pcm;
    audio_pending_size = bytes;
    cJSON *begin = cJSON_CreateObject();
    cJSON_AddStringToObject(begin, "type", "audio_begin");
    cJSON_AddStringToObject(begin, "id", audio_capture_id);
    cJSON_AddNumberToObject(begin, "size", bytes);
    if (!send_json(begin)) {
        free(audio_pending); audio_pending = NULL; busy = false;
        lv_label_set_text(status_label, "録音の送信に失敗しました"); controls();
    } else {
        audio_deadline = esp_timer_get_time() + 10000000;
        lv_label_set_text(status_label, "録音を送信中…");
    }
    cJSON_Delete(begin);
    bsp_display_unlock();
}

static void play_when_idle(void);

static void audio_play_done(bool success) {
    if (bsp_display_lock(0)) {
        if (play_waiting) play_when_idle();
        if (narrating || tab5_audio_playing()) { bsp_display_unlock(); return; }
        lv_image_set_src(avatar_image, &avatar_descriptor);
        lv_label_set_text(speak_button_label, "読み上げ");
        if (avatar_mode)
            lv_label_set_text(status_label, success ? "読み上げを終了しました" : "読み上げに失敗しました");
        bsp_display_unlock();
    }
}

static void audio_play_ack(const char *id, int index, bool success) {
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "type", success ? "audio_play_ack" : "audio_play_error");
    cJSON_AddStringToObject(ack, "id", id);
    if (success) cJSON_AddNumberToObject(ack, "index", index);
    send_json(ack);
    cJSON_Delete(ack);
}

// The next segment can arrive during playback. Hold its final ACK until
// the speaker accepts it, limiting buffering to one segment ahead.
static void play_when_idle(void) {
    if (!play_waiting || tab5_audio_playing()) return;
    play_waiting = false;
    bool ok = play_pending && connected && busy && !narration_stopped &&
              tab5_audio_play(play_pending, play_used, audio_play_done);
    if (!ok) free(play_pending);
    play_pending = NULL;
    if (ok) {
        lv_label_set_text(speak_button_label, "再生を停止");
        lv_label_set_text(status_label, "読み上げ中…");
    }
    audio_play_ack(pending_id, play_index, ok);
}
#endif

static void end_narration(bool stop) {
    narrating = false;
#ifndef TAB5_PREVIEW
    play_waiting = false;
    free(play_pending); play_pending = NULL;
    if (stop) tab5_audio_play_stop();
    if (!stop && tab5_audio_playing()) return;
#else
    (void)stop;
#endif
    if (!strcmp(lv_label_get_text(speak_button_label), "再生を停止"))
        lv_label_set_text(speak_button_label, "読み上げ");
}

static void avatar_record(lv_event_t *event) {
    (void)event;
#ifdef TAB5_PREVIEW
    lv_label_set_text(status_label, "録音は実機で使用します");
#else
    if (audio_recording) {
        if (!audio_stop_requested) { audio_stop_requested = true; tab5_audio_stop(); lv_label_set_text(status_label, "録音を確定中…"); }
        return;
    }
    if (!avatar_mode || !menu_available()) return;
    if (ime_raw[0]) {
        lv_label_set_text(status_label, "文字の変換を確定してから録音してください");
        return;
    }
    if (*lv_textarea_get_text(input)) {
        lv_label_set_text(status_label, "録音前に下書きを送信または消去してください");
        return;
    }
    if (tab5_audio_playing()) { tab5_audio_play_stop(); return; }
    if (!avatar_mic_supported) { lv_label_set_text(status_label, "xangi-avatarでWhisperを選んでください"); return; }
    snprintf(pending_id, sizeof(pending_id), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    strcpy(audio_capture_id, pending_id);
    audio_deadline = 0;
    audio_cancelled = false;
    audio_recording = true;
    busy = true;
    if (!tab5_audio_start(audio_done)) {
        audio_recording = false; busy = false;
        lv_label_set_text(status_label, "録音を開始できません");
    } else {
        lv_label_set_text(audio_button_label, "終了");
        lv_label_set_text(speak_button_label, "取消");
        lv_label_set_text(status_label, "話し終わると自動送信");
    }
    controls();
#endif
}

static void avatar_speak(lv_event_t *event) {
    (void)event;
    if (narrating && busy) {
        narration_stopped = true;
        end_narration(true);
        cJSON *cancel = cJSON_CreateObject();
        cJSON_AddStringToObject(cancel, "type", "audio_cancel");
        cJSON_AddStringToObject(cancel, "id", pending_id);
        send_json(cancel);
        cJSON_Delete(cancel);
        lv_label_set_text(status_label, "読み上げを停止しました");
        return;
    }
#ifndef TAB5_PREVIEW
    if (audio_recording) {
        audio_cancelled = audio_stop_requested = true;
        tab5_audio_stop();
        return;
    }
    if (tab5_audio_playing()) { tab5_audio_play_stop(); return; }
#endif
    if (!avatar_mode || busy || !connected) return;
    if (!avatar_tts_supported) { lv_label_set_text(status_label, "xangi-avatarでサーバー音声を選んでください"); return; }
    if (!avatar_reply[0]) { lv_label_set_text(status_label, "読み上げる返事がありません"); return; }
    snprintf(pending_id, sizeof(pending_id), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "avatar_speak");
    cJSON_AddBoolToObject(request, "stream", true);
    narration_stopped = false;
    if (*active_agent) cJSON_AddStringToObject(request, "agentId", active_agent);
    cJSON_AddStringToObject(request, "id", pending_id);
    cJSON_AddStringToObject(request, "text", avatar_reply);
    busy = send_json(request);
    cJSON_Delete(request);
    lv_label_set_text(status_label, busy ? "音声を準備中…" : "送信失敗");
    controls();
}

static int hex_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

static bool decode_avatar_pixels(const cJSON *pixels, uint8_t *output, size_t size) {
    if (!cJSON_IsString(pixels) || strlen(pixels->valuestring) != size * 2) return false;
    for (size_t i = 0; i < size * 2; ++i) if (hex_value(pixels->valuestring[i]) < 0) return false;
    for (size_t i = 0; i < size; ++i)
        output[i] = (uint8_t)((hex_value(pixels->valuestring[i * 2]) << 4) | hex_value(pixels->valuestring[i * 2 + 1]));
    return true;
}

static void face_toggle(lv_event_t *event) {
    (void)event;
    if (face_requested) {
        face_requested = false;
        tab5_face_stop();
    } else if (avatar_mode && connected) {
        face_requested = tab5_face_start();
    }
}

static void face_animation(lv_timer_t *timer) {
    (void)timer;
    if (face_requested && (!avatar_mode || !connected)) {
        face_requested = false;
        tab5_face_stop();
    }
    tab5_face_status_t face = tab5_face_status();
    if (face.state == TAB5_FACE_ERROR) face_requested = false;
    lv_label_set_text(face_button_label, face_requested ? "追従 ON" : "追従 OFF");
    const char *label = "カメラ停止";
    if (face.state == TAB5_FACE_ERROR) label = "撮影エラー";
    else if (face.state == TAB5_FACE_STARTING) label = "カメラ準備中";
    else if (face.state == TAB5_FACE_STOPPING) label = "カメラ停止中";
    else if (face_requested) label = face.state == TAB5_FACE_FOUND ? (face.box_only ? "位置を追従中" : "顔を追従中") : "顔を探しています";
    desk_label(face_status_label, label);
    if (!face_requested) face.pose = (tab5_face_pose_t){0};
    /* Mirror horizontal motion to make the character respond like a mirror. */
    lv_obj_set_style_translate_x(avatar_image, (int)(-face.pose.x * 14), 0);
    lv_obj_set_style_translate_y(avatar_image, (int)(face.pose.y * 10), 0);
    lv_image_set_rotation(avatar_image, (int)(-face.pose.roll * 10));
    if (usage_open) desk_label(usage_camera, face_requested ? "カメラ ON" : "");
    desk_motion(face);
    desk_sync();
}

static void avatar_animation(lv_timer_t *timer) {
    (void)timer;
    int64_t now = esp_timer_get_time();
    if (agent_deadline && now > agent_deadline) agents_render(NULL);
    if (opening_deadline && now > opening_deadline) {
        opening_deadline = 0;
        if (busy && !strcmp(opening_id, pending_id)) {
            busy = false;
            pending_id[0] = 0;
            lv_label_set_text(status_label, "画像取得タイムアウト。再度開いてください");
            controls();
        }
    }
    if (home_deadline && now > home_deadline) {
        home_deadline = 0;
        desk_label(desk_brief, "ホーム取得タイムアウト。更新で再試行");
    }
    if (home_start && desk_visible() && connected && !busy) {
        home_start = false;
        desk_refresh(NULL);
        if (!avatar_mode && !lv_textarea_get_text(input)[0]) avatar_toggle(NULL);
    }
#ifndef TAB5_PREVIEW
    play_when_idle();
    if (audio_recording && !audio_stop_requested) {
        unsigned ms = tab5_recorded_ms();
        unsigned peak = tab5_mic_peak();
        unsigned bars = 0;
        while (peak >= 32 && bars < 10) { peak >>= 1; bars++; }
        lv_label_set_text_fmt(status_label, "自動送信 %u.%u秒 [%s%s]",
                              ms / 1000, (ms / 100) % 10, "||||||||||" + 10 - bars, ".........." + bars);
    }
    if (audio_deadline && now > audio_deadline) {
        audio_deadline = 0;
        if (busy && !strcmp(pending_id, audio_capture_id)) {
            free(audio_pending);
            audio_pending = NULL;
            pending_id[0] = 0;
            busy = false;
            lv_label_set_text(status_label, "録音送信・認識がタイムアウトしました");
            controls();
        }
    }
    int state = audio_recording ? 1 : tab5_audio_playing() ? 3 : busy ? 2 : 0;
    if (avatar_mode && pet_tick(state)) return;
    static bool opened;
    if (avatar_mode && tab5_audio_playing()) {
        opened = !opened;
        lv_image_set_src(avatar_image, opened ? &avatar_mouth_descriptor : &avatar_descriptor);
    } else opened = false;
#endif
}

static void show_keyboard(bool show) {
    if (show) lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(keyboard_toggle_label, show ? "キーを隠す" : "キーを表示");
}

static void toggle_keyboard(lv_event_t *event) {
    (void)event;
    show_keyboard(lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
}

static void ime_clear(void) {
    ime_raw[0] = ime_id[0] = ime_reading[0] = 0;
    ime_count = 0; ime_choice = -1; ime_ready = false; ime_convert_pending = false;
    lv_label_set_text(ime_label, "");
    lv_obj_add_flag(ime_bar, LV_OBJ_FLAG_HIDDEN);
}

static void ime_show(void) {
    if (!japanese || !ime_raw[0]) { lv_obj_add_flag(ime_bar, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(ime_bar, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(ime_label, ime_ready ? ime_preview : ime_raw);
    for (int i = 0; i < 16; ++i) {
        if (ime_ready && i < ime_count) {
            lv_label_set_text(candidate_labels[i], ime_words[i]);
            lv_obj_remove_flag(candidate_buttons[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(candidate_buttons[i], lv_color_hex(i == ime_choice ? 0x245c51 : 0xe4ece9), 0);
            lv_obj_set_style_text_color(candidate_buttons[i], lv_color_hex(i == ime_choice ? 0xffffff : 0x242424), 0);
        } else lv_obj_add_flag(candidate_buttons[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (ime_ready && ime_count) lv_obj_remove_flag(candidate_row, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(candidate_row, LV_OBJ_FLAG_HIDDEN);
    if (ime_choice >= 0) lv_obj_scroll_to_view(candidate_buttons[ime_choice], LV_ANIM_OFF);
}

static void choose_candidate(lv_event_t *event) {
    if (busy || !connected || !ime_ready) return;
    int choice = (int)(intptr_t)lv_event_get_user_data(event);
    if (choice >= ime_count) return;
    ime_choice = choice;
    ime_commit();
}

static void ime_request(void) {
    ime_ready = false; ime_count = 0; ime_choice = -1; ime_convert_pending = false;
    if (!ime_raw[0]) { ime_clear(); return; }
    snprintf(ime_id, sizeof(ime_id), "%08lx-i%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "ime");
    cJSON_AddStringToObject(request, "id", ime_id);
    cJSON_AddStringToObject(request, "text", ime_raw);
    if (!send_json(request)) lv_label_set_text(status_label, "変換の通信に失敗。入力は保持しています");
    cJSON_Delete(request);
    ime_show();
}

static size_t utf8_length(const char *text) {
    size_t length = 0;
    for (; *text; ++text) if (((unsigned char)*text & 0xc0) != 0x80) ++length;
    return length;
}

static bool ime_commit(void) {
    if (!ime_raw[0]) return true;
    if (!ime_ready) { lv_label_set_text(status_label, "変換待ち。少し待ってEnterで確定してください"); return false; }
    const char *text = ime_choice >= 0 ? ime_words[ime_choice] : ime_reading;
    if (strlen(lv_textarea_get_text(input)) + strlen(text) > MAX_INPUT_BYTES ||
        utf8_length(lv_textarea_get_text(input)) + utf8_length(text) > 512) {
        lv_label_set_text(status_label, "入力欄がいっぱいです。先に送信してください"); return false;
    }
    lv_textarea_add_text(input, text);
    ime_clear();
    return true;
}

static void ime_next(lv_event_t *event) {
    (void)event;
    if (busy || !connected || !ime_raw[0]) return;
    if (!ime_ready) { ime_convert_pending = true; return; }
    if (ime_count) ime_choice = (ime_choice + 1) % ime_count;
    ime_show();
}

static void ime_mode(lv_event_t *event) {
    (void)event;
    if (busy || !connected || !ime_commit()) return;
    japanese = !japanese;
    lv_label_set_text(ime_mode_label, japanese ? "日本語" : "英数");
    ime_show();
}

static void edit_key(uint8_t modifier, uint8_t code, char ch) {
    if (busy || !connected || (modifier & 0xdd)) return;
    if (japanese) {
        if (code == 0x29 && ime_raw[0]) { ime_clear(); return; }
        if (code == 0x2a && ime_raw[0]) { ime_raw[strlen(ime_raw) - 1] = 0; ime_request(); return; }
        if (code == 0x28 && ime_raw[0]) { ime_commit(); return; }
        if (ch == ' ' && ime_raw[0]) { ime_next(NULL); return; }
        if (ch && ch != ' ') {
            if (ime_choice >= 0 && !ime_commit()) return;
            size_t len = strlen(ime_raw);
            if (len < sizeof(ime_raw) - 1) { ime_raw[len] = ch; ime_raw[len + 1] = 0; ime_request(); }
            else lv_label_set_text(status_label, "先にEnterで変換中の文字を確定してください");
            return;
        }
        if (ime_raw[0]) return; // Do not move the insertion point under an active composition.
    }
    if (ch) { char text[] = {ch, 0}; lv_textarea_add_text(input, text); return; }
    switch (code) {
        case 0x28:
            lv_obj_send_event(send_button, LV_EVENT_CLICKED, NULL);
            break;
        case 0x2a: lv_textarea_delete_char(input); break;
        case 0x4c: lv_textarea_delete_char_forward(input); break;
        case 0x50: lv_textarea_cursor_left(input); break;
        case 0x4f: lv_textarea_cursor_right(input); break;
        case 0x4a: lv_textarea_set_cursor_pos(input, 0); break;
        case 0x4d: lv_textarea_set_cursor_pos(input, LV_TEXTAREA_CURSOR_LAST); break;
    }
}

static void screen_key(lv_event_t *event) {
    uint32_t index = lv_buttonmatrix_get_selected_button(keyboard);
    if (index == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char *text = lv_buttonmatrix_get_button_text(keyboard, index);
    if (!text) return;
    if (!strcmp(text, LV_SYMBOL_KEYBOARD) || !strcmp(text, LV_SYMBOL_CLOSE)) { show_keyboard(false); return; }
    if (!strcmp(text, "abc") || !strcmp(text, "ABC") || !strcmp(text, "1#")) {
        lv_keyboard_def_event_cb(event); return;
    }
    if (!strcmp(text, LV_SYMBOL_OK) || !strcmp(text, LV_SYMBOL_NEW_LINE) || !strcmp(text, "Enter")) edit_key(0, 0x28, 0);
    else if (!strcmp(text, LV_SYMBOL_BACKSPACE)) edit_key(0, 0x2a, 0);
    else if (!strcmp(text, LV_SYMBOL_LEFT)) edit_key(0, 0x50, 0);
    else if (!strcmp(text, LV_SYMBOL_RIGHT)) edit_key(0, 0x4f, 0);
    else if (text[0] && !text[1]) edit_key(0, 0, text[0]);
}

static void physical_key(bool online, uint8_t modifier, uint8_t code) {
    if (!bsp_display_lock(1000)) return;
    if (physical_keyboard != online) show_keyboard(!online);
    physical_keyboard = online;
    if (code && !desk_visible()) { ++keyboard_events; edit_key(modifier, code, tab5_key_ascii(modifier, code)); }
    bsp_display_unlock();
}

static void receive_from(const char *line, bool network) {
    cJSON *message = cJSON_Parse(line);
    if (!message) return;
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(message, "type");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(message, "id");
    const cJSON *text = cJSON_GetObjectItemCaseSensitive(message, "text");
    if (!cJSON_IsString(kind)) { cJSON_Delete(message); return; }
    if (!bsp_display_lock(1000)) { cJSON_Delete(message); return; }
    last_seen = esp_timer_get_time();
    if (atomic_load(&current_network) != network) {
#ifndef TAB5_PREVIEW
        free(audio_pending); audio_pending = NULL;
        end_narration(true);
        if (audio_recording) tab5_audio_stop();
#endif
        reset_home_link();
        atomic_store(&current_network, network);
        connected = false;
        busy = false;
        pending_id[0] = '\0';
    }
    if (!strcmp(kind->valuestring, "desk")) {
        if (connected && cJSON_IsString(id) && !strcmp(id->valuestring, home_id) && cJSON_IsString(text)) {
            home_deadline = 0;
            home_loaded = true;
            desk_label(desk_brief, text->valuestring);
            if (!usage_open) lv_obj_scroll_to_y(lv_obj_get_parent(desk_brief), 0, LV_ANIM_OFF);
        }
    } else if (*agent_request && cJSON_IsString(id) && !strcmp(id->valuestring, agent_request) &&
               (!strcmp(kind->valuestring, "agents") || !strcmp(kind->valuestring, "error"))) {
        agents_render(cJSON_GetObjectItemCaseSensitive(message, "agents"));
    } else if (!strcmp(kind->valuestring, "pet_frame")) {
        pet_receive(message, id);
    } else if (!strcmp(kind->valuestring, "conversation")) {
        if (connected && usage_open && conversation_body && conversation_id[0] && cJSON_IsString(id)
            && !strcmp(id->valuestring, conversation_id) && cJSON_IsString(text)) {
            lv_label_set_text(conversation_body, text->valuestring);
            conversation_id[0] = 0;
        }
    } else if (!strcmp(kind->valuestring, "usage")) {
        if (usage_open && connected && cJSON_IsString(id) && !strcmp(id->valuestring, usage_id) &&
            cJSON_IsString(text) && strlen(text->valuestring) < sizeof(avatar_reply))
            usage_render(message, text->valuestring);
    } else if (!strcmp(kind->valuestring, "ime") && cJSON_IsString(id) && !strcmp(id->valuestring, ime_id)) {
        const cJSON *reading = cJSON_GetObjectItemCaseSensitive(message, "reading");
        const cJSON *preview = cJSON_GetObjectItemCaseSensitive(message, "kana");
        const cJSON *words = cJSON_GetObjectItemCaseSensitive(message, "candidates");
        if (cJSON_IsString(reading) && strlen(reading->valuestring) < sizeof(ime_reading) && cJSON_IsArray(words)) {
            strcpy(ime_reading, reading->valuestring);
            snprintf(ime_preview, sizeof(ime_preview), "%s",
                     cJSON_IsString(preview) ? preview->valuestring : reading->valuestring);
            ime_count = 0;
            const cJSON *word;
            cJSON_ArrayForEach(word, words) {
                if (ime_count == 16) break;
                if (cJSON_IsString(word) && strlen(word->valuestring) < sizeof(ime_words[0]))
                    strcpy(ime_words[ime_count++], word->valuestring);
            }
            ime_ready = true;
            ime_choice = ime_convert_pending && ime_count ? 0 : -1;
            ime_convert_pending = false;
            ime_show();
        }
    } else if (!strcmp(kind->valuestring, "ready")) {
        desk_time(message);
        last_seen = esp_timer_get_time();
        if (!connected) {
#ifndef TAB5_PREVIEW
            free(audio_pending); audio_pending = NULL;
            end_narration(true);
            if (audio_recording) tab5_audio_stop();
#endif
            connected = true;
            home_start = desk_visible() && cJSON_IsString(cJSON_GetObjectItemCaseSensitive(message, "clock"));
            usage_request(NULL);
            // A lost request is not silently retried. New session remains user controlled.
            busy = false;
            pending_id[0] = '\0';
            if (ime_raw[0]) ime_request();
            lv_label_set_text(status_label, network ? "Tailscale接続済み" : "USB接続済み");
        }
    } else if (!strcmp(kind->valuestring, "ping")) {
        cJSON *response = cJSON_CreateObject();
        cJSON_AddStringToObject(response, "type", "status");
        cJSON_AddBoolToObject(response, "connected", connected);
        cJSON_AddBoolToObject(response, "busy", busy);
        cJSON_AddBoolToObject(response, "keyboard_connected", physical_keyboard);
        cJSON_AddNumberToObject(response, "keyboard_events", keyboard_events);
        cJSON_AddNumberToObject(response, "width", lv_display_get_horizontal_resolution(NULL));
        cJSON_AddNumberToObject(response, "height", lv_display_get_vertical_resolution(NULL));
        tab5_face_status_t face = tab5_face_status();
        cJSON_AddBoolToObject(response, "home_loaded", home_loaded);
        cJSON_AddNumberToObject(response, "pet_step", pet.frame);
        cJSON_AddNumberToObject(response, "pet_frames", pet.received);
        cJSON_AddBoolToObject(response, "pet_loading", pet_progress_visible());
        cJSON_AddBoolToObject(response, "pet_ready", !strcmp(lv_label_get_text(status_label), "ペット接続済み"));
        cJSON_AddNumberToObject(response, "pet_state", pet.state);
        cJSON_AddNumberToObject(response, "face_stage", face.stage);
        cJSON_AddNumberToObject(response, "face_state", face.state);
        cJSON_AddNumberToObject(response, "face_frames", face.frames);
        cJSON_AddNumberToObject(response, "face_candidates", face.candidates);
        cJSON_AddNumberToObject(response, "face_rotation", face.rotation);
        cJSON_AddBoolToObject(response, "face_box_only", face.box_only);
        cJSON_AddNumberToObject(response, "face_detections", face.detections);
        cJSON_AddNumberToObject(response, "face_x", face.pose.x);
        cJSON_AddNumberToObject(response, "face_y", face.pose.y);
        cJSON_AddNumberToObject(response, "face_roll", face.pose.roll);
        cJSON_AddNumberToObject(response, "uptime_ms", esp_timer_get_time() / 1000);
        send_json(response);
        cJSON_Delete(response);
    } else if (cJSON_IsString(id) && !strcmp(id->valuestring, pending_id)) {
        if (!strcmp(kind->valuestring, "working")) {
#ifndef TAB5_PREVIEW
            if (audio_deadline && !strcmp(audio_capture_id, pending_id))
                lv_label_set_text(status_label, "音声を認識中…");
            else
#endif
                lv_label_set_text(status_label, "xangiが処理中…");
        } else if (!strcmp(kind->valuestring, "reply_part") && busy && avatar_mode && cJSON_IsString(text)) {
            desk_turn_id[0] = 0;
            lv_label_set_text_fmt(reply_label, "xangi:\n%s", text->valuestring);
            if (!narrating && !narration_stopped) lv_label_set_text(status_label, "返答中…");
        } else if (!strcmp(kind->valuestring, "speech_start") && busy && avatar_mode && !narration_stopped) {
            narrating = true;
            lv_label_set_text(speak_button_label, "再生を停止");
            lv_label_set_text(status_label, "音声を準備中…");
        } else if (!strcmp(kind->valuestring, "audio_play_begin")) {
#ifndef TAB5_PREVIEW
            const cJSON *size = cJSON_GetObjectItemCaseSensitive(message, "size");
            bool valid = busy && !narration_stopped && !play_waiting && cJSON_IsNumber(size) && size->valuedouble == size->valueint &&
                         size->valueint > 0 && size->valueint <= 320000 && !(size->valueint % 2);
            free(play_pending); play_pending = valid ? heap_caps_malloc(size->valueint, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
            play_expected = play_pending ? (size_t)size->valueint : 0;
            play_used = 0; play_index = 0;
            audio_play_ack(pending_id, -1, play_pending != NULL);
#endif
        } else if (!strcmp(kind->valuestring, "audio_play_chunk")) {
#ifndef TAB5_PREVIEW
            const cJSON *encoded = cJSON_GetObjectItemCaseSensitive(message, "data");
            const cJSON *index = cJSON_GetObjectItemCaseSensitive(message, "index");
            size_t chars = cJSON_IsString(encoded) ? strlen(encoded->valuestring) : 0;
            bool valid = !play_waiting && play_pending && cJSON_IsNumber(index) && index->valuedouble == index->valueint &&
                         index->valueint == play_index && chars && chars <= 8192 && !(chars % 2) &&
                         play_used + chars / 2 <= play_expected;
            for (size_t i = 0; valid && i < chars; ++i) valid = hex_value(encoded->valuestring[i]) >= 0;
            if (valid) {
                for (size_t i = 0; i < chars / 2; ++i)
                    play_pending[play_used + i] = (uint8_t)((hex_value(encoded->valuestring[i * 2]) << 4) | hex_value(encoded->valuestring[i * 2 + 1]));
                play_used += chars / 2;
                audio_play_ack(pending_id, play_index++, true);
            } else {
                free(play_pending); play_pending = NULL;
                audio_play_ack(pending_id, 0, false);
            }
#endif
        } else if (!strcmp(kind->valuestring, "audio_play_end")) {
#ifndef TAB5_PREVIEW
            const cJSON *index = cJSON_GetObjectItemCaseSensitive(message, "index");
            bool valid = play_pending && play_used == play_expected && cJSON_IsNumber(index) &&
                         index->valuedouble == index->valueint && index->valueint == play_index;
            if (valid && !play_waiting) {
                play_waiting = true;
                play_when_idle();
            } else {
                free(play_pending); play_pending = NULL;
                audio_play_ack(pending_id, 0, false);
            }
#endif
        } else if (!strcmp(kind->valuestring, "audio_speak_done")) {
            end_narration(false);
#ifndef TAB5_PREVIEW
            lv_label_set_text(status_label, tab5_audio_playing() ? "読み上げ中…" : "読み上げを終了しました");
#else
            lv_label_set_text(status_label, "読み上げを終了しました");
#endif
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(message, "speechError")))
                lv_label_set_text(status_label, "読み上げに失敗しました");
            else if (narration_stopped) lv_label_set_text(status_label, "読み上げを停止しました");
            busy = false;
        } else if (!strcmp(kind->valuestring, "audio_ready")) {
#ifndef TAB5_PREVIEW
            if (audio_pending) {
                audio_deadline = esp_timer_get_time() + 150000000;
                audio_transfer_t *transfer = malloc(sizeof(*transfer));
                if (transfer) {
                    transfer->pcm = audio_pending; transfer->length = audio_pending_size;
                    transfer->network = atomic_load(&current_network);
                    strcpy(transfer->id, pending_id);
                    audio_pending = NULL;
                    if (xTaskCreate(audio_transfer_task, "tab5_audio_send", 16384, transfer, 4, NULL) != pdPASS) {
                        free(transfer->pcm); free(transfer); transfer = NULL;
                    }
                }
                if (!transfer) {
                    free(audio_pending); audio_pending = NULL; busy = false;
                    cJSON *abort_message = cJSON_CreateObject();
                    cJSON_AddStringToObject(abort_message, "type", "audio_abort");
                    cJSON_AddStringToObject(abort_message, "id", pending_id);
                    send_json(abort_message); cJSON_Delete(abort_message);
                    lv_label_set_text(status_label, "録音を送信できません");
                }
            }
#endif
        } else if (!strcmp(kind->valuestring, "audio_transcript") && cJSON_IsString(text) &&
                   connected && busy && *audio_capture_id && !strcmp(audio_capture_id, pending_id)) {
            const char *words = text->valuestring;
            audio_capture_id[0] = 0;
#ifndef TAB5_PREVIEW
            audio_deadline = 0;
#endif
            busy = false;
            if (!words[strspn(words, " \t\r\n")]) {
                lv_label_set_text(status_label, "音声を認識できませんでした");
            } else if (!avatar_mode || *lv_textarea_get_text(input) || ime_raw[0]) {
                lv_label_set_text(status_label, "下書きまたは会話先を確認してください。未送信です");
            } else if (strlen(words) > MAX_INPUT_BYTES || utf8_length(words) > 512) {
                lv_label_set_text(status_label, "認識結果が長すぎるため未送信です");
            } else {
                lv_textarea_set_text(input, words);
                if (!strcmp(lv_textarea_get_text(input), words)) submit(NULL);
                else lv_label_set_text(status_label, "認識結果が入力欄に収まらず未送信です");
            }
        } else if (!strcmp(kind->valuestring, "avatar_ready")) {
            const cJSON *pixels = cJSON_GetObjectItemCaseSensitive(message, "pixels");
            const cJSON *name = cJSON_GetObjectItemCaseSensitive(message, "name");
            const cJSON *stt = cJSON_GetObjectItemCaseSensitive(message, "stt");
            const cJSON *tts = cJSON_GetObjectItemCaseSensitive(message, "tts");
            const cJSON *mouth_available = cJSON_GetObjectItemCaseSensitive(message, "mouthAvailable");
            bool valid = cJSON_IsString(name) && decode_avatar_pixels(pixels, avatar_pixels, sizeof(avatar_pixels));
            if (valid) {
                memcpy(avatar_mouth_pixels, avatar_pixels, sizeof(avatar_pixels));
                lv_image_cache_drop(&avatar_mouth_descriptor);
                lv_image_cache_drop(&avatar_descriptor);
                lv_image_set_src(avatar_image, &avatar_descriptor);
                lv_obj_invalidate(avatar_image);
                const char *agent = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "agentId"));
                snprintf(active_agent, sizeof(active_agent), "%s", agent ? agent : "");
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(message, "chosen")))
                    strcpy(chosen_agent, active_agent);
                lv_label_set_text(avatar_name, name->valuestring);
                lv_label_set_text(desk_name, name->valuestring);
                lv_obj_remove_flag(avatar_area, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(user_label, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(reply_label, "アバターとの会話です");
                avatar_mode = true;
                pet_prepare(cJSON_GetObjectItemCaseSensitive(message, "counts"), id->valuestring);
                usage_request(NULL);
                avatar_mic_supported = cJSON_IsString(stt) && !strcmp(stt->valuestring, "whisper");
                avatar_tts_supported = cJSON_IsString(tts) && (!strcmp(tts->valuestring, "piper") || !strcmp(tts->valuestring, "voicevox"));
                avatar_mouth_available = cJSON_IsTrue(mouth_available);
                avatar_reply[0] = '\0';
                if (cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(message, "counts"))) {
                    busy = false;
                    opening_deadline = 0;
                    if (pet.frames) {
                        // avatar_ready already carries the first idle image.
                        memcpy(pet.frames, avatar_pixels, sizeof(avatar_pixels));
                        pet.received = 1;
                        pet_progress();
                        pet_pull();
                    } else lv_label_set_text(status_label, "静止画で表示します");
                } else lv_label_set_text(status_label, "アバター画像を準備中…");
            } else { lv_label_set_text(status_label, "アバター画像の応答が不正です"); busy = false; }
        } else if (avatar_mode && !strcmp(kind->valuestring, "avatar_mouth")) {
            const cJSON *pixels = cJSON_GetObjectItemCaseSensitive(message, "pixels");
            if (decode_avatar_pixels(pixels, avatar_mouth_pixels, sizeof(avatar_mouth_pixels))) {
                lv_image_cache_drop(&avatar_mouth_descriptor);
                opening_deadline = 0;
                lv_label_set_text(status_label, avatar_mouth_available ? "アバターとの会話に切り替えました" : "口画像なし。閉じ口画像で表示します");
            } else lv_label_set_text(status_label, "口画像の応答が不正です");
            busy = false;
        } else if (!strcmp(kind->valuestring, "reply") && cJSON_IsString(text)) {
            if (avatar_mode) {
                avatar_reply[0] = '\0';
                if (strlen(text->valuestring) < sizeof(avatar_reply)) strcpy(avatar_reply, text->valuestring);
            }
            lv_label_set_text_fmt(reply_label, "xangi:\n%s", text->valuestring);
            lv_obj_scroll_to_y(lv_obj_get_parent(reply_label), 0, LV_ANIM_OFF);
            lv_label_set_text(status_label, "完了");
            lv_textarea_set_text(input, "");
            bool streamed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(message, "stream"));
            if (streamed) {
                end_narration(false);
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(message, "speechError")))
                    lv_label_set_text(status_label, "読み上げに失敗しました");
                else if (narration_stopped) lv_label_set_text(status_label, "読み上げを停止しました");
#ifndef TAB5_PREVIEW
                else if (tab5_audio_playing()) lv_label_set_text(status_label, "読み上げ中…");
#endif
            }
            bool read_reply = !streamed && busy && avatar_mode && avatar_tts_supported && avatar_reply[0];
            busy = false;
            if (read_reply) avatar_speak(NULL);
            usage_request(NULL);
        } else if (!strcmp(kind->valuestring, "error") && cJSON_IsString(text)) {
#ifndef TAB5_PREVIEW
            free(audio_pending); audio_pending = NULL;
#endif
            end_narration(true);
            lv_label_set_text(status_label, text->valuestring);
            busy = false; // Keep the input for manual correction/retry.
        } else if (!strcmp(kind->valuestring, "reset")) {
            ime_clear();
            if (avatar_mode) avatar_reply[0] = '\0';
            lv_label_set_text(user_label, "");
            lv_obj_add_flag(user_label, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(reply_label, "新しい会話です");
            usage_request(NULL);
            lv_label_set_text(status_label, "接続済み");
            lv_textarea_set_text(input, "");
            busy = false;
        }
    }
    controls();
    bsp_display_unlock();
    cJSON_Delete(message);
}

static void receive(const char *line) { receive_from(line, false); }

#ifndef TAB5_PREVIEW
static void receive_network(const char *line) { receive_from(line, true); }

static bool usb_network_setup(const char *line) {
    cJSON *message = cJSON_Parse(line);
    if (!message) return false;
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(message, "type");
    if (cJSON_IsString(kind) && !strcmp(kind->valuestring, "face_status")) {
        tab5_face_status_t face = tab5_face_status();
        char reply[256];
        int size = snprintf(reply, sizeof(reply),
            "{\"type\":\"face_status\",\"state\":%d,\"frames\":%lu,\"detections\":%lu,"
            "\"x\":%.3f,\"y\":%.3f,\"roll\":%.3f}\n",
            face.state, (unsigned long)face.frames, (unsigned long)face.detections,
            (double)face.pose.x, (double)face.pose.y, (double)face.pose.roll);
        if (size > 0 && size < sizeof(reply))
            usb_serial_jtag_write_bytes(reply, size, pdMS_TO_TICKS(1000));
        cJSON_Delete(message);
        return true;
    }
    if (cJSON_IsString(kind) && !strcmp(kind->valuestring, "network_status")) {
        char ip[16], reply[160];
        int stage = tab5_network_status(ip, sizeof(ip));
        snprintf(reply, sizeof(reply), "{\"type\":\"network_status\",\"stage\":%d,\"ip\":\"%s\",\"connected\":%s}\n",
                 stage, ip, tab5_network_online() ? "true" : "false");
        usb_serial_jtag_write_bytes(reply, strlen(reply), pdMS_TO_TICKS(1000));
        cJSON_Delete(message);
        return true;
    }
    if (!cJSON_IsString(kind) || strcmp(kind->valuestring, "network_setup")) {
        cJSON_Delete(message); return false;
    }
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(message, "ssid");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(message, "password");
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(message, "auth_key");
    const cJSON *server = cJSON_GetObjectItemCaseSensitive(message, "server_ip");
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(message, "port");
    bool valid = !strstr(line, "\\u0000") && cJSON_IsString(ssid) && cJSON_IsString(password) &&
        cJSON_IsString(key) && cJSON_IsString(server) && cJSON_IsNumber(port) &&
        port->valuedouble == port->valueint && port->valueint > 0 && port->valueint <= 65535;
    bool saved = valid && tab5_network_save(ssid->valuestring, password->valuestring,
                                           key->valuestring, server->valuestring, port->valueint);
    const char *reply = saved ? "{\"type\":\"network_setup\",\"saved\":true}\n" :
                                "{\"type\":\"network_setup\",\"saved\":false}\n";
    usb_serial_jtag_write_bytes(reply, strlen(reply), pdMS_TO_TICKS(1000));
    cJSON_Delete(message);
    return true;
}
#endif

#ifndef TAB5_PREVIEW
static void transport_task(void *unused) {
    char *line = malloc(MAX_FRAME + 1);
    if (!line) { vTaskDelete(NULL); return; }
    size_t used = 0;
    bool dropping = false;
    uint8_t chunk[512];
    while (true) {
        int n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; ++i) {
            if (chunk[i] == '\n') {
                if (!dropping) {
                    line[used] = '\0';
                    if (!usb_network_setup(line) && !tab5_network_online()) receive(line);
                }
                used = 0; dropping = false;
            } else if (!dropping) {
                if (used == MAX_FRAME) { used = 0; dropping = true; }
                else line[used++] = (char)chunk[i];
            }
        }
        if (bsp_display_lock(100)) {
            if (connected && esp_timer_get_time() - last_seen > 8000000) {
                connected = false;
                reset_home_link();
                close_detail();
                lv_obj_clean(usage_chart);
                desk_label(usage_label, "接続待ち");
                free(audio_pending); audio_pending = NULL;
                end_narration(true);
                if (audio_recording) tab5_audio_stop();
                lv_label_set_text(status_label, "接続切断。送信内容は自動再送しません");
                controls();
            }
            bsp_display_unlock();
        }
    }
}
#endif

static lv_obj_t *button(lv_obj_t *parent, const char *label, int width, void *data) {
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_set_size(obj, width, 56);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x245c51), 0);
    lv_obj_t *text = lv_label_create(obj);
    lv_label_set_text(text, label);
    lv_obj_center(text);
    lv_obj_add_event_cb(obj, submit, LV_EVENT_CLICKED, data);
    return obj;
}

static void desk_switch(lv_event_t *event) {
    (void)event;
    if (desk_visible()) {
        lv_obj_add_flag(desk, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (busy || ime_raw[0]) {
        lv_label_set_text(status_label, "操作・変換を終了してからホームに戻ってください");
        return;
    }
    lv_obj_remove_flag(desk, LV_OBJ_FLAG_HIDDEN);
    usage_request(NULL);
    desk_sync();
}

static void desk_refresh(lv_event_t *event) {
    (void)event;
    if (usage_open && event) {
        usage_remaining = !usage_remaining;
        lv_obj_clean(usage_chart);
        desk_label(usage_label, connected ? "利用量を取得中…" : "接続待ち");
        monitor_header();
        desk_label(usage_mode_label, usage_remaining ? "使用量へ" : "残量へ");
        usage_request(NULL);
        return;
    }
    if (!connected || !desk_available || home_deadline) return;
    snprintf(home_id, sizeof(home_id), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "desk");
    cJSON_AddBoolToObject(request, "independent", true);
    cJSON_AddStringToObject(request, "id", home_id);
    bool sent = send_json(request);
    cJSON_Delete(request);
    home_loaded = false;
    if (sent) home_deadline = esp_timer_get_time() + 95000000;
    desk_label(desk_brief, sent ? "天気・予定・タスクを更新中…" : "更新に失敗しました");
}

static void desk_record(lv_event_t *event) {
    if (lv_textarea_get_text(input)[0] && !busy)
        lv_label_set_text(status_label, "送信するか、チャットで下書きを編集してください");
    else if (!avatar_mode) avatar_toggle(event);
    else avatar_record(event);
}

static void desk_toggle_camera(lv_event_t *event) {
    if (!avatar_mode) lv_label_set_text(status_label, "先にアバターを開いてください");
    else face_toggle(event);
}

static lv_obj_t *desk_line(lv_obj_t *parent, int x, int y, int w, const char *value, unsigned color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, w);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, value);
    return label;
}

static lv_obj_t *desk_panel(lv_obj_t *parent, int x, int y, int w, int h, unsigned color) {
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_style_bg_color(panel, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_radius(panel, 22, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    return panel;
}

static lv_obj_t *desk_action(int x, int y, int w, const char *title, unsigned color, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(desk);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, 62);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_radius(btn, 18, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, title);
    lv_obj_center(label);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    return btn;
}

static lv_obj_t *volume_label, *volume_down, *volume_up, *volume_toggle;
static unsigned volume_level;
static bool volume_muted;

// Store the last audible level and mute flag in one atomic preference.
#ifdef TAB5_PREVIEW
static uint8_t preview_volume = 35;
static unsigned preview_output;
static void tab5_set_volume(unsigned level) { preview_output = level; }
static uint8_t volume_load(void) { return preview_volume; }
static bool volume_save(uint8_t value) { preview_volume = value; return true; }
#else
static uint8_t volume_load(void) {
    nvs_handle_t prefs;
    uint8_t value = 35;
    if (nvs_open("tab5_audio", NVS_READONLY, &prefs) == ESP_OK) {
        if (nvs_get_u8(prefs, "volume", &value) != ESP_OK) value = 35;
        nvs_close(prefs);
    }
    return value;
}

static bool volume_save(uint8_t value) {
    nvs_handle_t prefs;
    if (nvs_open("tab5_audio", NVS_READWRITE, &prefs) != ESP_OK) return false;
    bool ok = nvs_set_u8(prefs, "volume", value) == ESP_OK && nvs_commit(prefs) == ESP_OK;
    nvs_close(prefs);
    return ok;
}
#endif

static void volume_apply(void) {
    unsigned level = volume_muted ? 0 : volume_level;
    tab5_set_volume(level);
    lv_label_set_text_fmt(volume_label, "音量 %u", level);
    desk_label(lv_obj_get_child(volume_toggle, 0), volume_muted ? "解除" : "消音");
    lv_obj_set_style_bg_color(volume_toggle, lv_color_hex(volume_muted ? 0xa94827 : 0x123b40), 0);
}

static void volume_restore(void) {
    uint8_t saved = volume_load();
    volume_level = saved & 0x7f;
    if (!volume_level || volume_level > 100 || volume_level % 5) volume_level = 35;
    volume_muted = (saved & 0x80) != 0;
    volume_apply();
}

static void volume_change(lv_event_t *event) {
    lv_obj_t *button = lv_event_get_target(event);
    if (button == volume_toggle) volume_muted = !volume_muted;
    else if (button == volume_down) {
        if (volume_muted) return;
        if (volume_level == 5) volume_muted = true;
        else volume_level -= 5;
    } else {
        if (volume_muted) { volume_muted = false; volume_level = 5; }
        else if (volume_level < 100) volume_level += 5;
        else return;
    }
    volume_apply();
    if (!volume_save(volume_level | (volume_muted ? 0x80 : 0)))
        lv_label_set_text(status_label, "音量を保存できませんでした");
}

static void create_desk(void) {
    const unsigned ink = 0x123b40, teal = 0x11675d, light = 0xf8f6ee;
    desk = desk_panel(lv_layer_top(), 0, 0, 1280, 720, 0xe7eee9);
    lv_obj_set_style_radius(desk, 0, 0);
    lv_obj_set_style_text_font(desk, &font_jp, 0);
    lv_obj_remove_flag(desk, LV_OBJ_FLAG_SCROLLABLE);
    desk_line(desk, 36, 36, 205, "xangi   /   Tab5", teal);
    desk_state = monitor_line(desk, 226, 34, 405, "", ink);
    lv_obj_t *mic = desk_action(648, 18, 184, "", 0x11675d, desk_record);
    desk_talk = lv_obj_get_child(mic, 0);
    lv_obj_align(desk_talk, LV_ALIGN_CENTER, 18, 0);
    lv_obj_set_style_pad_all(mic, 0, 0);
    // Draw a microphone independently of the installed font's symbol coverage.
    for (int i = 0; i < 4; ++i) {
        static const int parts[][4] = {{24, 12, 14, 24}, {18, 24, 26, 18}, {29, 41, 4, 8}, {22, 48, 18, 3}};
        const int *r = parts[i];
        lv_obj_t *part = desk_panel(mic, r[0], r[1], r[2], r[3], 0xffffff);
        lv_obj_remove_flag(part, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        if (i == 1) {
            lv_obj_set_style_bg_opa(part, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_color(part, lv_color_white(), 0);
            lv_obj_set_style_border_width(part, 3, 0);
            lv_obj_set_style_border_side(part, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_RIGHT, 0);
        }
    }
    desk_action(848, 18, 206, "相手を変更", teal, agents_open);
    desk_action(1070, 18, 178, "チャット", ink, desk_switch);

    lv_obj_t *today = desk_panel(desk, 32, 98, 456, 590, ink);
    desk_clock = desk_line(today, 24, 22, 220, "--:--", 0xffffff);
    lv_obj_set_style_text_font(desk_clock, &lv_font_montserrat_48, 0);
    desk_date = desk_line(today, 25, 90, 260, "OFFLINE", 0xb2e9d3);
    desk_action(356, 130, 112, "更新", teal, desk_refresh);
    desk_action(220, 130, 124, "利用量", teal, usage_toggle);
    lv_obj_t *list = desk_panel(today, 12, 136, 432, 442, light);
    desk_brief = desk_line(list, 18, 18, 396, "", ink);
    lv_label_set_long_mode(desk_brief, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(desk_brief, 8, 0);

    monitor_timer = lv_timer_create(usage_request, 30000, NULL);

    lv_obj_t *stage = desk_panel(desk, 510, 98, 738, 304, 0xc1dfd4);
    lv_obj_remove_flag(stage, LV_OBJ_FLAG_SCROLLABLE);
    desk_name = monitor_line(stage, 26, 25, 210, "xangi", ink);
    desk_camera = desk_line(stage, 26, 67, 210, "", teal);
    camera_pixels = calloc(160 * 90, sizeof(uint16_t));
    if (camera_pixels) {
        camera_image.data = (const uint8_t *)camera_pixels;
        camera_view = lv_image_create(stage);
        lv_obj_set_pos(camera_view, 26, 124);
        lv_obj_add_flag(camera_view, LV_OBJ_FLAG_HIDDEN);
        lv_image_set_src(camera_view, &camera_image);
    }
    desk_idle = desk_panel(stage, 266, 78, 206, 148, ink);
    desk_panel(desk_idle, 46, 42, 20, 38, light);
    desk_panel(desk_idle, 140, 42, 20, 38, light);
    desk_panel(desk_idle, 82, 104, 42, 9, 0xfccb63);
    desk_face = lv_image_create(stage);
    lv_image_set_src(desk_face, &avatar_descriptor);
    lv_image_set_scale(desk_face, 640);
    lv_obj_center(desk_face);
    desk_action(1040, 122, 184, "追従 ON/OFF", ink, desk_toggle_camera);
    desk_read = desk_action(1040, 198, 184, "再生を停止", 0xa94827, avatar_speak);
    volume_label = monitor_line(desk, 1040, 284, 106, "", ink);
    volume_toggle = desk_action(1148, 272, 76, "消音", ink, volume_change);
    lv_obj_set_height(volume_toggle, 52);
    volume_down = desk_action(1040, 334, 86, "-", teal, volume_change);
    volume_up = desk_action(1138, 334, 86, "+", teal, volume_change);
    lv_obj_set_style_text_font(volume_down, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_font(volume_up, &lv_font_montserrat_48, 0);
    lv_obj_set_style_pad_all(volume_down, 0, 0);
    lv_obj_set_style_pad_all(volume_up, 0, 0);
    lv_obj_set_style_pad_all(volume_toggle, 0, 0);
    volume_restore();
    lv_obj_t *bubble = desk_panel(desk, 510, 420, 738, 268, 0xffffff);
    desk_text = desk_line(bubble, 24, 18, 690, "", ink);
    lv_label_set_long_mode(desk_text, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(desk, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(desk, usage_swipe, LV_EVENT_GESTURE, NULL);
    usage_page = desk_panel(desk, 0, 0, 1280, 720, 0xe7eee9);
    lv_obj_remove_flag(usage_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(usage_page, 0, 0);
    lv_obj_add_flag(usage_page, LV_OBJ_FLAG_HIDDEN);
    usage_title = monitor_line(usage_page, 36, 30, 460, "xangi   /   使用量", ink);
    activity_button = desk_action(512, 16, 172, "セッション", teal, monitor_tab);
    lv_obj_set_parent(activity_button, usage_page);
    settings_button = desk_action(696, 16, 172, "表示設定", teal, monitor_tab);
    lv_obj_set_parent(settings_button, usage_page);
    usage_label = monitor_line(usage_page, 36, 94, 990, "", teal);
    usage_camera = monitor_line(usage_page, 1088, 94, 162, "", 0xa94827);
    usage_chart = desk_panel(usage_page, 32, 142, 1224, 558, 0xe7eee9);
    lv_obj_set_style_radius(usage_chart, 0, 0);
    lv_obj_t *mode = desk_action(880, 16, 168, "残量へ", teal, desk_refresh);
    lv_obj_set_parent(mode, usage_page);
    usage_mode_label = lv_obj_get_child(mode, 0);
    lv_obj_t *back = desk_action(1064, 16, 184, "ホーム", ink, usage_toggle);
    lv_obj_set_parent(back, usage_page);
    agent_page = desk_panel(desk, 0, 0, 1280, 720, 0xe7eee9);
    lv_obj_remove_flag(agent_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(agent_page, LV_OBJ_FLAG_HIDDEN);
    monitor_line(agent_page, 32, 30, 600, "エージェントを選択", ink);
    agent_hint = monitor_line(agent_page, 32, 90, 1180, "", teal);
    agent_list = desk_panel(agent_page, 32, 140, 1216, 560, 0xe7eee9);
    lv_obj_set_style_radius(agent_list, 0, 0);
    lv_obj_t *cancel = desk_action(1064, 16, 184, "戻る", ink, agents_close);
    lv_obj_set_parent(cancel, agent_page);
    desk_sync();
}

static void create_ui(void) {
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0xf6f5f4), 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(0x242424), 0);
    lv_obj_set_style_text_font(screen, &font_jp, 0);
    lv_obj_set_style_pad_all(screen, 18, 0);
    lv_obj_set_style_pad_row(screen, 10, 0);
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *header = lv_obj_create(screen);
    lv_obj_set_size(header, LV_PCT(100), 60);
    lv_obj_set_style_pad_all(header, 0, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "ホーム");
    lv_obj_add_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(title, 8);
    lv_obj_add_event_cb(title, desk_switch, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_pad_column(header, 6, 0);
    lv_obj_set_style_pad_all(title, 12, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x11675d), 0);
    lv_obj_t *heading = lv_label_create(header);
    lv_label_set_text(heading, "  /   チャット");
    lv_obj_set_flex_grow(heading, 1);
    lv_obj_t *avatar_button = lv_button_create(header);
    lv_obj_set_size(avatar_button, 130, 56);
    lv_obj_set_style_bg_color(avatar_button, lv_color_hex(0x245c51), 0);
    lv_obj_t *avatar_text = lv_label_create(avatar_button);
    lv_label_set_text(avatar_text, "アバター");
    lv_obj_center(avatar_text);
    lv_obj_add_event_cb(avatar_button, avatar_toggle, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mode_button = lv_button_create(header);
    lv_obj_set_size(mode_button, 90, 56);
    lv_obj_set_style_bg_color(mode_button, lv_color_hex(0x245c51), 0);
    ime_mode_label = lv_label_create(mode_button);
    lv_label_set_text(ime_mode_label, "日本語");
    lv_obj_center(ime_mode_label);
    lv_obj_add_event_cb(mode_button, ime_mode, LV_EVENT_CLICKED, NULL);
    keyboard_toggle = lv_button_create(header);
    lv_obj_set_size(keyboard_toggle, 160, 56);
    lv_obj_set_style_bg_color(keyboard_toggle, lv_color_hex(0x245c51), 0);
    keyboard_toggle_label = lv_label_create(keyboard_toggle);
    lv_label_set_text(keyboard_toggle_label, "キーを隠す");
    lv_obj_center(keyboard_toggle_label);
    lv_obj_add_event_cb(keyboard_toggle, toggle_keyboard, LV_EVENT_CLICKED, NULL);
    new_button = button(header, "新規", 90, (void *)1);

    status_label = lv_label_create(screen);
    lv_obj_set_width(status_label, LV_PCT(100));
    lv_label_set_text(status_label, "USBブリッジの接続待ち");
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_WRAP);

    avatar_area = lv_obj_create(screen);
    lv_obj_set_size(avatar_area, LV_PCT(100), 140);
    lv_obj_set_style_pad_all(avatar_area, 0, 0);
    lv_obj_set_style_border_width(avatar_area, 0, 0);
    lv_obj_set_flex_flow(avatar_area, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(avatar_area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *motion = lv_obj_create(avatar_area);
    lv_obj_set_size(motion, 140, 136);
    lv_obj_set_style_pad_all(motion, 0, 0);
    lv_obj_set_style_border_width(motion, 0, 0);
    lv_obj_remove_flag(motion, LV_OBJ_FLAG_SCROLLABLE);
    avatar_image = lv_image_create(motion);
    lv_image_set_src(avatar_image, &avatar_descriptor);
    lv_obj_center(avatar_image);
    lv_image_set_pivot(avatar_image, 48, 48);
    avatar_name = lv_label_create(avatar_area);
    lv_obj_set_width(avatar_name, 140);
    lv_label_set_long_mode(avatar_name, LV_LABEL_LONG_DOT);
    lv_label_set_text(avatar_name, "");
    lv_obj_t *audio_button = lv_button_create(avatar_area);
    lv_obj_set_size(audio_button, 130, 56);
    lv_obj_set_style_bg_color(audio_button, lv_color_hex(0x245c51), 0);
    audio_button_label = lv_label_create(audio_button);
    lv_label_set_text(audio_button_label, "録音");
    lv_obj_center(audio_button_label);
    lv_obj_add_event_cb(audio_button, avatar_record, LV_EVENT_CLICKED, NULL);
    lv_obj_t *speak_button = lv_button_create(avatar_area);
    lv_obj_set_size(speak_button, 150, 56);
    lv_obj_set_style_bg_color(speak_button, lv_color_hex(0x245c51), 0);
    speak_button_label = lv_label_create(speak_button);
    lv_label_set_text(speak_button_label, "読み上げ");
    lv_obj_center(speak_button_label);
    lv_obj_add_event_cb(speak_button, avatar_speak, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(avatar_area, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(avatar_animation, 250, NULL);
    lv_obj_t *face_button = lv_button_create(avatar_area);
    lv_obj_set_size(face_button, 140, 56);
    face_button_label = lv_label_create(face_button);
    lv_label_set_text(face_button_label, "追従 OFF");
    lv_obj_center(face_button_label);
    lv_obj_add_event_cb(face_button, face_toggle, LV_EVENT_CLICKED, NULL);
    face_status_label = lv_label_create(avatar_area);
    lv_label_set_text(face_status_label, "カメラ停止");
    lv_timer_create(face_animation, 80, NULL);

    reply_area = lv_obj_create(screen);
    lv_obj_set_width(reply_area, LV_PCT(100));
    lv_obj_set_flex_grow(reply_area, 1);
    lv_obj_set_flex_flow(reply_area, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(reply_area, 14, 0);
    user_label = lv_label_create(reply_area);
    lv_obj_set_width(user_label, LV_PCT(100));
    lv_label_set_long_mode(user_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(user_label, lv_color_hex(0x245c51), 0);
    lv_label_set_text(user_label, "");
    lv_obj_add_flag(user_label, LV_OBJ_FLAG_HIDDEN);
    reply_label = lv_label_create(reply_area);
    lv_obj_set_width(reply_label, LV_PCT(100));
    lv_label_set_text(reply_label, "ここにxangiの返事が表示されます。\n日本語・英数字で会話できます。");
    lv_label_set_long_mode(reply_label, LV_LABEL_LONG_WRAP);


    lv_obj_t *row = lv_obj_create(screen);
    input_row = row;
    lv_obj_set_size(row, LV_PCT(100), 108);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    input = lv_textarea_create(row);
    lv_textarea_set_one_line(input, false);
    lv_textarea_set_max_length(input, 512);
    lv_textarea_set_placeholder_text(input, "Message");
    // Physical input does not focus the textarea through an LVGL input group.
    // Keep a blinking caret visible even before the user touches the input field.
    lv_obj_set_style_border_side(input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_border_width(input, 3, LV_PART_CURSOR);
    lv_obj_set_style_border_color(input, lv_color_hex(0x245c51), LV_PART_CURSOR);
    lv_obj_set_style_border_opa(input, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(input, LV_OPA_TRANSP, LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(input, 500, LV_PART_CURSOR);
    lv_obj_set_style_border_opa(input, LV_OPA_TRANSP, LV_PART_CURSOR | LV_STATE_DISABLED);
    lv_obj_set_height(input, 100);
    lv_obj_set_flex_grow(input, 1);
    send_button = button(row, "送信", 140, NULL);

    ime_bar = lv_obj_create(screen);
    lv_obj_set_size(ime_bar, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(ime_bar, 4, 0);
    lv_obj_set_style_pad_row(ime_bar, 4, 0);
    lv_obj_set_style_border_width(ime_bar, 0, 0);
    lv_obj_set_flex_flow(ime_bar, LV_FLEX_FLOW_COLUMN);
    ime_label = lv_label_create(ime_bar);
    lv_obj_set_width(ime_label, LV_PCT(100));
    lv_label_set_long_mode(ime_label, LV_LABEL_LONG_DOT);
    candidate_row = lv_obj_create(ime_bar);
    lv_obj_set_size(candidate_row, LV_PCT(100), 56);
    lv_obj_set_style_pad_all(candidate_row, 2, 0);
    lv_obj_set_style_border_width(candidate_row, 0, 0);
    lv_obj_set_flex_flow(candidate_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_scroll_dir(candidate_row, LV_DIR_HOR);
    for (int i = 0; i < 16; ++i) {
        candidate_buttons[i] = lv_button_create(candidate_row);
        lv_obj_set_size(candidate_buttons[i], LV_SIZE_CONTENT, 48);
        candidate_labels[i] = lv_label_create(candidate_buttons[i]);
        lv_label_set_text(candidate_labels[i], "");
        lv_obj_center(candidate_labels[i]);
        lv_obj_add_event_cb(candidate_buttons[i], choose_candidate, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_flag(candidate_buttons[i], LV_OBJ_FLAG_HIDDEN);
    }
    ime_clear();

    keyboard = lv_keyboard_create(screen);
    lv_obj_set_size(keyboard, LV_PCT(100), 220);
    lv_keyboard_set_textarea(keyboard, input);
    lv_obj_set_style_text_font(keyboard, &lv_font_montserrat_24, LV_PART_ITEMS);
    lv_obj_remove_event_cb(keyboard, lv_keyboard_def_event_cb);
    lv_obj_add_event_cb(keyboard, screen_key, LV_EVENT_VALUE_CHANGED, NULL);
    create_desk();
    controls();
}

#ifndef TAB5_PREVIEW
static void prepare_panel(void) {
    // BSP 1.3.1 probes the touch before releasing LCD reset. ST712x needs
    // the combined LCD/touch reset released to answer that I2C probe.
    // GT911 samples INT during reset: high selects BSP's expected 0x14.
    ESP_ERROR_CHECK(bsp_feature_enable(BSP_FEATURE_LCD, false));
    ESP_ERROR_CHECK(bsp_feature_enable(BSP_FEATURE_TOUCH, false));
    const gpio_config_t irq = {
        .pin_bit_mask = 1ULL << BSP_LCD_TOUCH_INT,
        .mode = GPIO_MODE_OUTPUT,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&irq));
    ESP_ERROR_CHECK(gpio_set_level(BSP_LCD_TOUCH_INT, 1));
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_ERROR_CHECK(bsp_feature_enable(BSP_FEATURE_LCD, true));
    ESP_ERROR_CHECK(bsp_feature_enable(BSP_FEATURE_TOUCH, true));
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(gpio_set_direction(BSP_LCD_TOUCH_INT, GPIO_MODE_INPUT));
}

void app_main(void) {
    boot_id = esp_random();
    transport_write_lock = xSemaphoreCreateMutex();
    if (!transport_write_lock) abort();
    usb_serial_jtag_driver_config_t config = {.tx_buffer_size = 4096, .rx_buffer_size = 8192};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&config));
    // Both the home controls and networking use NVS. Never erase it on failure.
    bool prefs_ready = nvs_flash_init() == ESP_OK;
    prepare_panel();
    lv_display_t *display = bsp_display_start();
    if (!display) abort();
    bsp_display_backlight_on();
    bsp_display_lock(0);
    bsp_display_rotate(display, LV_DISPLAY_ROTATION_90);
    create_ui();
    bsp_display_unlock();
    tab5_keyboard_start(physical_key);
    if (prefs_ready) tab5_network_start(receive_network);
    if (xTaskCreate(transport_task, "tab5_usb", 8192, NULL, 4, NULL) != pdPASS) abort();
}
#endif
