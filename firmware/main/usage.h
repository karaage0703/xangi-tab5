/* Separate full-screen layer. Home content keeps its scroll position underneath. */
static lv_obj_t *usage_camera;
static lv_obj_t *usage_title, *usage_label, *usage_page, *usage_mode_label, *usage_chart;
static char usage_id[24];
static bool usage_open, usage_remaining;

static lv_obj_t *desk_line(lv_obj_t *, int, int, int, const char *, unsigned);
static lv_obj_t *desk_panel(lv_obj_t *, int, int, int, int, unsigned);

// DOT mode needs a bounded height to stop long text wrapping over the next line.
static lv_obj_t *monitor_line(lv_obj_t *parent, int x, int y, int w, const char *value, unsigned color) {
    lv_obj_t *line = desk_line(parent, x, y, w, value, color);
    lv_obj_set_height(line, 32);
    return line;
}

static lv_obj_t *activity_button, *settings_button;
static bool activity_open, settings_open;
static int session_page, session_pages = 1;
static lv_timer_t *monitor_timer;
static char usage_keys[24][15];
static void usage_request(lv_timer_t *timer);

#ifdef TAB5_PREVIEW
static char preview_hidden[15];
static bool is_hidden(const char *key) { return !strcmp(key, preview_hidden); }
static bool save_hidden(const char *key, bool hidden) {
    strcpy(preview_hidden, hidden ? key : "");
    return true;
}
#else
#include "nvs.h"
static bool is_hidden(const char *key) {
    nvs_handle_t prefs;
    uint8_t value = 0;
    if (nvs_open("quota_view", NVS_READONLY, &prefs) == ESP_OK) {
        nvs_get_u8(prefs, key, &value);
        nvs_close(prefs);
    }
    return value != 0;
}
static bool save_hidden(const char *key, bool hidden) {
    nvs_handle_t prefs;
    if (nvs_open("quota_view", NVS_READWRITE, &prefs) != ESP_OK) return false;
    bool ok = nvs_set_u8(prefs, key, hidden) == ESP_OK && nvs_commit(prefs) == ESP_OK;
    nvs_close(prefs);
    return ok;
}
#endif

static void visibility_style(lv_obj_t *card, bool hidden) {
    desk_label(lv_obj_get_child(card, 0), hidden ? "非表示" : "表示中");
    lv_obj_set_style_bg_color(card, lv_color_hex(hidden ? 0xcbd6d3 : 0xffffff), 0);
}

static void visibility_toggle(lv_event_t *event) {
    const char *key = lv_event_get_user_data(event);
    bool hidden = !is_hidden(key);
    if (save_hidden(key, hidden)) visibility_style(lv_event_get_target(event), hidden);
    else desk_label(usage_label, "設定を保存できません");
}

