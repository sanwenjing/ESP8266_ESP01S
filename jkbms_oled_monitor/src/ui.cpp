#include "ui.h"

#include <U8g2lib.h>
#include <Wire.h>
#include <math.h>

#include "config.h"

#if OLED_SWITCH_SH1106
static U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
#else
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
#endif

#define F_SM u8g2_font_5x7_tf
#define F_TX u8g2_font_6x10_tf
#define F_BD u8g2_font_7x13B_tr
#define F_BG u8g2_font_helvB14_tr

static void centerStr(int y, const char *s) {
  int w = u8g2.getStrWidth(s);
  u8g2.drawStr((128 - w) / 2, y, s);
}

static void rightStr(int xRight, int y, const char *s) {
  int w = u8g2.getStrWidth(s);
  u8g2.drawStr(xRight - w, y, s);
}

static void holdBar(uint32_t heldMs, uint32_t target) {
  if (target == 0 || heldMs < 200) return;
  int w = (int)((uint64_t)heldMs * 120 / target);
  if (w > 120) w = 120;
  if (w < 2) w = 2;
  u8g2.drawFrame(4, 56, 120, 8);
  u8g2.drawBox(5, 57, w, 6);
}

void Ui::begin() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(400000);
  u8g2.begin();
  u8g2.setBusClock(400000);
  // u8g2 初始化内部会重设 Wire 引脚，这里再按我们自己的脚复位一次
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(400000);
  u8g2.setI2CAddress(OLED_I2C_ADDR << 1);
  u8g2.setContrast(180);
  u8g2.clearBuffer();
  u8g2.sendBuffer();
}

void Ui::splash(const char *target) {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(24, "JK-BMS MON");
  u8g2.setFont(F_SM);
  char b[40];
  snprintf(b, sizeof(b), "v%s", FW_VERSION);
  centerStr(36, b);
  snprintf(b, sizeof(b), "target: %s", target && target[0] ? target : "none");
  centerStr(52, b);
  u8g2.sendBuffer();
}

void Ui::scanning() {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(26, "SCANNING");
  u8g2.setFont(F_SM);
  char b[32];
  snprintf(b, sizeof(b), "%d seconds", SCAN_SECONDS);
  centerStr(42, b);
  u8g2.sendBuffer();
}

void Ui::list(const ScanItem *items, int count, int sel) {
  u8g2.clearBuffer();
  u8g2.setFont(F_SM);
  char hdr[32];
  snprintf(hdr, sizeof(hdr), "FOUND %d  (HOLD 3s=OK)", count);
  u8g2.drawStr(0, 7, hdr);
  u8g2.drawHLine(0, 9, 128);

  int first = 0;
  if (sel >= 4) first = sel - 3;
  for (int i = 0; i < 4; i++) {
    int idx = first + i;
    if (idx >= count) break;
    int y = 20 + i * 12;
    const ScanItem &it = items[idx];
    if (idx == sel) {
      u8g2.drawBox(0, y - 8, 128, 11);
      u8g2.setDrawColor(0);
    }
    char b[40];
    snprintf(b, sizeof(b), "%s", it.name);
    u8g2.drawStr(2, y, b);
    u8g2.setDrawColor(1);
    snprintf(b, sizeof(b), "%d", it.rssi);
    rightStr(126, y, b);
  }
  u8g2.sendBuffer();
}

void Ui::noDevice() {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(24, "NO JK DEVICE");
  u8g2.setFont(F_SM);
  centerStr(38, "check BMS power / range");
  centerStr(50, "press = rescan");
  u8g2.sendBuffer();
}

void Ui::connecting(const char *name, int attempt) {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(22, "CONNECTING");
  u8g2.setFont(F_SM);
  centerStr(38, name && name[0] ? name : "-");
  char b[32];
  snprintf(b, sizeof(b), "attempt %d", attempt);
  centerStr(52, b);
  u8g2.sendBuffer();
}

void Ui::retry(const char *name, int attempt, int inSec) {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(22, "NO LINK");
  u8g2.setFont(F_SM);
  centerStr(38, name && name[0] ? name : "-");
  char b[40];
  snprintf(b, sizeof(b), "retry %d in %ds", attempt, inSec < 0 ? 0 : inSec);
  centerStr(52, b);
  u8g2.sendBuffer();
}

