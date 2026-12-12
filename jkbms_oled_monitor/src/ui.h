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

namespace Ui {
void begin();
void splash(const char *target);
void scanning();
void list(const ScanItem *items, int count, int sel);
void noDevice();
void connecting(const char *name, int attempt);
void retry(const char *name, int attempt, int inSec);
void message(const char *l1, const char *l2);
void main(int screen, int cellScreens, const UiCtx &ctx);
}  // namespace Ui