static void monitor_header(void) {
    if (activity_open) lv_obj_remove_flag(usage_chart, LV_OBJ_FLAG_SCROLLABLE);
    else lv_obj_add_flag(usage_chart, LV_OBJ_FLAG_SCROLLABLE);
    lv_timer_set_period(monitor_timer, activity_open ? 10000 : 30000);
    lv_timer_reset(monitor_timer);
    desk_label(usage_title, activity_open ? "xangi   /   セッション" : settings_open ? "xangi   /   表示設定" :
               usage_remaining ? "xangi   /   残量" : "xangi   /   使用量");
    desk_label(lv_obj_get_child(activity_button, 0), activity_open ? "利用量" : "セッション");
    desk_label(lv_obj_get_child(settings_button, 0), settings_open ? "完了" : "表示設定");
    lv_obj_t *mode = lv_obj_get_parent(usage_mode_label);
    if (activity_open) lv_obj_add_flag(settings_button, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(settings_button, LV_OBJ_FLAG_HIDDEN);
    if (activity_open || settings_open) lv_obj_add_flag(mode, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(mode, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *session_detail, *conversation_body;
static char conversation_id[24], selected_ref[25];

static void conversation_toggle(void) {
    if (!session_detail || !selected_ref[0]) return;
    lv_obj_t *body = lv_obj_get_child(session_detail, 0);
    lv_obj_scroll_to_y(session_detail, 0, LV_ANIM_OFF);
    if (conversation_body) {
        lv_obj_delete(conversation_body);
        conversation_body = NULL;
        conversation_id[0] = 0;
        lv_obj_remove_flag(body, LV_OBJ_FLAG_HIDDEN);
        desk_label(usage_title, "セッション詳細");
        desk_label(lv_obj_get_child(settings_button, 0), "会話を見る");
        return;
    }
    lv_obj_add_flag(body, LV_OBJ_FLAG_HIDDEN);
    desk_label(usage_title, "会話   /   新しい順");
    desk_label(lv_obj_get_child(settings_button, 0), "詳細へ");
    conversation_body = desk_line(session_detail, 0, 0, 1136, "会話を取得中…", 0x123b40);
    lv_label_set_long_mode(conversation_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(conversation_body, 8, 0);
    snprintf(conversation_id, sizeof(conversation_id), "%08lx-%08lx",
             (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "conversation");
    cJSON_AddStringToObject(request, "id", conversation_id);
    cJSON_AddStringToObject(request, "ref", selected_ref);
    if (!connected || !send_json(request)) lv_label_set_text(conversation_body, "会話を取得できません");
    cJSON_Delete(request);
}

static void close_detail(void) {
    if (!session_detail) return;
    lv_obj_delete(session_detail);
    session_detail = conversation_body = NULL;
    selected_ref[0] = conversation_id[0] = 0;
    lv_obj_remove_flag(usage_chart, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(usage_label, LV_OBJ_FLAG_HIDDEN);
    monitor_header();
}

static void open_detail(lv_event_t *event) {
    if (session_detail || !activity_open || !usage_open) return;
    lv_obj_t *data = lv_event_get_user_data(event);
    const char *ref = lv_label_get_text(lv_obj_get_child(lv_event_get_target(event), -1));
    if (strlen(ref) == 24) {
        strcpy(selected_ref, ref);
        lv_obj_remove_flag(settings_button, LV_OBJ_FLAG_HIDDEN);
        desk_label(lv_obj_get_child(settings_button, 0), "会話を見る");
    }
    session_detail = desk_panel(usage_page, 32, 142, 1216, 546, 0xffffff);
    lv_obj_set_style_pad_all(session_detail, 32, 0);
    lv_obj_t *body = desk_line(session_detail, 0, 0, 1136, "", 0x123b40);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(body, 10, 0);
    lv_label_set_text(body, lv_label_get_text(data));
    lv_obj_add_flag(usage_chart, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(usage_label, LV_OBJ_FLAG_HIDDEN);
    desk_label(usage_title, "セッション詳細");
    desk_label(lv_obj_get_child(activity_button, 0), "一覧へ");
}

static void monitor_tab(lv_event_t *event) {
    if (session_detail && lv_event_get_target(event) == settings_button) {
        conversation_toggle();
        return;
    }
    if (session_detail) { close_detail(); usage_request(NULL); return; }
    bool work = lv_event_get_target(event) == activity_button;
    activity_open = work && !activity_open;
    session_page = 0;
    session_pages = 1;
    settings_open = !work && !settings_open;
    monitor_header();
    lv_obj_clean(usage_chart);
    lv_obj_scroll_to_y(usage_chart, 0, LV_ANIM_OFF);
    desk_label(usage_label, connected ? "取得中…" : "接続待ち");
    usage_request(NULL);
}

static void activity_render(const cJSON *rows, const char *text) {
    if (!cJSON_IsArray(rows)) { desk_label(usage_label, "ブリッジの更新が必要です"); return; }
    char summary[240];
    snprintf(summary, sizeof(summary), "%s%s", text, session_pages > 1 ? "    上下スワイプ" : cJSON_GetArraySize(rows) ? "    タップで詳細" : "");
    desk_label(usage_label, summary);
    if (!cJSON_GetArraySize(rows) && !strstr(text, "失敗"))
        desk_line(usage_chart, 24, 32, 1060, "作業中のセッションはありません", 0x365855);
    for (int i=0; i<24 && i<cJSON_GetArraySize(rows); ++i) {
        const cJSON *row = cJSON_GetArrayItem(rows, i);
        const char *state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "state"));
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "title"));
        const char *detail = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "detail"));
        if (!state || !name || !detail) continue;
        bool running = !strcmp(state, "実行中") || !strcmp(state, "実行待ち");
        unsigned color = running ? 0x11675d : !strcmp(state, "入力待ち") ? 0x536571 : 0x965407;
        lv_obj_t *card = desk_panel(usage_chart, i%2*616, i/2*92, 596, 82, running ? 0xffffff : 0xf4f7f6);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *badge = desk_panel(card, 14, 15, 122, 52, color);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(badge, 12, 0);
        lv_obj_t *status = lv_label_create(badge);
        lv_label_set_text(status, state);
        lv_obj_set_style_text_color(status, lv_color_hex(0xffffff), 0);
        lv_obj_center(status);
        monitor_line(card, 154, 9, 420, name, 0x123b40);
        monitor_line(card, 154, 44, 420, detail, 0x48635f);
        // LV_LABEL_LONG_DOT modifies the displayed string. Retain the original
        // on the card so refresh and deletion release both together.
        lv_obj_t *data = lv_label_create(card);
        lv_obj_add_flag(data, LV_OBJ_FLAG_HIDDEN);
        const char *steps = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "steps"));
        lv_label_set_text_fmt(data, "%s\n\n%s\n\n%s%s%s", state, name, detail,
                              steps && *steps ? "\n\n進捗\n" : "", steps ? steps : "");
        const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "ref"));
        lv_obj_t *handle = lv_label_create(card);
        lv_obj_add_flag(handle, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(handle, ref ? ref : "");
        lv_obj_add_event_cb(card, open_detail, LV_EVENT_CLICKED, data);
    }
}

