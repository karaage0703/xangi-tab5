/* Device-local choice. Never update the shared xangi-avatar config. */
static lv_obj_t *agent_list, *agent_hint;
static char agent_request[24];
static int64_t agent_deadline;

static void agents_close(lv_event_t *event) {
    (void)event;
    agent_request[0] = 0;
    agent_deadline = 0;
    if (agent_page) lv_obj_add_flag(agent_page, LV_OBJ_FLAG_HIDDEN);
}

static bool agents_available(void) {
    if (!menu_available()) return false;
#ifndef TAB5_PREVIEW
    if (audio_recording || tab5_audio_playing()) {
        desk_label(status_label, "録音・再生を止めてください");
        return false;
    }
#endif
    if (lv_textarea_get_text(input)[0] || ime_raw[0]) {
        desk_label(status_label, "切替前にチャットの下書きを確認してください");
        return false;
    }
    return true;
}

static void agent_choose(lv_event_t *event) {
    if (!agents_available()) return;
    lv_obj_t *handle = lv_event_get_user_data(event);
    agents_close(NULL);
    avatar_open_for(lv_label_get_text(handle));
}

static void agents_render(const cJSON *rows) {
    agent_request[0] = 0;
    agent_deadline = 0;
    int count = 0;
    for (int i = 0; i < 96 && i < cJSON_GetArraySize(rows); ++i) {
        const cJSON *item = cJSON_GetArrayItem(rows, i);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
        if (!id || !*id || strlen(id) >= sizeof(active_agent) || !name) continue;
        bool current = avatar_mode && !strcmp(active_agent, id);
        lv_obj_t *card = desk_panel(agent_list, count%3*408, count/3*92, 392, 80,
                                    current ? 0x11675d : 0xffffff);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(card, 15, 0);
        lv_obj_t *label = desk_line(card, 14, 8, 364, name, current ? 0xffffff : 0x123b40);
        lv_obj_set_height(label, 64);
        lv_obj_t *handle = lv_label_create(card);
        lv_obj_add_flag(handle, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(handle, id);
        lv_obj_add_event_cb(card, agent_choose, LV_EVENT_CLICKED, handle);
        ++count;
    }
    desk_label(agent_hint, count ? "会話相手をタップ    /    緑は選択中    /    このTab5のみ" : "一覧を取得できません");
}

static void agents_open(lv_event_t *event) {
    (void)event;
    if (!agents_available()) return;
    lv_obj_clean(agent_list);
    lv_obj_scroll_to_y(agent_list, 0, LV_ANIM_OFF);
    lv_obj_remove_flag(agent_page, LV_OBJ_FLAG_HIDDEN);
    snprintf(agent_request, sizeof(agent_request), "%08lx-%08lx", (unsigned long)boot_id, (unsigned long)++sequence);
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "type", "agents");
    cJSON_AddStringToObject(req, "id", agent_request);
    desk_label(agent_hint, "取得中…");
    agent_deadline = esp_timer_get_time() + 15000000;
    if (!send_json(req)) agents_render(NULL);
    cJSON_Delete(req);
}
