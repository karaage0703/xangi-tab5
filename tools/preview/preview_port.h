#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
static char captured[65536];
static size_t captured_len;
#define pdMS_TO_TICKS(x) (x)
static bool bsp_display_lock(int ms) { (void)ms; return true; }
static void bsp_display_unlock(void) {}
static int64_t esp_timer_get_time(void) { return 1000000; }
static int usb_serial_jtag_write_bytes(const void *data, size_t len, int timeout) {
    (void)timeout;
    if (len > 4096 || captured_len + len >= sizeof(captured)) return -1;
    memcpy(captured + captured_len, data, len);
    captured_len += len;
    captured[captured_len] = 0;
    return (int)len;
}