static void usage_render(const cJSON *msg, const char *text) {
    if (session_detail) return;
    const cJSON *bars = cJSON_GetObjectItemCaseSensitive(msg, "bars");
    const cJSON *tokens = cJSON_GetObjectItemCaseSensitive(msg, "tokens");
    int scroll = lv_obj_get_scroll_y(usage_chart);
    lv_obj_clean(usage_chart);
    if (activity_open) {
        const cJSON *page = cJSON_GetObjectItemCaseSensitive(msg, "page");
        const cJSON *pages = cJSON_GetObjectItemCaseSensitive(msg, "pages");
        if (cJSON_IsNumber(page) && cJSON_IsNumber(pages) && page->valueint >= 0 && page->valueint < pages->valueint) {
            session_page = page->valueint;
            session_pages = pages->valueint;
        }
        activity_render(cJSON_GetObjectItemCaseSensitive(msg, "activity"), text);
        lv_obj_update_layout(usage_chart);
        lv_obj_scroll_to_y(usage_chart, scroll, LV_ANIM_OFF);
        return;
    }
    if (!cJSON_IsArray(bars)) {
        desk_label(usage_label, "利用状況");
        lv_obj_t *fallback = desk_line(usage_chart, 20, 12, 1160, text, 0x123b40);
        lv_label_set_long_mode(fallback, LV_LABEL_LONG_WRAP);
        return;
    }
    char title[256];
    const cJSON *in = cJSON_GetArrayItem(tokens, 0), *out = cJSON_GetArrayItem(tokens, 1);
    if (cJSON_IsNumber(in) && cJSON_IsNumber(out) && in->valuedouble >= 0 && out->valuedouble >= 0) {
        snprintf(title, sizeof(title), "今回の会話   %.0f トークン     入力 %.0f   /   出力 %.0f",
                 in->valuedouble + out->valuedouble, in->valuedouble, out->valuedouble);
    } else {
        const char *hint = strchr(text, '\n');
        hint = hint ? hint + 1 : "集計待ち";
        snprintf(title, sizeof(title), "今回の会話   %.*s", (int)strcspn(hint, "\n"), hint);
    }
    desk_label(usage_label, settings_open ? "タップで表示切替   /   この端末に保存" : title);
    int count = 0;
    for (int i = 0; i < 24 && i < cJSON_GetArraySize(bars); ++i) {
        const cJSON *row = cJSON_GetArrayItem(bars, i);
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(row, "label");
        const cJSON *used = cJSON_GetObjectItemCaseSensitive(row, "used");
        const cJSON *detail = cJSON_GetObjectItemCaseSensitive(row, "detail");
        const cJSON *pace = cJSON_GetObjectItemCaseSensitive(row, "pace");
        if (!cJSON_IsString(name) || !cJSON_IsNumber(used) || !cJSON_IsString(detail) ||
            !(used->valuedouble >= 0 && used->valuedouble <= 100)) continue;
        const char *key = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "key"));
        bool valid = key && strlen(key) == 14 && strspn(key, "0123456789abcdef") == 14;
        bool hidden = valid && is_hidden(key);
        if (settings_open) {
            lv_obj_t *option = desk_panel(usage_chart, count%2*616, count/2*82, 596, 72, 0xffffff);
            ++count;
            lv_obj_remove_flag(option, LV_OBJ_FLAG_SCROLLABLE);
            monitor_line(option, 16, 21, 104, valid ? "" : "旧版", 0x11675d);
            monitor_line(option, 124, 21, 454, name->valuestring, 0x123b40);
            if (valid) {
                strcpy(usage_keys[i], key);
                visibility_style(option, hidden);
                lv_obj_add_event_cb(option, visibility_toggle, LV_EVENT_CLICKED, usage_keys[i]);
            }
            continue;
        }
        if (hidden) continue;
        int pct = (int)(used->valuedouble + 0.5);
        int display = usage_remaining ? 100 - pct : pct;
        unsigned color = pct >= 90 ? 0xb43a25 : pct >= 75 ? 0x965407 : 0x11675d;
        lv_obj_t *card = desk_panel(usage_chart, (count % 2) * 616, (count / 2) * 111, 596, 103, 0xffffff);
        ++count;
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        monitor_line(card, 20, 8, 430, name->valuestring, 0x123b40);

        snprintf(title, sizeof(title), "%d%%", display);
        lv_obj_t *number = monitor_line(card, 450, 7, 126, title, color);
        lv_obj_set_style_text_font(number, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_align(number, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_t *bar = lv_bar_create(card);
        lv_obj_set_pos(bar, 20, 45);
        lv_obj_set_size(bar, 556, 13);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0xd9e5e2), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, lv_color_hex(color), LV_PART_INDICATOR);
        lv_bar_set_value(bar, display, LV_ANIM_OFF);
        bool marked = cJSON_IsNumber(pace) && pace->valuedouble >= 0 && pace->valuedouble <= 100;
        monitor_line(card, 20, 65, marked ? 398 : 556, detail->valuestring, 0x365855);
        if (marked) {
            double target = usage_remaining ? 100 - pace->valuedouble : pace->valuedouble;
            lv_obj_t *mark = desk_panel(card, 20 + (int)(target * 5.50), 40, 6, 23, 0x142335);
            lv_obj_remove_flag(mark, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_radius(mark, 2, 0);
            lv_obj_set_style_border_width(mark, 1, 0);
            lv_obj_set_style_border_color(mark, lv_color_hex(0xffffff), 0);
            snprintf(title, sizeof(title), "%s %d%%", usage_remaining ? "目安残" : "目安", (int)(target + 0.5));
            lv_obj_set_style_text_align(monitor_line(card, 420, 65, 156, title, 0x365855), LV_TEXT_ALIGN_RIGHT, 0);
        }
    }
    if (!count) desk_line(usage_chart, 20, 15, 1100, strstr(text, "利用枠を取得できません") ?
                         "利用枠を取得できません" : cJSON_GetArraySize(bars) ? "全枠が非表示です。表示設定で戻せます" : "利用枠のデータなし", 0x425b59);
    lv_obj_update_layout(usage_chart);
    lv_obj_scroll_to_y(usage_chart, scroll, LV_ANIM_OFF);
}

