#pragma once
#include <Arduino.h>

#include "jkbms.h"

struct UiCtx {
  bool connected = false;
  int8_t rssi = 0;
  int attempt = 0;
  int retryInS = 0;
  bool dlgOpen = false;
  bool dlgConfirm = false;
  uint32_t heldMs = 0;
  uint32_t holdTargetMs = 0;
  // 引导提示：数据第一次就绪时盖一屏，直接告诉用户屏上能按什么。
  // 0=不显示，1=数据已就绪
  uint8_t hint = 0;
};

// 由 main.cpp 提供：电脑端通过 MQTT 发过来的"喊话"，屏上直接盖一屏显示。
// 人站在车边看不到聊天窗口，这是他唯一能收到我消息的地方。
extern const char *msgLine1();
extern const char *msgLine2();
extern uint32_t msgAgeMs();

namespace Ui {
void begin();
void splash(const char *target);
void scanning(int secLeft, int found);
void list(const ScanItem *items, int count, int jkCount, int sel);
void noDevice(int total, int jkCount);
void connecting(const char *mac, int attempt);
void retry(const char *mac, int attempt, int inSec, bool weak);
void message(const char *l1, const char *l2);
void resetDialog(bool confirm);   // 重置确认框，任何页面都能盖在上面
bool msgOverlay();                // 远程喊话覆盖层：有内容就画并返回 true
void dumpScreen();                // 把当前显存打成 hex 输出，供电脑端还原成图片
void main(int screen, int cellScreens, const UiCtx &ctx);
}  // namespace Ui
