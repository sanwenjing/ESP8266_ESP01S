#pragma once
#include <Arduino.h>

// 落盘日志：写进 NVS（Flash），断电不丢。
// 用途：现场没法接电脑时，把扫描/连接过程记下来，回来插 USB 一次读走。
// 读法：串口发任意一个字符，就把历史日志全部打印出来。
namespace Logbuf {

void begin();
void printf(const char *fmt, ...);
void flush();        // 把内存里攒的行写进 Flash
void dumpSerial();   // 把 Flash 里的历史日志按时间顺序打到串口
void tick();         // 主循环里调：处理串口命令、定时落盘

// 「最近一次连接报告」：单独一个 NVS key，只记一次连接过程的关键结论
// （MTU 谈了多少、CCCD 写没写进去、试了哪些候选、写成功没、收到几字节）。
// 滚动日志会被后续的 BEAT 冲掉，这份不会——专门用来事后判断"卡在哪一步"。
// 用法：先在内存里拼好整份文本，连接结束时一次写入（NVS 按页分配，反复读改写很浪费）。
// success 决定存进哪一份：成功一份、失败一份，各自只留最近一条。
// 分开存的原因：失败的重试很频繁，会把"唯一一次连上"的宝贵记录覆盖掉（踩过这个坑）。
void reportClear();
void reportSet(const char *text, size_t len, bool success);

}  // namespace Logbuf