static void usage_request(lv_timer_t *timer) {
    if (session_detail || (timer && settings_open)) return;
    if (!usage_open || !desk_visible() || !connected) return;
    snprintf(usage_id, sizeof(usage_id), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "usage");
    cJSON_AddStringToObject(request, "id", usage_id);
    cJSON_AddBoolToObject(request, "chart", true);
    if (activity_open) {
        cJSON_AddBoolToObject(request, "activity", true);
        cJSON_AddNumberToObject(request, "page", session_page);
    }
    cJSON_AddBoolToObject(request, "avatar", avatar_mode);
    if (!send_json(request)) desk_label(usage_label, "モニターの取得に失敗しました");
    cJSON_Delete(request);
}

static void usage_toggle(lv_event_t *event) {
#ifndef TAB5_PREVIEW
    if (!usage_open && audio_recording) return;
#endif
    close_detail();
    usage_open = !usage_open;
    if (usage_open) {
        settings_open = false;
        session_page = 0;
        session_pages = 1;
        activity_open = event == NULL;  // Swipe opens sessions. The usage button opens quotas.
        monitor_header();
        lv_obj_clean(usage_chart);
        lv_obj_remove_flag(usage_page, LV_OBJ_FLAG_HIDDEN);
        lv_obj_scroll_to_y(usage_chart, 0, LV_ANIM_OFF);
        desk_label(usage_label, connected ? "取得中…" : "接続待ち");
        usage_request(NULL);
    } else {
        lv_obj_add_flag(usage_page, LV_OBJ_FLAG_HIDDEN);
    }
}

