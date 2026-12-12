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

}  // namespace Logbuf
