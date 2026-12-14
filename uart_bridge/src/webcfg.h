#pragma once
#include <Arduino.h>

void webcfgStart();   /* 进 AP：热点 + 配网页 + DNS 劫持 */
void webcfgStop();    /* 关 AP，回 STA */
void webcfgLoop();
bool webcfgActive();
void cfgEchoAll(const char* tag);   /* 把当前配置打到串口（调试用） */