static void usage_swipe(lv_event_t *event) {
    (void)event;
    lv_indev_t *input_device = lv_indev_active();
    if (!input_device || !desk_visible()) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(input_device);
    if ((dir == LV_DIR_TOP || dir == LV_DIR_BOTTOM) && usage_open && activity_open && !session_detail) {
        lv_indev_wait_release(input_device);
        int next = session_page + (dir == LV_DIR_TOP ? 1 : -1);
        if (!connected || next < 0 || next >= session_pages) return;
        session_page = next;
        lv_obj_clean(usage_chart);
        desk_label(usage_label, "取得中…");
        lv_timer_reset(monitor_timer);
        usage_request(NULL);
        return;
    }
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    lv_indev_wait_release(input_device);
    if (agent_page && !lv_obj_has_flag(agent_page, LV_OBJ_FLAG_HIDDEN)) {
        if (dir == LV_DIR_RIGHT) agents_close(NULL);
        return;
    }
    if (session_detail) {
        if (dir == LV_DIR_RIGHT) {
            if (conversation_body) conversation_toggle();
            else { close_detail(); usage_request(NULL); }
        }
        return;
    }
    if (settings_open && usage_open) {
        if (dir == LV_DIR_RIGHT) lv_obj_send_event(settings_button, LV_EVENT_CLICKED, NULL);
        return;
    }
    if (!usage_open) {
        if (dir == LV_DIR_LEFT) usage_toggle(NULL);
    } else if (activity_open && dir == LV_DIR_RIGHT) {
        usage_toggle(NULL);
    } else if (activity_open || dir == LV_DIR_RIGHT) {
        lv_obj_send_event(activity_button, LV_EVENT_CLICKED, NULL);
    }
}
