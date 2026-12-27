#include "tab5_keyboard.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"

// M5Stack Tab5 Keyboard: ExtPort1 SDA=0/SCL=1, address 0x6d.
// Register definitions: M5Unit-KEYBOARD/src/unit/unit_Tab5Keyboard.hpp.
static tab5_key_callback on_key;
static esp_err_t write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
    uint8_t bytes[] = {reg, value};
    return i2c_master_transmit(dev, bytes, sizeof(bytes), 100);
}
static void poll_keys(void *unused) {
    (void)unused;
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    i2c_master_bus_config_t config = {
        .i2c_port = BSP_I2C_NUM == 0 ? 1 : 0,
        .sda_io_num = 0, .scl_io_num = 1,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&config, &bus) != ESP_OK) { vTaskDelete(NULL); return; }
    i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x6d,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(bus, &device, &dev) != ESP_OK) {
        i2c_del_master_bus(bus); vTaskDelete(NULL); return;
    }
    bool online = false;
    for (;;) {
        if (!online) {
            if (i2c_master_probe(bus, 0x6d, 100) == ESP_OK &&
                write_reg(dev, 0x10, 1) == ESP_OK && // HID mode
                write_reg(dev, 0x02, 0) == ESP_OK) { // discard stale events
                online = true;
                on_key(true, 0, 0);
            } else { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        }
        uint8_t reg = 0x02, count = 0;
        esp_err_t result = i2c_master_transmit_receive(dev, &reg, 1, &count, 1, 100);
        // Bounded drain keeps a held key from monopolizing the task.
        for (unsigned i = 0; result == ESP_OK && i < count && i < 32; ++i) {
            uint8_t event[2];
            reg = 0x30;
            result = i2c_master_transmit_receive(dev, &reg, 1, event, 2, 100);
            if (result == ESP_OK && event[1] && !(event[0] == 0xff && event[1] == 0xff))
                on_key(true, event[0], event[1]);
        }
        if (result != ESP_OK) { online = false; on_key(false, 0, 0); }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
void tab5_keyboard_start(tab5_key_callback callback) {
    on_key = callback;
    xTaskCreate(poll_keys, "tab5_keys", 4096, NULL, 3, NULL);
}
