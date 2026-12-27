#include "tab5_network.h"

#include <stdlib.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "bsp/esp-bsp.h"
#include "esp_event.h"
#include "esp_hosted_api.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "microlink.h"
#include "nvs.h"

#define NETWORK_FRAME_MAX 49152
#define WIFI_READY BIT0
#define SETTINGS_MAGIC 0x54423531u

typedef struct {
    uint32_t magic;
    char ssid[33], password[65], auth_key[256], server_ip[16];
    uint16_t port;
} network_settings_t;

static SemaphoreHandle_t socket_lock;
static microlink_tcp_socket_t *active_socket;
static atomic_bool online;
static atomic_uint vpn_address;
static atomic_int stage;
static EventGroupHandle_t wifi_events;
static void (*line_callback)(const char *);

static bool valid_server(const char *value) {
    struct in_addr address;
    if (!value || inet_pton(AF_INET, value, &address) != 1) return false;
    uint32_t ip = ntohl(address.s_addr);
    return (ip & 0xffc00000u) == 0x64400000u;
}

bool tab5_network_save(const char *ssid, const char *password, const char *auth_key,
                       const char *server_ip, uint16_t port) {
    if (!ssid || !password || !auth_key || !server_ip || !port || !valid_server(server_ip)) return false;
    size_t s = strlen(ssid), p = strlen(password), a = strlen(auth_key);
    if (!s || s > 32 || (p && (p < 8 || p > 63)) || !a || a > 255 || strlen(server_ip) > 15) return false;
    network_settings_t settings = {.magic = SETTINGS_MAGIC, .port = port};
    memcpy(settings.ssid, ssid, s + 1);
    memcpy(settings.password, password, p + 1);
    memcpy(settings.auth_key, auth_key, a + 1);
    strcpy(settings.server_ip, server_ip);
    nvs_handle_t nvs;
    if (nvs_open("tab5_net", NVS_READWRITE, &nvs) != ESP_OK) return false;
    esp_err_t result = nvs_set_blob(nvs, "config", &settings, sizeof(settings));
    if (result == ESP_OK) result = nvs_commit(nvs);
    nvs_close(nvs);
    memset(&settings, 0, sizeof(settings));
    return result == ESP_OK;
}

bool tab5_network_online(void) {
    return atomic_load(&online);
}

int tab5_network_status(char *ip, size_t size) {
    uint32_t address = atomic_load(&vpn_address);
    char value[16] = "";
    if (address) microlink_ip_to_str(address, value);
    if (size) snprintf(ip, size, "%s", value);
    return atomic_load(&stage);
}

bool tab5_network_send(const char *data, size_t length) {
    if (!socket_lock || xSemaphoreTake(socket_lock, pdMS_TO_TICKS(3000)) != pdTRUE) return false;
    bool ok = active_socket && microlink_tcp_send(active_socket, data, length) == ESP_OK &&
              microlink_tcp_send(active_socket, "\n", 1) == ESP_OK;
    xSemaphoreGive(socket_lock);
    return ok;
}

static void wifi_event(void *unused, esp_event_base_t base, int32_t id, void *data) {
    (void)unused; (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(wifi_events, WIFI_READY);
        esp_wifi_connect();
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(wifi_events, WIFI_READY);
}

static bool wifi_connect(const network_settings_t *settings) {
    wifi_events = xEventGroupCreate();
    if (!wifi_events || esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK ||
        !esp_netif_create_default_wifi_sta()) return false;
    if (bsp_feature_enable(BSP_FEATURE_WIFI, true) != ESP_OK || esp_hosted_init() != ESP_OK) return false;
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&config) != ESP_OK ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL) != ESP_OK) return false;
    wifi_config_t station = {0};
    memcpy(station.sta.ssid, settings->ssid, strlen(settings->ssid));
    memcpy(station.sta.password, settings->password, strlen(settings->password));
    station.sta.threshold.authmode = settings->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &station) != ESP_OK || esp_wifi_start() != ESP_OK) return false;
    esp_wifi_set_ps(WIFI_PS_NONE);
    memset(&station, 0, sizeof(station));
    return true;
}

