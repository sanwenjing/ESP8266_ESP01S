#pragma once

#include <Arduino.h>

// 双路日志出口：USB（HWCDC，烧录时在电脑上看）+ UART0（接 ESP-01 / MQTT 串口桥）。
// 两边内容完全一致，方便"楼下 USB 看一遍、车上桥里看同一份"。

void jkLogInit();                                    // 打开 UART0（GPIO21 TX / GPIO20 RX）
void jkLogf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void jkLogLine(const char *s);                       // 等价 println（自动补 \n）
void jkLogLine();                                    // 等价空 println
void jkLogWrite(const uint8_t *data, size_t len);    // 原样字节
uint32_t jkLogDropped();                             // UART0 侧因缓冲区满被丢掉的字节数