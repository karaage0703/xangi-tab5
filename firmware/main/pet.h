/* Pull one frame at a time. Keep conversation request IDs independent. */
static struct {
    uint8_t *frames;
    char id[24];
    int start[5], received, state, frame, retries;
    int64_t deadline;
} pet;

static void pet_clear(void) {
    free(pet.frames);
    memset(&pet, 0, sizeof(pet));
}

static void pet_prepare(const cJSON *counts, const char *id) {
    pet_clear();
    if (!cJSON_IsArray(counts) || cJSON_GetArraySize(counts) != 4 || !*id || strlen(id) >= sizeof(pet.id)) return;
    for (int i = 0; i < 4; i++) {
        const cJSON *item = cJSON_GetArrayItem(counts, i);
        if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint ||
            item->valueint < 1 || item->valueint > 8) return;
        pet.start[i + 1] = pet.start[i] + item->valueint;
    }
    size_t bytes = pet.start[4] * sizeof(avatar_pixels);
#ifdef TAB5_PREVIEW
    pet.frames = malloc(bytes);
#else
    pet.frames = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (pet.frames) strcpy(pet.id, id);
}

static bool pet_progress_visible(void) {
    const char *prefix = "ペット読込";
    return !strncmp(lv_label_get_text(status_label), prefix, strlen(prefix));
}

static void pet_progress(void) {
    if (pet.received == pet.start[4]) lv_label_set_text(status_label, "ペット接続済み");
    else lv_label_set_text_fmt(status_label, "ペット読込  %d / %d", pet.received, pet.start[4]);
}

static void pet_failed(void) {
    bool notify = pet_progress_visible();
    pet_clear();
    if (notify) lv_label_set_text(status_label, "ペット転送失敗。相手を再選択してください");
}

static void pet_pull(void) {
    if (!pet.frames || pet.received == pet.start[4]) return;
    // Keep the USB writer available to the microphone and playback acknowledgements.
    if (busy) { pet.deadline = 0; return; }
    cJSON *request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "type", "pet_next");
    cJSON_AddStringToObject(request, "id", pet.id);
    cJSON_AddNumberToObject(request, "index", pet.received);
    cJSON_AddBoolToObject(request, "reuse", true);
    pet.deadline = esp_timer_get_time() + (send_json(request) ? 5000000 : 1000000);
    cJSON_Delete(request);
}

static void pet_receive(const cJSON *message, const cJSON *id) {
    if (!pet.frames || !avatar_mode || !connected || !cJSON_IsString(id) ||
        strcmp(id->valuestring, pet.id) || pet.received >= pet.start[4]) return;
    const cJSON *index = cJSON_GetObjectItemCaseSensitive(message, "index");
    if (!cJSON_IsNumber(index) || index->valuedouble != pet.received) return;
    uint8_t *dst = pet.frames + pet.received * sizeof(avatar_pixels);
    const cJSON *copy = cJSON_GetObjectItemCaseSensitive(message, "copy");
    if (copy) {
        if (!cJSON_IsNumber(copy) || copy->valuedouble != copy->valueint ||
            copy->valueint < 0 || copy->valueint >= pet.received) {
            pet_failed();
            return;
        }
        memcpy(dst, pet.frames + copy->valueint * sizeof(avatar_pixels), sizeof(avatar_pixels));
    } else if (!decode_avatar_pixels(cJSON_GetObjectItemCaseSensitive(message, "pixels"),
                                     dst, sizeof(avatar_pixels))) {
        pet_failed();
        return;
    }
    pet.received++;
    pet.retries = 0;
    if (pet_progress_visible()) pet_progress();
    pet_pull();
}

static bool pet_tick(int state) {
    if (!pet.frames) return false;
    if (!busy && pet.received < pet.start[4]) {
        if (!pet.deadline) pet_pull();
        else if (esp_timer_get_time() > pet.deadline) {
            if (pet.retries++ < 2) pet_pull();
            else pet_failed();
        }
        if (!pet.frames) return false;
    }
    // Play only initialized frames. Use idle while the requested row is loading.
    if (state < 0 || state > 3 || pet.received <= pet.start[state]) state = 0;
    int end = pet.received < pet.start[state + 1] ? pet.received : pet.start[state + 1];
    int available = end - pet.start[state];
    if (available <= 0) return false;
    if (state != pet.state) {
        pet.state = state;
        pet.frame = 0;
    }
    int index = pet.start[state] + pet.frame;
    pet.frame = (pet.frame + 1) % available;
    memcpy(avatar_pixels, pet.frames + index * sizeof(avatar_pixels), sizeof(avatar_pixels));
    lv_image_cache_drop(&avatar_descriptor);
    if (lv_image_get_src(avatar_image) != &avatar_descriptor) lv_image_set_src(avatar_image, &avatar_descriptor);
    lv_obj_invalidate(avatar_image);
    if (desk_visible()) lv_obj_invalidate(desk_face);
    return true;
}