static void network_task(void *unused) {
    (void)unused;
    network_settings_t settings = {0};
    nvs_handle_t nvs;
    size_t size = sizeof(settings);
    if (nvs_open("tab5_net", NVS_READONLY, &nvs) != ESP_OK) { vTaskDelete(NULL); return; }
    esp_err_t result = nvs_get_blob(nvs, "config", &settings, &size);
    nvs_close(nvs);
    if (result != ESP_OK || size != sizeof(settings) || settings.magic != SETTINGS_MAGIC ||
        !memchr(settings.ssid, 0, sizeof(settings.ssid)) ||
        !memchr(settings.password, 0, sizeof(settings.password)) ||
        !memchr(settings.auth_key, 0, sizeof(settings.auth_key)) ||
        !memchr(settings.server_ip, 0, sizeof(settings.server_ip)) ||
        !valid_server(settings.server_ip) || !settings.port) {
        atomic_store(&stage, -1); memset(&settings, 0, sizeof(settings)); vTaskDelete(NULL); return;
    }
    atomic_store(&stage, 1);
    if (!wifi_connect(&settings)) { atomic_store(&stage, -1); memset(&settings, 0, sizeof(settings)); vTaskDelete(NULL); return; }
    xEventGroupWaitBits(wifi_events, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);
    atomic_store(&stage, 2);
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    if (esp_netif_sntp_init(&sntp) != ESP_OK) { atomic_store(&stage, -1); memset(&settings, 0, sizeof(settings)); vTaskDelete(NULL); return; }
    while (time(NULL) < 1700000000) vTaskDelay(pdMS_TO_TICKS(500));
    microlink_config_t config = {.auth_key = settings.auth_key, .device_name = "xangi-tab5",
        .enable_derp = true, .enable_stun = true, .enable_disco = true, .max_peers = 8,
        .priority_peer_ip = microlink_parse_ip(settings.server_ip)};
    atomic_store(&stage, 3);
    microlink_t *network = microlink_init(&config);
    if (!network || microlink_start(network) != ESP_OK) {
        atomic_store(&stage, -1); microlink_destroy(network);
        memset(&settings, 0, sizeof(settings)); vTaskDelete(NULL); return;
    }
    char *line = malloc(NETWORK_FRAME_MAX + 1);
    if (!line) {
        atomic_store(&stage, -1); microlink_destroy(network);
        memset(&settings, 0, sizeof(settings)); vTaskDelete(NULL); return;
    }
    for (;;) {
        uint32_t vpn_ip = microlink_get_vpn_ip(network);
        atomic_store(&vpn_address, vpn_ip);
        if (!(xEventGroupGetBits(wifi_events) & WIFI_READY) || !vpn_ip) {
            atomic_store(&stage, 3);
            vTaskDelay(pdMS_TO_TICKS(1000)); continue;
        }
        microlink_tcp_socket_t *socket = microlink_tcp_connect(network, config.priority_peer_ip, settings.port, 15000);
        if (!socket) { vTaskDelay(pdMS_TO_TICKS(3000)); continue; }
        xSemaphoreTake(socket_lock, portMAX_DELAY);
        active_socket = socket;
        atomic_store(&online, true);
        atomic_store(&stage, 4);
        xSemaphoreGive(socket_lock);
        size_t used = 0;
        bool dropping = false;
        uint8_t bytes[512];
        while ((xEventGroupGetBits(wifi_events) & WIFI_READY) && microlink_tcp_is_connected(socket)) {
            int n = microlink_tcp_recv(socket, bytes, sizeof(bytes), 200);
            if (n < 0) break;
            for (int i = 0; i < n; ++i) {
                if (bytes[i] == '\n') {
                    if (!dropping) { line[used] = 0; line_callback(line); }
                    used = 0; dropping = false;
                } else if (!dropping) {
                    if (used == NETWORK_FRAME_MAX) { used = 0; dropping = true; }
                    else line[used++] = bytes[i];
                }
            }
        }
        xSemaphoreTake(socket_lock, portMAX_DELAY);
        active_socket = NULL;
        atomic_store(&online, false);
        atomic_store(&stage, 3);
        microlink_tcp_close(socket);
        xSemaphoreGive(socket_lock);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void tab5_network_start(void (*on_line)(const char *)) {
    socket_lock = xSemaphoreCreateMutex();
    if (!socket_lock) return;
    line_callback = on_line;
    xTaskCreate(network_task, "tab5_network", 16384, NULL, 4, NULL);
}
