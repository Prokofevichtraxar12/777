#pragma once

#include <stdint.h>
#include <stdbool.h>

// Chip-masked air key and Wi-Fi password. Neither value is written into the
// firmware image. A copy read on another chip fails the tag and is ignored.
void AirSecret_Load();
// false when the password bytes are the air key.
bool AirSecret_SetKey(const uint8_t key[16]);
bool AirSecret_SetWifi(const char *password);
