#pragma once
#include <Arduino.h>

// 把"要连哪块保护板"存在 NVS 里，掉电不丢
namespace Settings {
// 读到返回 true
bool load(char *mac, size_t macLen, char *name, size_t nameLen, uint8_t *addrType);
void save(const char *mac, const char *name, uint8_t addrType);
void clear();

// 保护板蓝牙密码（v0.12.0）：单独一个 NVS 命名空间 "jkpin"，clear() 清连接时不连带清掉
bool loadPin(char *out, size_t outLen);   // 有就拷出来返回 true
void savePin(const char *pin);
void clearPin();
}  // namespace Settings
