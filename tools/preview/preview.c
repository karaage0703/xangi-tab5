#include <assert.h>
#include "../../firmware/main/speech_end.h"
#define TAB5_PREVIEW
#include "../../firmware/main/main.c"

/* Camera backend stub: preview verifies UI independently of ESP hardware. */
static tab5_face_status_t preview_face;
bool tab5_face_start(void) { preview_face.state = TAB5_FACE_SEARCHING; return true; }
void tab5_face_stop(void) { preview_face = (tab5_face_status_t){0}; }
tab5_face_status_t tab5_face_status(void) { return preview_face; }

static uint8_t pixels[1280 * 720 * 4];
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *data) {
    int width = area->x2 - area->x1 + 1;
    for (int y = area->y1; y <= area->y2; ++y) {
        memcpy(pixels + (y * 1280 + area->x1) * 4, data, width * 4);
        data += width * 4;
    }
    lv_display_flush_ready(display);
}

static void save_frame(const char *path) {
    FILE *file = fopen(path, "wb");
    assert(file);
    fprintf(file, "P6\n1280 720\n255\n");
    for (size_t i = 0; i < sizeof(pixels); i += 4) {
        fputc(pixels[i + 2], file); fputc(pixels[i + 1], file); fputc(pixels[i], file);
    }
    assert(fclose(file) == 0);
}

