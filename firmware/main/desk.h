/* Home uses the same conversation, camera and audio state as the chat screen. */
static lv_obj_t *desk, *desk_clock, *desk_date, *desk_brief, *desk_face, *desk_name;
static char desk_turn_id[sizeof(pending_id)];
static lv_obj_t *desk_camera, *desk_state, *desk_text, *desk_talk, *desk_read;
static lv_obj_t *desk_idle;
static bool desk_available;
static bool desk_visible(void) { return desk && !lv_obj_has_flag(desk, LV_OBJ_FLAG_HIDDEN); }

static void desk_label(lv_obj_t *obj, const char *text) {
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static lv_obj_t *camera_view;
static uint16_t *camera_pixels;
static lv_image_dsc_t camera_image = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 160, .h = 90, .stride = 320},
    .data_size = 160 * 90 * 2,
};

void tab5_face_preview(const uint16_t *src, int width, int height) {
    if (!face_requested || !desk_visible() || !camera_view || !camera_pixels) return;
    for (int y = 0; y < 90; ++y) {
        const uint16_t *line = src + (y * height / 90) * width;
        for (int x = 0; x < 160; ++x) camera_pixels[y * 160 + x] = line[x * width / 160];
    }
    lv_image_cache_drop(&camera_image);
    lv_obj_remove_flag(camera_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(camera_view);
}

static void desk_motion(tab5_face_status_t face) {
    static int offset, missed;
    if (camera_view && (!face_requested || !desk_visible()) && !lv_obj_has_flag(camera_view, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(camera_view, LV_OBJ_FLAG_HIDDEN);
        memset(camera_pixels, 0, camera_image.data_size);
        lv_image_cache_drop(&camera_image);
    }
    if (!desk_visible()) return;
    if (!face_requested) offset = missed = 0;
    else if (face.state == TAB5_FACE_FOUND) {
        missed = 0;
        offset = offset > 20 ? offset - 20 : 0;
    } else if (missed < 20) ++missed;
    else if (offset < 100) offset += 10;
    lv_obj_set_style_translate_x(desk_face, (int)(-face.pose.x * 36), 0);
    lv_obj_set_style_translate_y(desk_face, offset + (int)(face.pose.y * 24), 0);
    lv_image_set_rotation(desk_face, (int)(-face.pose.roll * 10));
}

static void desk_sync(void) {
    if (!connected) {
        desk_label(desk_clock, "--:--");
        desk_label(desk_date, "OFFLINE");
        desk_label(desk_brief, "接続後に更新してください");
    }
    if (!desk_visible()) return;
    const char *draft = lv_textarea_get_text(input);
    desk_label(desk_state, lv_label_get_text(status_label));
    if (!avatar_mode) desk_label(desk_name, "xangi");
    desk_label(desk_camera, avatar_mode ? lv_label_get_text(face_status_label) : "カメラ停止");
    bool recording = !strcmp(lv_label_get_text(audio_button_label), "終了");
    desk_label(desk_talk, !avatar_mode ? "開く" : recording ? "終了" : "録音");
    lv_obj_set_style_bg_color(lv_obj_get_parent(desk_talk), lv_color_hex(recording ? 0xb43a25 : 0x11675d), 0);
    if (recording || !strcmp(lv_label_get_text(speak_button_label), "再生を停止")) {
        desk_label(lv_obj_get_child(desk_read, 0), recording ? "録音取消" : "再生を停止");
        lv_obj_remove_flag(desk_read, LV_OBJ_FLAG_HIDDEN);
    }
    else lv_obj_add_flag(desk_read, LV_OBJ_FLAG_HIDDEN);
    const char *body = avatar_mode ? lv_label_get_text(reply_label) :
                       "アバターを開いて、声で話しかけてください";
    if (avatar_mode && busy && *desk_turn_id && !strcmp(desk_turn_id, pending_id))
        body = lv_label_get_text(user_label);
    if (*draft && !busy) body = "下書きがあります。チャットで確認してください";
    if (strcmp(lv_label_get_text(desk_text), body)) {
        lv_label_set_text(desk_text, body);
        lv_obj_scroll_to_y(lv_obj_get_parent(desk_text), 0, LV_ANIM_OFF);
    }
    if (avatar_mode) {
        lv_obj_add_flag(desk_idle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(desk_face, LV_OBJ_FLAG_HIDDEN);
        const void *src = lv_image_get_src(avatar_image);
        if (src != lv_image_get_src(desk_face)) lv_image_set_src(desk_face, src);
    } else {
        lv_obj_add_flag(desk_face, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(desk_idle, LV_OBJ_FLAG_HIDDEN);
    }
}

static void desk_time(cJSON *message) {
    const cJSON *clock = cJSON_GetObjectItemCaseSensitive(message, "clock");
    const cJSON *date = cJSON_GetObjectItemCaseSensitive(message, "date");
    desk_available = cJSON_IsString(clock) && strlen(clock->valuestring) == 5 &&
                     cJSON_IsString(date) && strlen(date->valuestring) == 10;
    if (!desk_available) {
        desk_label(desk_clock, "--:--");
        desk_label(desk_date, "USB / Tailnet");
        desk_label(desk_brief, "ホームには新しいブリッジが必要です");
    } else {
        desk_label(desk_clock, clock->valuestring);
        if (strcmp(lv_label_get_text(desk_date), date->valuestring))
            desk_label(desk_brief, "更新で天気・予定・タスクを表示");
        desk_label(desk_date, date->valuestring);
    }
}
