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
};

// 由 main.cpp 提供：电脑端通过 MQTT 发过来的"喊话"，屏上直接盖一屏显示。
// 人站在车边看不到聊天窗口，这是他唯一能收到我消息的地方。
extern const char *msgLine1();
extern const char *msgLine2();
extern uint32_t msgAgeMs();

// 密码输入页（v0.12.0）：6 格数字，光标所在格反白；dlg=true 时盖一层"提交密码?"确认框
struct PinView {
  int8_t digit[6];   // -1 = 空，0..9 = 已输入的数字
  uint8_t cur;       // 光标所在格 0..5
  bool dlg;          // 是否显示确认框
  bool submitSel;    // 确认框里 true = 高亮"提交"，false = 高亮"继续"
};

namespace Ui {
void begin();
void splash(const char *target);
void scanning(int secLeft, int found);
void list(const ScanItem *items, int count, int jkCount, int sel);
void noDevice(int total, int jkCount);
void connecting(const char *mac, int attempt);
void retry(const char *mac, int attempt, int inSec, bool weak);
void message(const char *l1, const char *l2);
void pinEntry(const PinView &v);                 // 密码输入页（含确认框）
void pinMessage(const char *l1, const char *l2); // 密码状态页：验证中 / 密码错误
void resetDialog(bool confirm);   // 重置确认框，任何页面都能盖在上面
bool msgOverlay();                // 远程喊话覆盖层：有内容就画并返回 true
// 截屏分两步：Start 只抓一帧存起来并打印长度，之后由主循环每轮调 Poll 发一片。
// 原来是一个函数里连着发完 9 片、中间 delay，实测在实物屏上要跑二十多秒，
// 主循环二十多秒不返回，看门狗（5 秒）直接把板子复位——截屏反而成了最会触发重启的操作。
void dumpScreenStart();
void dumpPoll();
void main(int screen, int cellScreens, const UiCtx &ctx);
}  // namespace Ui
