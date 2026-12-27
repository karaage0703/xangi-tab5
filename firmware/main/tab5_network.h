#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool tab5_network_save(const char *ssid, const char *password, const char *auth_key,
                       const char *server_ip, uint16_t port);
void tab5_network_start(void (*on_line)(const char *));
bool tab5_network_online(void);
int tab5_network_status(char *ip, size_t size);
bool tab5_network_send(const char *data, size_t length);
