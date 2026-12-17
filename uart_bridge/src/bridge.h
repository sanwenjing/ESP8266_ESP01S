#pragma once
#include <Arduino.h>

/* 桥：UART0 ←→ MQTT，透明转发。数据口一个字节都不打调试信息。 */

void      bridgeInit();                 /* 拼 topic、设置 server/回调/缓冲 */
void      bridgePump(uint32_t now);     /* 串口→环形缓冲→打包发布；离线时也要调 */
void      bridgeTick(uint32_t now);     /* WiFi 已连时调用：MQTT 重连 + loop */
void      bridgeHeartbeat(uint32_t now);
void      bridgeOnConnected();          /* 连上后发布会话相关消息 */
void      bridgeShutdown();             /* 进 AP 前断开，避免残留连接 */
bool      bridgeConnected();
void      bridgeLog(const char* s);     /* 发一条 [BRIDGE] 日志到 log topic */

uint32_t  bridgeTxCount();
uint32_t  bridgeRxCount();
uint32_t  bridgeDropCount();
uint32_t  bridgeLostBytes();

void      bridgeSetBaud(uint32_t baud); /* 改波特率并重开串口（保存后调用） */

/* 通用 GPIO 通道（实现/引脚映射在 main.cpp）。val: -1=in(输入上拉), 0=输出低, 1=输出高
   返回该通道新状态（-1/0/1），通道号非法返回 -2。不存盘。 */
int8_t    gpioSet(uint8_t ch, int8_t val);
int8_t    gpioGet(uint8_t ch);          /* -1=in, 0, 1；非法通道 -2 */