void Ui::message(const char *l1, const char *l2) {
  u8g2.clearBuffer();
  u8g2.setFont(F_BD);
  centerStr(28, l1);
  u8g2.setFont(F_SM);
  centerStr(44, l2);
  u8g2.sendBuffer();
}

static void drawStatusBar(bool connected, int rssi, bool stale) {
  u8g2.setFont(F_SM);
  char b[24];
  if (connected) {
    snprintf(b, sizeof(b), "LINK %d", rssi);
    u8g2.drawStr(0, 7, b);
    rightStr(126, 7, stale ? "STALE" : "LIVE");
  } else {
    u8g2.drawStr(0, 7, "NO LINK");
    rightStr(126, 7, "WAIT");
  }
  u8g2.drawHLine(0, 9, 128);
}

static void screenOverview(const BmsData &d, const UiCtx &ctx, bool stale) {
  drawStatusBar(ctx.connected, ctx.rssi, stale);
  if (!d.valid) {
    u8g2.setFont(F_BD);
    centerStr(36, "WAIT DATA");
    return;
  }

  char b[32];
  u8g2.setFont(F_BG);
  snprintf(b, sizeof(b), "%u%%", d.soc);
  u8g2.drawStr(2, 34, b);

  u8g2.setFont(F_TX);
  snprintf(b, sizeof(b), "%.2fV", d.packVoltage);
  rightStr(126, 22, b);
  snprintf(b, sizeof(b), "%+.1fA", d.currentA);
  rightStr(126, 33, b);

  u8g2.setFont(F_BD);
  snprintf(b, sizeof(b), "%.0fW", fabsf(d.packVoltage * d.currentA));
  u8g2.drawStr(2, 49, b);

  u8g2.setFont(F_SM);
  snprintf(b, sizeof(b), "T %.0f/%.0f MOS %.0f", d.t1, d.t2, d.tMos);
  u8g2.drawStr(0, 58, b);
  snprintf(b, sizeof(b), "d %umV  %uS%uP", (unsigned)d.deltaMv, d.mosCharge ? 1 : 0,
           d.mosDischarge ? 1 : 0);
  u8g2.drawStr(0, 64, b);
}

static void screenCells(const BmsData &d, int firstCell) {
  char b[24];
  int last = firstCell + 8;
  if (last > (int)d.cellCount) last = (int)d.cellCount;
  u8g2.setFont(F_SM);
  snprintf(b, sizeof(b), "CELLS %d-%d  avg %.3f d %umV", firstCell + 1, last,
           d.avgMv / 1000.0f, (unsigned)d.deltaMv);
  u8g2.drawStr(0, 7, b);
  u8g2.drawHLine(0, 9, 128);

  u8g2.setFont(F_TX);
  for (int i = 0; i < 8; i++) {
    int idx = firstCell + i;
    if (idx >= d.cellCount) break;
    int col = i / 4;
    int row = i % 4;
    int x = col ? 66 : 2;
    int y = 21 + row * 12;
    snprintf(b, sizeof(b), "%2d %u.%03u", idx + 1, d.cellMv[idx] / 1000, d.cellMv[idx] % 1000);
    u8g2.drawStr(x, y, b);
  }
}

static void screenTemps(const BmsData &d) {
  char b[32];
  u8g2.setFont(F_SM);
  u8g2.drawStr(0, 7, "TEMP / BALANCE / MOS");
  u8g2.drawHLine(0, 9, 128);
  u8g2.setFont(F_TX);

  snprintf(b, sizeof(b), "T1 %.1fC   T2 %.1fC", d.t1, d.t2);
  u8g2.drawStr(2, 21, b);
  snprintf(b, sizeof(b), "MOS %.1fC", d.tMos);
  u8g2.drawStr(2, 32, b);

  u8g2.setFont(F_SM);
  snprintf(b, sizeof(b), "BAL %+.3fA %s", d.balCurrentA, d.balActive ? "ON" : "off");
  u8g2.drawStr(0, 43, b);
  float mxV = 0, mnV = 0;
  if (d.maxCellNo >= 1 && d.maxCellNo <= d.cellCount) mxV = d.cellMv[d.maxCellNo - 1] / 1000.0f;
  if (d.minCellNo >= 1 && d.minCellNo <= d.cellCount) mnV = d.cellMv[d.minCellNo - 1] / 1000.0f;
  snprintf(b, sizeof(b), "MAX #%u %.3fV MIN #%u %.3fV", d.maxCellNo, mxV, d.minCellNo, mnV);
  u8g2.drawStr(0, 52, b);
  snprintf(b, sizeof(b), "d %umV  CHG %s  DSG %s", (unsigned)d.deltaMv, d.mosCharge ? "ON" : "off",
           d.mosDischarge ? "ON" : "off");
  u8g2.drawStr(0, 61, b);
}

