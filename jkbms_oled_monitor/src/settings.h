#pragma once
#include <Arduino.h>

// 把"要连哪块保护板"存在 NVS 里，掉电不丢
namespace Settings {
// 读到返回 true
bool load(char *mac, size_t macLen, char *name, size_t nameLen, uint8_t *addrType);
void save(const char *mac, const char *name, uint8_t addrType);
void clear();
}  // namespace Settings