static lv_indev_data_t contact;
static void read_contact(lv_indev_t *dev, lv_indev_data_t *data) {
    (void)dev;
    *data = contact;
}
static void swipe(int x, int y, int dx, int dy) {
    lv_obj_update_layout(desk);
    lv_indev_t *dev = lv_indev_create();
    lv_indev_set_type(dev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(dev, read_contact);
    contact.state = LV_INDEV_STATE_PRESSED;
    for (int i = 0; i < 9; ++i) {
        contact.point = (lv_point_t){x + i * dx, y + i * dy};
        lv_indev_read(dev);
    }
    contact.state = LV_INDEV_STATE_RELEASED;
    lv_indev_read(dev);
    lv_indev_delete(dev);
}

int main(int argc, char **argv) {
    assert(argc == 2 || argc == 3);
    lv_init();
    lv_display_t *display = lv_display_create(1280, 720);
    static uint8_t buffer[1280 * 64 * 4];
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, buffer, NULL, sizeof(buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    create_ui();
    assert(preview_output == 35);
    lv_obj_send_event(volume_up, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 40);
    lv_obj_send_event(volume_toggle, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 0);
    volume_level = 35;
    volume_muted = false;
    volume_restore();
    assert(volume_muted && preview_output == 0 && volume_level == 40);
    lv_obj_send_event(volume_toggle, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 40);
    for (int i = 0; i < 22; ++i) lv_obj_send_event(volume_up, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 100);
    lv_obj_update_layout(desk);
    assert(lv_obj_get_x(volume_label) + lv_obj_get_width(volume_label) <= lv_obj_get_x(volume_toggle));
    for (int i = 0; i < 22; ++i) lv_obj_send_event(volume_down, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 0);
    for (int i = 0; i < 7; ++i) lv_obj_send_event(volume_up, LV_EVENT_CLICKED, NULL);
    assert(preview_output == 35);
    // A single 4096-byte PCM block expands to over 8 KiB of JSON.
    char payload[8193];
    memset(payload, 'a', sizeof(payload) - 1);
    payload[sizeof(payload) - 1] = 0;
    cJSON *block = cJSON_CreateObject();
    cJSON_AddStringToObject(block, "type", "audio_chunk");
    cJSON_AddStringToObject(block, "data", payload);
    assert(send_json(block));
    cJSON_Delete(block);
    assert(captured_len > 8192 && captured[captured_len - 1] == '\n');
    block = cJSON_Parse(captured);
    assert(block && !strcmp(cJSON_GetObjectItem(block, "data")->valuestring, payload));
    cJSON_Delete(block);
    captured_len = 0;
    captured[0] = 0;
    assert(lv_obj_has_state(send_button, LV_STATE_DISABLED));
    face_toggle(NULL);
    avatar_toggle(NULL);
    face_animation(NULL);
    assert(!face_requested && preview_face.state == TAB5_FACE_OFF);
    assert(!avatar_mode && strstr(lv_label_get_text(status_label), "ブリッジ"));
    receive("{\"type\":\"ping\"}");
    assert(strstr(captured, "\"type\":\"status\"") && strstr(captured, "\"width\":1280"));
    captured_len = 0;
    captured[0] = 0;
    receive("{\"type\":\"ready\"}");
    assert(desk_visible() && !face_requested);
    desk_refresh(NULL);
    assert(!busy && !desk_available);
    if (getenv("TAB5_IDLE_PREVIEW")) {
        desk_sync();
        lv_refr_now(display);
        save_frame(getenv("TAB5_IDLE_PREVIEW"));
    }
    receive("{\"type\":\"ready\",\"clock\":\"11:56\",\"date\":\"2026/12/26\"}");
    assert(!strcmp(lv_label_get_text(desk_clock), "11:56"));
    desk_refresh(NULL);
    assert(!busy && home_deadline && strstr(captured, "\"desk\""));
    char brief[512];
    snprintf(brief, sizeof(brief), "{\"type\":\"desk\",\"id\":\"%s\",\"text\":\"12/26  天気  /  Open-Meteo\\n晴れ  最高 12度  最低 5度\\n\\n今日の予定\\n13:00  打ち合わせ\\n16:30  Tab5の動作確認\\n\\n今日のタスク\\n締切 原稿を提出\\n・資料を整理\"}", home_id);
    receive(brief);
    assert(!busy && strstr(lv_label_get_text(desk_brief), "晴れ"));
    assert(strstr(lv_label_get_text(desk_brief), "今日のタスク"));
    desk_switch(NULL);
    assert(!desk_visible());
    assert(!lv_obj_has_state(send_button, LV_STATE_DISABLED));
    lv_textarea_set_text(input, "Tell me about Tab5");
    lv_obj_send_event(send_button, LV_EVENT_CLICKED, NULL);
    assert(busy && strstr(captured, "Tell me about Tab5"));
    assert(strstr(lv_label_get_text(user_label), "Tell me about Tab5"));
    assert(!lv_obj_has_flag(user_label, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_state(send_button, LV_STATE_DISABLED));
    receive("{\"type\":\"reply\",\"id\":\"stale\",\"text\":\"wrong\"}");
    assert(busy);
    char response[2048];
    snprintf(response, sizeof(response),
             "{\"type\":\"reply\",\"id\":\"%s\",\"text\":\"Tab5は、机に置けるxangiの会話端末です。\\n\\n画面のキーボードで入力して、送信してください。\\n日本語の返事を読みながら、会話を続けられます。\"}", pending_id);
    receive(response);
    assert(!busy && !strcmp(lv_textarea_get_text(input), ""));
    assert(strstr(lv_label_get_text(reply_label), "日本語"));
    assert(strstr(lv_label_get_text(user_label), "Tell me about Tab5"));
    lv_obj_update_layout(lv_screen_active());
    assert(lv_obj_get_height(lv_obj_get_parent(reply_label)) >= 180);
    assert(lv_obj_get_y(input) + lv_obj_get_height(input) <= 720);
    lv_refr_now(display);
    save_frame(argv[1]);
    lv_obj_send_event(new_button, LV_EVENT_CLICKED, NULL);
    snprintf(response, sizeof(response), "{\"type\":\"reset\",\"id\":\"%s\"}", pending_id);
    receive(response);
    assert(lv_obj_has_flag(user_label, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_label_get_text(user_label), ""));
    lv_textarea_set_text(input, "draft");
    avatar_toggle(NULL);
    assert(busy && strstr(captured, "avatar_open"));
    char *pixels = malloc(sizeof(avatar_pixels) * 2 + 1);
    assert(pixels);
    // Synthetic 96px robot for the desktop UI fixture.
    for (int i = 0; i < 96 * 96; ++i) {
        int x = i % 96 - 48, y = i / 96 - 48;
        const char *color = "fae7";
        if (abs(x) < 36 && abs(y) < 27) color = "a027";
        if (abs(x) < 30 && abs(y) < 19) color = "e318";
        if (abs(abs(x) - 13) < 4 && abs(y + 2) < 7) color = "ffff";
        if (abs(x) < 6 && y > 8 && y < 12) color = "ffff";
        if (abs(x) < 3 && y < -26 && y > -38) color = "e318";
        if (x*x + (y+38)*(y+38) < 24) color = "80fd";
        memcpy(pixels + i * 4, color, 4);
    }
    pixels[sizeof(avatar_pixels) * 2] = 0;
    cJSON *avatar_response = cJSON_CreateObject();
    cJSON_AddStringToObject(avatar_response, "type", "avatar_ready");
    cJSON_AddStringToObject(avatar_response, "id", pending_id);
    cJSON_AddStringToObject(avatar_response, "name", "xangi");
    cJSON_AddStringToObject(avatar_response, "pixels", pixels);
    char *avatar_line = cJSON_PrintUnformatted(avatar_response);
    assert(avatar_line);
    receive(avatar_line);
    free(avatar_line);
    cJSON_ReplaceItemInObject(avatar_response, "type", cJSON_CreateString("avatar_mouth"));
    avatar_line = cJSON_PrintUnformatted(avatar_response);
    assert(avatar_line);
    receive(avatar_line);
    free(avatar_line); free(pixels);
    assert(!busy && avatar_mode && !lv_obj_has_flag(avatar_area, LV_OBJ_FLAG_HIDDEN));
    desk_switch(NULL);
    assert(desk_visible());
    swipe(320, 520, 0, -16);
    assert(!usage_open);
    swipe(900, 270, -18, 0);
    assert(!lv_obj_has_flag(usage_page, LV_OBJ_FLAG_HIDDEN));
    assert(usage_open && activity_open && strstr(captured, "\"activity\":true"));
    captured_len = 0;
    captured[0] = 0;
    swipe(850, 224, -18, 0);
    assert(!activity_open && !strstr(captured, "\"activity\""));
    receive("{\"type\":\"usage\",\"id\":\"stale\",\"text\":\"wrong\"}");
    assert(!strstr(lv_label_get_text(usage_label), "wrong"));
    snprintf(response, sizeof(response), "{\"type\":\"usage\",\"id\":\"%s\",\"text\":\"Tab5  /  アバター\\n合計 1,200 トークン\\n入力 1,000 / 出力 200\\n\\nサービス別の利用枠\\nCodex  5h\\n使用 25%%  残り 75%%\\nリセットまで 3時間2分\"}", usage_id);
    receive(response);
    assert(strstr(lv_label_get_text(lv_obj_get_child(usage_chart, 0)), "1,200"));
    snprintf(response, sizeof(response), "{\"type\":\"usage\",\"id\":\"%s\",\"text\":\"Tab5  /  アバター\",\"tokens\":[1000,200],\"bars\":[{\"label\":\"Codex  5h\",\"used\":25,\"detail\":\"12/26 14:30 リセット\",\"pace\":40},{\"label\":\"Claude  7d\",\"used\":91,\"detail\":\"12/28 17:00 リセット\"}]}", usage_id);
    receive(response);
    assert(lv_obj_get_child_count(usage_chart) == 2);
    assert(lv_obj_get_width(usage_page) == 1280 && lv_obj_get_height(usage_page) == 720);
    assert(strstr(lv_label_get_text(usage_label), "1200"));
    assert(lv_bar_get_value(lv_obj_get_child(lv_obj_get_child(usage_chart, 0), 2)) == 25);
    {
        cJSON *demo = cJSON_Parse(response);
        cJSON *rows = cJSON_GetObjectItemCaseSensitive(demo, "bars");
        const char *labels[] = {"Gemini  24h", "Codex  7d", "Claude  5h", "Copilot  月間", "Gemini Pro  24h", "Codex Pro  7d", "Claude Pro  7d", "Copilot Pro  月間", "追加 A", "追加 B"};
        for (int i = 0; i < 10; ++i) {
            cJSON *item = cJSON_Duplicate(cJSON_GetArrayItem(rows, 0), true);
            cJSON_SetValuestring(cJSON_GetObjectItemCaseSensitive(item, "label"),
                labels[i]);
            cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(item, "used"), ((i * 23 + 36) % 101));
            cJSON_AddItemToArray(rows, item);
        }
        usage_render(demo, "");
        lv_refr_now(display);
        if (getenv("TAB5_USAGE_PREVIEW")) save_frame(getenv("TAB5_USAGE_PREVIEW"));
        swipe(220, 480, 0, -20);
        assert(usage_open && lv_obj_get_scroll_y(usage_chart) > 0);
        cJSON_Delete(demo);
    }
    lv_obj_send_event(lv_obj_get_parent(usage_mode_label), LV_EVENT_CLICKED, NULL);
    assert(usage_remaining && strstr(lv_label_get_text(usage_title), "残量"));
    cJSON *remaining = cJSON_Parse(response);
    cJSON_SetValuestring(cJSON_GetObjectItemCaseSensitive(remaining, "id"), usage_id);
    usage_render(remaining, "");

    assert(lv_bar_get_value(lv_obj_get_child(lv_obj_get_child(usage_chart, 0), 2)) == 75);
    assert(strstr(lv_label_get_text(lv_obj_get_child(lv_obj_get_child(usage_chart, 0), 5)), "目安残 60%"));
    cJSON *prefs = cJSON_GetObjectItem(remaining, "bars");
    cJSON_AddStringToObject(cJSON_GetArrayItem(prefs, 0), "key", "0123456789abcd");
    cJSON_AddStringToObject(cJSON_GetArrayItem(prefs, 1), "key", "1123456789abcd");
    for (int i = 0; i < 2; ++i) {
        lv_obj_send_event(settings_button, LV_EVENT_CLICKED, NULL);
        usage_render(remaining, "");
        assert(settings_open && lv_obj_get_child_count(usage_chart) == 2);
        lv_obj_t *option = lv_obj_get_child(usage_chart, 0);
        assert(lv_obj_has_flag(option, LV_OBJ_FLAG_CLICKABLE));
        lv_obj_send_event(option, LV_EVENT_CLICKED, NULL);
        assert(is_hidden("0123456789abcd") == (i == 0));
        lv_obj_send_event(settings_button, LV_EVENT_CLICKED, NULL);
        usage_render(remaining, "");
        assert(!settings_open && lv_obj_get_child_count(usage_chart) == i+1);
    }
    cJSON_Delete(remaining);
    swipe(120, 232, 18, 0);
    assert(activity_open);
    cJSON *work = cJSON_Parse("{\"activity\":[{\"title\":\"Tab5のセッション一覧の表示崩れを修正して長いタイトルも確認できるようにする\",\"state\":\"実行中\",\"detail\":\"bolt  /  セッションの表示確認と詳細画面のテストを実行しています\"},{\"title\":\"予定を整理\",\"state\":\"入力待ち\",\"detail\":\"Discord\"},{\"title\":\"一覧を確認\",\"state\":\"入力待ち\",\"detail\":\"Discord\"}]}");
    cJSON_AddStringToObject(cJSON_GetArrayItem(cJSON_GetObjectItem(work, "activity"), 0),
                            "steps", "[完了] 長いタイトルの表示を確認\n[現在] タップで詳細画面を開くテスト\n[予定] 実機の確認");
    cJSON_AddStringToObject(cJSON_GetArrayItem(cJSON_GetObjectItem(work, "activity"), 0),
                            "ref", "abcdef012345abcdef012345");
    cJSON *page = cJSON_AddNumberToObject(work, "page", 0);
    cJSON_AddNumberToObject(work, "pages", 2);
    usage_render(work, "実行中  1件     作業中  19件（実行中を含む）    1/2 ページ");
    captured_len = 0;
    captured[0] = 0;
    swipe(230, 194, 0, -16);
    assert(!session_detail && session_page == 1 && strstr(captured, "\"page\":1"));
    cJSON_SetNumberValue(page, 1);
    usage_render(work, "2/2");
    swipe(230, 194, 0, -16);
    assert(session_page == 1 && !session_detail);
    swipe(230, 174, 0, 16);
    assert(session_page == 0 && !session_detail && strstr(captured, "\"page\":0"));
    cJSON_SetNumberValue(page, 0);
    usage_render(work, "実行中  1件     作業中  19件（実行中を含む）    1/2 ページ");
    assert(activity_open && lv_obj_get_child_count(usage_chart) == 3);
    lv_refr_now(display);
    if (getenv("TAB5_WORK_PREVIEW")) save_frame(getenv("TAB5_WORK_PREVIEW"));
    lv_obj_t *first = lv_obj_get_child(usage_chart, 0);
    lv_obj_t *title = lv_obj_get_child(first, 1);
    lv_obj_t *detail = lv_obj_get_child(first, 2);
    assert(lv_obj_get_y(title) + lv_obj_get_height(title) <= lv_obj_get_y(detail));
    assert(lv_obj_get_y(detail) + lv_obj_get_height(detail) <= lv_obj_get_height(first));
    swipe(240, 168, 0, 0);
    assert(session_detail);
    lv_refr_now(display);
    assert(strstr(lv_label_get_text(lv_obj_get_child(session_detail, 0)), "確認できるようにする"));
    if (getenv("TAB5_DETAIL_PREVIEW")) save_frame(getenv("TAB5_DETAIL_PREVIEW"));
    swipe(752, 42, 0, 0);
    assert(conversation_body && strstr(captured, "abcdef012345abcdef012345"));
    receive("{\"type\":\"conversation\",\"id\":\"stale\",\"text\":\"wrong\"}");
    assert(!strstr(lv_label_get_text(conversation_body), "wrong"));
    snprintf(response, sizeof(response), "{\"type\":\"conversation\",\"id\":\"%s\",\"text\":\"【xangi】\\n表示を確認しました。\\n\\n【ユーザー】\\n画面を確認して\"}", conversation_id);
    receive(response);
    assert(strstr(lv_label_get_text(conversation_body), "画面を確認して"));
    lv_refr_now(display);
    if (getenv("TAB5_DIALOG_PREVIEW")) save_frame(getenv("TAB5_DIALOG_PREVIEW"));
    swipe(180, 220, 20, 0);
    assert(!conversation_body && session_detail);
    receive(response);
    usage_render(work, "refresh");
    assert(session_detail);
    swipe(580, 46, 0, 0);
    assert(!session_detail && activity_open);
    swipe(90, 182, 0, 0);
    assert(session_detail);
    swipe(180, 220, 20, 0);
    assert(!session_detail && usage_open);
    swipe(460, 175, -18, 0);
    assert(!activity_open && !session_detail && usage_open);
    swipe(150, 210, 18, 0);
    assert(activity_open && !session_detail);
    cJSON_Delete(work);
    swipe(180, 220, 20, 0);
    assert(!usage_open && !lv_obj_has_flag(desk_brief, LV_OBJ_FLAG_HIDDEN));
    cJSON *counts = cJSON_Parse("[1,1,1,9]");
    pet_prepare(counts, "pet");
    cJSON_Delete(counts);
    assert(!pet.frames);
    counts = cJSON_Parse("[2,1,1,1]");
    pet_prepare(counts, "pet");
    cJSON_Delete(counts);
    assert(pet.frames);
    pet_progress();
    pet_pull();
    assert(strstr(captured, "pet_next"));
    char *packet = malloc(MAX_FRAME);
    assert(packet);
    for (int i = 0; i < 5; ++i) {
        int size = snprintf(packet, MAX_FRAME, "{\"type\":\"pet_frame\",\"id\":\"pet\",\"index\":%d,\"pixels\":\"", i);
        memset(packet + size, '0' + i, sizeof(avatar_pixels) * 2);
        strcpy(packet + size + sizeof(avatar_pixels) * 2, "\"}");
        receive(packet);
        receive(packet);
        assert(pet.received == i + 1);
        if (i == 1) {
            assert(strstr(lv_label_get_text(status_label), "2 / 5"));
            assert(pet_tick(0) && avatar_pixels[0] == 0);
            assert(pet_tick(3) && avatar_pixels[0] == 0x11 && pet.state == 0);
        }
    }
    free(packet);
    assert(!strcmp(lv_label_get_text(status_label), "ペット接続済み"));
    assert(pet_tick(0) && avatar_pixels[0] == 0);
    assert(pet_tick(0) && avatar_pixels[0] == 0x11);
    for (int state = 1; state <= 3; ++state)
        assert(pet_tick(state) && avatar_pixels[0] == (state + 1) * 17);
    counts = cJSON_Parse("[8,8,8,8]");
    pet_prepare(counts, "large");
    assert(pet.frames);
    memset(pet.frames, 42, sizeof(avatar_pixels));
    pet.received = 1;
    pet_progress();
    for (int i = 1; i < 32; ++i) {
        snprintf(response, sizeof(response), "{\"type\":\"pet_frame\",\"id\":\"large\",\"index\":%d,\"copy\":0}", i);
        busy = i == 21;
        receive(response);
        if (busy) {
            assert(!pet.deadline && pet.received == 22);
            assert(pet_tick(1) && !pet.deadline);
            busy = false;
            assert(pet_tick(0) && pet.deadline > 0);
        }
        assert(pet.received == i + 1 && pet_tick(0) && avatar_pixels[0] == 42);
    }
    assert(!strcmp(lv_label_get_text(status_label), "ペット接続済み"));
    pet_prepare(counts, "bad");
    pet_progress();
    receive("{\"type\":\"pet_frame\",\"id\":\"bad\",\"index\":0,\"copy\":0}");
    assert(!pet.frames && strstr(lv_label_get_text(status_label), "転送失敗"));
    pet_prepare(counts, "late");
    cJSON_Delete(counts);
    pet_progress();
    pet.deadline = -1;
    pet.retries = 2;
    assert(!pet_tick(0) && !pet.frames && !pet_progress_visible());
    desk_toggle_camera(NULL);
    for (int i = 0; i < 33; ++i) face_animation(NULL);
    assert(lv_obj_get_style_translate_y(desk_face, 0) == 100);
    assert(face_requested && preview_face.state == TAB5_FACE_SEARCHING);
    uint16_t test_pixels[4] = {1, 2, 3, 4};
    tab5_face_preview(test_pixels, 2, 2);
    assert(!lv_obj_has_flag(camera_view, LV_OBJ_FLAG_HIDDEN));
    assert(camera_pixels[0] == 1 && camera_pixels[160 * 90 - 1] == 4);
    preview_face.frames = 12;
    face_animation(NULL);
    assert(!strcmp(lv_label_get_text(desk_camera), "顔を探しています"));
    preview_face.state = TAB5_FACE_FOUND;
    for (int i = 0; i < 6; ++i) face_animation(NULL);
    assert(!lv_obj_get_style_translate_y(desk_face, 0));
    if (getenv("TAB5_DESK_PREVIEW")) {
        lv_label_set_text(status_label, "USB接続済み");
        lv_label_set_text(reply_label, "こんにちは。今日は13時から打ち合わせです。");
        lv_textarea_set_text(input, "");
        desk_sync();
        lv_refr_now(display);
        save_frame(getenv("TAB5_DESK_PREVIEW"));
        lv_textarea_set_text(input, "draft");
    }
    connected = false;
    face_animation(NULL);
    assert(lv_obj_has_flag(camera_view, LV_OBJ_FLAG_HIDDEN));
    assert(!camera_pixels[0] && !camera_pixels[160 * 90 - 1]);
    assert(!face_requested && preview_face.state == TAB5_FACE_OFF);
    connected = true;
    desk_switch(NULL);
    face_toggle(NULL);
    preview_face.state = TAB5_FACE_FOUND;
    preview_face.pose = (tab5_face_pose_t){1, -1, 20};
    face_animation(NULL);
    assert(lv_obj_get_style_translate_x(avatar_image, 0) == -14);
    assert(lv_obj_get_style_translate_y(avatar_image, 0) == -10);
    assert(lv_image_get_rotation(avatar_image) == 3400);
    face_toggle(NULL);
    face_animation(NULL);
    assert(!face_requested && preview_face.state == TAB5_FACE_OFF);
    assert(!strcmp(lv_label_get_text(face_status_label), "カメラ停止"));
    face_toggle(NULL);
    preview_face.state = TAB5_FACE_ERROR;
    face_animation(NULL);
    assert(!face_requested && !strcmp(lv_label_get_text(face_status_label), "撮影エラー"));
    const char *avatar_preview = getenv("TAB5_AVATAR_PREVIEW");
    if (avatar_preview) {
        lv_obj_update_layout(lv_screen_active());
        lv_refr_now(display);
        save_frame(avatar_preview);
    }
    // A saturated start followed by silence previously sent a 640 ms clip.
    speech_end_t startup = {0};
    for (int i = 0; i < 2; ++i) {
        assert(speech_startup_clip(&startup, 32767));
        assert(!speech_startup_clip(&startup, 1000));
        assert(!speech_end_block(&startup, 12000));
    }
    assert(!speech_startup_clip(&startup, 32768));
    for (int i = 0; i < 30; ++i) assert(!speech_end_block(&startup, 25));
    assert(!startup.started && startup.strongest == 25);
    for (int i = 0; i < 3; ++i) assert(!speech_end_block(&startup, 130));
    assert(startup.started);
    for (int i = 0; i < 13; ++i) assert(!speech_end_block(&startup, 20));
    assert(speech_end_block(&startup, 20));

    speech_end_t early = {0};
    for (int i = 1; i < 24; ++i)
        assert(!speech_end_block(&early, i <= 4 ? 1000 : 15));
    assert(speech_end_block(&early, 15));

    speech_end_t speech = {0};
    for (int i = 0; i < 16; ++i) assert(!speech_end_block(&speech, 5));
    assert(!speech_end_block(&speech, 800));
    assert(!speech_end_block(&speech, 600));
    for (int i = 0; i < 13; ++i) assert(!speech_end_block(&speech, 10));
    assert(!speech_end_block(&speech, 450));
    for (int i = 0; i < 13; ++i) assert(!speech_end_block(&speech, 10));
    assert(speech_end_block(&speech, 10));
    captured_len = 0;
    captured[0] = 0;
    strcpy(pending_id, "audio-test");
    strcpy(audio_capture_id, pending_id);
    busy = true;
    receive("{\"type\":\"audio_transcript\",\"id\":\"audio-test\",\"text\":\"こんにちは\"}");
    assert(!busy && !strcmp(lv_textarea_get_text(input), "draft") && !strstr(captured, "avatar_submit"));
    desk_switch(NULL);
    lv_textarea_set_text(input, "");
    swipe(680, 46, 0, 0);
    assert(strstr(lv_label_get_text(status_label), "録音は実機"));
    lv_label_set_text(audio_button_label, "終了");
    desk_sync();
    assert(!lv_obj_has_flag(desk_read, LV_OBJ_FLAG_HIDDEN));
    lv_label_set_text(audio_button_label, "録音");
    desk_sync();
    assert(lv_obj_has_flag(desk_read, LV_OBJ_FLAG_HIDDEN));
    strcpy(pending_id, "empty");
    strcpy(audio_capture_id, pending_id);
    busy = true;
    receive("{\"type\":\"audio_transcript\",\"id\":\"empty\",\"text\":\"  \"}");
    assert(!busy && !strstr(captured, "avatar_submit"));
    strcpy(pending_id, "desk-audio");
    strcpy(audio_capture_id, pending_id);
    busy = true;
    avatar_tts_supported = true;
    receive("{\"type\":\"audio_transcript\",\"id\":\"stale\",\"text\":\"old\"}");
    assert(busy && !strstr(captured, "avatar_submit"));
    const char *spoken = "{\"type\":\"audio_transcript\",\"id\":\"desk-audio\",\"text\":\"こんにちは\"}";
    receive(spoken);
    assert(busy && strstr(captured, "avatar_submit") && strstr(captured, "こんにちは"));
    desk_sync();
    assert(!strcmp(lv_label_get_text(desk_text), "あなた: こんにちは"));
    snprintf(response, sizeof(response), "{\"type\":\"working\",\"id\":\"%s\"}", pending_id);
    receive(response);
    desk_sync();
    assert(!strcmp(lv_label_get_text(desk_text), "あなた: こんにちは"));
    size_t after_voice = captured_len;
    receive(spoken);
    assert(captured_len == after_voice);
    assert(strstr(captured, "\"stream\""));
    snprintf(response, sizeof(response), "{\"type\":\"reply_part\",\"id\":\"%s\",\"text\":\"は\"}", pending_id);
    receive(response);
    desk_sync();
    assert(busy && !strcmp(lv_label_get_text(desk_text), "xangi:\nは"));
    snprintf(response, sizeof(response), "{\"type\":\"speech_start\",\"id\":\"%s\"}", pending_id);
    receive(response);
    assert(narrating);
    avatar_speak(NULL);
    assert(!narrating && strstr(captured, "audio_cancel"));
    receive(response);
    assert(!narrating);
    snprintf(response, sizeof(response), "{\"type\":\"reply\",\"id\":\"%s\",\"stream\":true,\"text\":\"はい\"}", pending_id);
    receive(response);
    desk_sync();
    assert(!busy && !strstr(captured, "avatar_speak"));
    assert(!strcmp(lv_label_get_text(desk_text), "xangi:\nはい"));
    strcpy(pending_id, "legacy");
    busy = true;
    snprintf(response, sizeof(response), "{\"type\":\"reply\",\"id\":\"%s\",\"text\":\"はい\"}", pending_id);
    receive(response);
    assert(busy && strstr(captured, "avatar_speak"));
    desk_sync();
    assert(!strcmp(lv_label_get_text(desk_text), "xangi:\nはい"));
    snprintf(response, sizeof(response), "{\"type\":\"error\",\"id\":\"%s\",\"text\":\"失敗\"}", pending_id);
    receive(response);
    assert(!busy && strstr(lv_label_get_text(reply_label), "はい"));
    desk_switch(NULL);
    assert(!desk_visible());
    captured_len = 0;
    captured[0] = 0;
    strcpy(pending_id, "typed-chat");
    busy = true;
    receive("{\"type\":\"reply\",\"id\":\"typed-chat\",\"text\":\"テストです\"}");
    assert(busy && strstr(captured, "avatar_speak"));
    snprintf(response, sizeof(response), "{\"type\":\"audio_speak_done\",\"id\":\"%s\"}", pending_id);
    receive(response);
    assert(!busy);
    face_toggle(NULL);
    avatar_toggle(NULL);
    face_animation(NULL);
    assert(!face_requested && preview_face.state == TAB5_FACE_OFF);
    assert(!avatar_mode && lv_obj_has_flag(avatar_area, LV_OBJ_FLAG_HIDDEN));
    lv_textarea_set_text(input, "");
    ime_mode(NULL); // English mode for existing HID editing checks
    for (uint32_t index = 0; lv_buttonmatrix_get_button_text(keyboard, index) != NULL; ++index) {
        if (!strcmp(lv_buttonmatrix_get_button_text(keyboard, index), LV_SYMBOL_KEYBOARD)) {
            lv_buttonmatrix_set_selected_button(keyboard, index);
            lv_obj_send_event(keyboard, LV_EVENT_VALUE_CHANGED, NULL);
            assert(lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
            show_keyboard(true);
            break;
        }
    }
    int32_t expanded_height;
    physical_key(true, 0, 0); // attach hides software keyboard
    assert(lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    lv_obj_update_layout(lv_screen_active());
    expanded_height = lv_obj_get_height(lv_obj_get_parent(reply_label));
    lv_obj_send_event(keyboard_toggle, LV_EVENT_CLICKED, NULL);
    assert(!lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    lv_obj_update_layout(lv_screen_active());
    assert(expanded_height > lv_obj_get_height(lv_obj_get_parent(reply_label)) + 200);
    physical_key(true, 0, 0x04); // a; user override survives key events
    assert(!lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    lv_obj_send_event(keyboard_toggle, LV_EVENT_CLICKED, NULL);
    assert(lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    physical_key(true, 0x02, 0x05); // B
    physical_key(true, 0, 0x50); // left
    physical_key(true, 0, 0x06); // insert c
    assert(!strcmp(lv_textarea_get_text(input), "acB"));
    physical_key(true, 0, 0x2a); // backspace
    assert(!strcmp(lv_textarea_get_text(input), "aB"));
    physical_key(true, 0, 0x4c); // forward delete
    assert(!strcmp(lv_textarea_get_text(input), "a"));
    physical_key(true, 0x01, 0x04); // Ctrl+A is not text
    physical_key(true, 0xff, 0xff); // empty sentinel
    physical_key(true, 0, 0); // key release
    assert(!strcmp(lv_textarea_get_text(input), "a"));
    physical_key(true, 0x20, 0x1e); // right shift+1
    assert(!strcmp(lv_textarea_get_text(input), "a!"));
    physical_key(true, 0, 0x28); // Enter sends
    assert(busy && strstr(lv_label_get_text(user_label), "a!"));
    physical_key(true, 0, 0x07); // disabled while waiting
    assert(!strcmp(lv_textarea_get_text(input), "a!"));
    busy = false; connected = false;
    physical_key(true, 0, 0x07); // disabled while disconnected
    assert(!strcmp(lv_textarea_get_text(input), "a!"));
    physical_key(false, 0, 0);
    assert(!physical_keyboard);
    assert(!lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    for (int code = 0; code < 256; ++code) {
        char plain = tab5_key_ascii(0, code), shifted = tab5_key_ascii(0x22, code);
        assert(!plain || (plain >= 32 && plain <= 126));
        assert(!shifted || (shifted >= 32 && shifted <= 126));
        assert(!tab5_key_ascii(0x11, code));
    }
    assert(tab5_key_ascii(0, 0x34) == '\'');
    assert(tab5_key_ascii(2, 0x34) == '"');
    assert(tab5_key_ascii(0, 0x31) == '\\');
    connected = true;
    ime_mode(NULL); // Japanese composition
    lv_textarea_set_text(input, "");
    edit_key(0, 0, 'n');
    edit_key(0, 0, 'i');
    assert(!strcmp(ime_raw, "ni") && !ime_ready);
    assert(!lv_obj_has_flag(ime_bar, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_textarea_get_text(input), ""));
    edit_key(0, 0x28, 0); // pending conversion never submits raw romaji
    assert(!busy && !strcmp(ime_raw, "ni"));
    receive("{\"type\":\"ime\",\"id\":\"stale\",\"reading\":\"古い\",\"candidates\":[]}");
    assert(!ime_ready);
    edit_key(0, 0, ' '); // conversion requested before the matching reply arrives
    assert(ime_convert_pending);
    snprintf(response, sizeof(response), "{\"type\":\"ime\",\"id\":\"%s\",\"reading\":\"に\",\"candidates\":[\"二\",\"に\"]}", ime_id);
    receive(response);
    assert(ime_ready && !ime_convert_pending);
    assert(ime_choice == 0);
    assert(!lv_obj_has_flag(candidate_buttons[0], LV_OBJ_FLAG_HIDDEN));
    edit_key(0, 0x28, 0); // first Enter only commits
    assert(!busy && !ime_raw[0] && !strcmp(lv_textarea_get_text(input), "二"));
    assert(lv_obj_has_flag(ime_bar, LV_OBJ_FLAG_HIDDEN));
    edit_key(0, 0x28, 0); // second Enter sends
    assert(busy && strstr(lv_label_get_text(user_label), "二"));
    busy = false;
    edit_key(0, 0, 'n');
    snprintf(response, sizeof(response), "{\"type\":\"ime\",\"id\":\"%s\",\"kana\":\"n\",\"reading\":\"ん\",\"candidates\":[\"ん\"]}", ime_id);
    receive(response);
    assert(!strcmp(lv_label_get_text(ime_label), "n"));
    edit_key(0, 0, 'n');
    snprintf(response, sizeof(response), "{\"type\":\"ime\",\"id\":\"%s\",\"kana\":\"ん\",\"reading\":\"ん\",\"candidates\":[\"ん\"]}", ime_id);
    receive(response);
    assert(!strcmp(lv_label_get_text(ime_label), "ん"));
    lv_obj_send_event(candidate_buttons[0], LV_EVENT_CLICKED, NULL);
    assert(!ime_raw[0] && lv_obj_has_flag(ime_bar, LV_OBJ_FLAG_HIDDEN));
    if (argc == 3) {
        busy = false; connected = true; controls();
        lv_label_set_text(status_label, "接続済み");
        lv_label_set_text(user_label, "あなた: こんにちは");
        lv_label_set_text(reply_label, "xangi: こんにちは。今日は何を話しましょう？");
        show_keyboard(false);
        lv_textarea_set_text(input, "日本語で");
        strcpy(ime_raw, "nyuuryoku");
        strcpy(ime_preview, "にゅうりょく");
        strcpy(ime_reading, "にゅうりょく");
        strcpy(ime_words[0], "入力");
        strcpy(ime_words[1], "にゅうりょく");
        strcpy(ime_words[2], "ニュウリョク");
        ime_ready = true; ime_count = 3; ime_choice = 0;
        ime_show();
        lv_obj_update_layout(lv_screen_active());
        assert(lv_obj_get_y(ime_bar) >= lv_obj_get_y(input) + lv_obj_get_height(input));
        lv_refr_now(display);
        save_frame(argv[2]);
    }
    // Test the home picker, failed switch and subsequent successful send.
    busy = false;
    connected = true;
    ime_clear();
    if (!desk_visible()) desk_switch(NULL);
    lv_textarea_set_text(input, "draft");
    swipe(936, 46, 0, 0);
    assert(lv_obj_has_flag(agent_page, LV_OBJ_FLAG_HIDDEN));
    lv_textarea_set_text(input, "");
    swipe(936, 46, 0, 0);
    assert(*agent_request && !lv_obj_has_flag(agent_page, LV_OBJ_FLAG_HIDDEN));
    swipe(130, 210, 18, 0);
    assert(!*agent_request && lv_obj_has_flag(agent_page, LV_OBJ_FLAG_HIDDEN));
    swipe(936, 46, 0, 0);
    strcpy(active_agent, "a");
    avatar_mode = true;
    snprintf(response, sizeof(response), "{\"type\":\"agents\",\"id\":\"%s\",\"agents\":["
             "{\"id\":\"a\",\"name\":\"ボルト\"},{\"id\":\"b\",\"name\":\"予定アシスタント\"},"
             "{\"id\":\"c\",\"name\":\"調べものをサポートするエージェント\"}]}", agent_request);
    receive(response);
    lv_refr_now(display);
    assert(lv_obj_get_child_count(agent_list) == 3);
    if (getenv("TAB5_AGENT_PREVIEW")) save_frame(getenv("TAB5_AGENT_PREVIEW"));
    captured_len = 0;
    captured[0] = 0;
    swipe(570, 169, 0, 0);
    assert(busy && strstr(captured, "\"agentId\":\"b\"") && strstr(captured, "avatar_open"));
    assert(lv_obj_has_flag(agent_page, LV_OBJ_FLAG_HIDDEN) && !strcmp(active_agent, "a"));
    snprintf(response, sizeof(response), "{\"type\":\"error\",\"id\":\"%s\",\"text\":\"失敗\"}", pending_id);
    receive(response);
    assert(!busy && !strcmp(active_agent, "a"));
    avatar_open_for("b");
    cJSON_ReplaceItemInObject(avatar_response, "type", cJSON_CreateString("avatar_ready"));
    cJSON_SetValuestring(cJSON_GetObjectItem(avatar_response, "id"), pending_id);
    cJSON_SetValuestring(cJSON_GetObjectItem(avatar_response, "name"), "予定アシスタント");
    cJSON_AddStringToObject(avatar_response, "agentId", "b");
    cJSON_AddBoolToObject(avatar_response, "chosen", true);
    avatar_line = cJSON_PrintUnformatted(avatar_response);
    receive(avatar_line);
    free(avatar_line);
    cJSON_SetValuestring(cJSON_GetObjectItem(avatar_response, "type"), "avatar_mouth");
    avatar_line = cJSON_PrintUnformatted(avatar_response);
    receive(avatar_line);
    free(avatar_line);
    cJSON_Delete(avatar_response);
    desk_sync();
    assert(!busy && !strcmp(active_agent, "b") && !strcmp(chosen_agent, "b"));
    assert(!strcmp(lv_label_get_text(desk_name), "予定アシスタント"));
    captured_len = 0;
    captured[0] = 0;
    lv_textarea_set_text(input, "preview");
    lv_obj_send_event(send_button, LV_EVENT_CLICKED, NULL);
    assert(strstr(captured, "\"avatar_submit\"") && strstr(captured, "\"agentId\":\"b\""));
    puts("UI state checks passed; rendered actual firmware UI to PPM");
    return 0;
}