static void screenInfo(const BmsDeviceInfo &info, const BmsData &d, const UiCtx &ctx, bool stale) {
  char b[40];
  u8g2.setFont(F_SM);
  u8g2.drawStr(0, 7, info.valid ? info.vendor : "device info n/a");
  u8g2.drawHLine(0, 9, 128);

  snprintf(b, sizeof(b), "HW %s  SW %s", info.hw, info.sw);
  u8g2.drawStr(0, 19, b);

  uint32_t up = info.uptimeS;
  snprintf(b, sizeof(b), "UP %lud %02luh %02lum", (unsigned long)(up / 86400),
           (unsigned long)((up % 86400) / 3600), (unsigned long)((up % 3600) / 60));
  u8g2.drawStr(0, 29, b);

  snprintf(b, sizeof(b), "CELLS %u  CYC %lu", (unsigned)d.cellCount, (unsigned long)d.cycles);
  u8g2.drawStr(0, 39, b);

  snprintf(b, sizeof(b), "RSSI %d  %s", ctx.rssi, stale ? "STALE" : "OK");
  u8g2.drawStr(0, 49, b);

  snprintf(b, sizeof(b), "F %lu  ERR %lu", (unsigned long)JkBms::frameCount(),
           (unsigned long)JkBms::frameErrorCount());
  u8g2.drawStr(0, 59, b);
}

static void drawDialog(bool confirm) {
  u8g2.drawFrame(6, 14, 116, 38);
  u8g2.setFont(F_SM);
  centerStr(26, "RESET LINK ?");

  const char *a = "CANCEL";
  const char *b = "OK";
  int aw = u8g2.getStrWidth(a);
  int bw = u8g2.getStrWidth(b);
  int ax = 20, bx = 84;
  if (!confirm) {
    u8g2.drawBox(ax - 3, 31, aw + 6, 11);
    u8g2.setDrawColor(0);
    u8g2.drawStr(ax, 40, a);
    u8g2.setDrawColor(1);
    u8g2.drawStr(bx, 40, b);
  } else {
    u8g2.drawStr(ax, 40, a);
    u8g2.drawBox(bx - 3, 31, bw + 6, 11);
    u8g2.setDrawColor(0);
    u8g2.drawStr(bx, 40, b);
    u8g2.setDrawColor(1);
  }
  u8g2.setFont(F_SM);
  centerStr(50, "press=switch hold3=ok");
}

void Ui::main(int screen, int cellScreens, const UiCtx &ctx) {
  BmsData d = JkBms::snapshot();
  BmsDeviceInfo info = JkBms::deviceInfo();
  bool stale = !ctx.connected || JkBms::lastFrameAgeMs() > 4000;

  u8g2.clearBuffer();

  if (screen == 0) {
    screenOverview(d, ctx, stale);
  } else if (screen >= 1 && screen <= cellScreens) {
    drawStatusBar(ctx.connected, ctx.rssi, stale);
    screenCells(d, (screen - 1) * 8);
  } else if (screen == cellScreens + 1) {
    drawStatusBar(ctx.connected, ctx.rssi, stale);
    screenTemps(d);
  } else {
    screenInfo(info, d, ctx, stale);
  }

  if (ctx.dlgOpen) drawDialog(ctx.dlgConfirm);
  else holdBar(ctx.heldMs, ctx.holdTargetMs);

  u8g2.sendBuffer();
}
