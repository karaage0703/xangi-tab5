#pragma once
#include <stdbool.h>
#include <stdint.h>
// Callback runs in the polling task; the application must lock its display.
typedef void (*tab5_key_callback)(bool online, uint8_t modifier, uint8_t code);
void tab5_keyboard_start(tab5_key_callback callback);

// USB HID US layout. Aa/Sym translation is performed by the keyboard firmware.
static inline char tab5_key_ascii(uint8_t modifier, uint8_t code) {
    if (modifier & 0xdd) return 0; // Ctrl/Alt/GUI shortcuts are not text.
    bool shift = (modifier & 0x22) != 0;
    if (code >= 4 && code <= 29) return (shift ? 'A' : 'a') + code - 4;
    if (code >= 30 && code <= 39) return (shift ? "!@#$%^&*()" : "1234567890")[code - 30];
    if (code == 44) return ' ';
    if (code >= 45 && code <= 56) return (shift ? "_+{}|~:\"~<>?" : "-=[]\\#;'`,./")[code - 45];
    return 0;
}
