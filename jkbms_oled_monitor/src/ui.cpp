#include "ui.h"

#include <U8g2lib.h>
#include <Wire.h>
#include <mbedtls/base64.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cnfont.h"
#include "config.h"
#include "jklog.h"

#if OLED_SWITCH_SH1106
static U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
#else
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
#endif

// 数值：小字 6x13 / 粗体 7x13B；中文：cnfont.h 的 16px 点阵
#define F_NUM u8g2_font_6x13_tf
#define F_VAL u8g2_font_7x13B_tr

// 正文三行的顶边（16px 字身）
#define L1 16
#define L2 32
#define L3 48
#define BAR 0

// ---------------- 中文 + ASCII 混排 ----------------
// 字库 3759 条、按 cp 升序，用二分找。原来线性扫 291 条还行，
// 全量字库下每屏上百个字符 × 3759 次比较会把刷新拖到几十毫秒。
static const CnGlyph *findGlyph(uint32_t cp) {
  int lo = 0, hi = (int)CN_GLYPHS_COUNT - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    uint32_t v = CN_GLYPHS[mid].cp;
    if (v == cp) return &CN_GLYPHS[mid];
    if (v < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return nullptr;
}

// 取一个 UTF-8 码点，p 前移
static uint32_t utf8Next(const char *&p) {
  uint8_t c = (uint8_t)*p;
  if (c < 0x80) {
    p++;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && p[1]) {
    uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F);
    p += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
    uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    p += 3;
    return cp;
  }
  p++;
  return '?';
}

static int glyphAdv(uint32_t cp, bool bold) {
  if (cp < 0x80) return bold ? 7 : 6;
  const CnGlyph *g = findGlyph(cp);
  return g ? g->adv : (CN_FONT_H / 2);
}

static int strW(const char *s, bool bold) {
  int w = 0;
  while (*s) w += glyphAdv(utf8Next(s), bold);
  return w;
}

static void drawMix(int x, int yTop, const char *s, bool bold) {
  const int base = yTop + 13;  // 与 6x13 / 7x13 基线对齐
  char run[24];
  int n = 0;
  const char *p = s;
  while (*p) {
    const char *q = p;
    uint32_t cp = utf8Next(q);
    if (cp < 0x80) {
      run[n++] = (char)cp;
      if (n >= (int)sizeof(run) - 1) {
        run[n] = 0;
        u8g2.setFont(bold ? F_VAL : F_NUM);
        u8g2.drawStr(x, base, run);
        x += strW(run, bold);
        n = 0;
      }
    } else {
      if (n) {
        run[n] = 0;
        u8g2.setFont(bold ? F_VAL : F_NUM);
        u8g2.drawStr(x, base, run);
        x += strW(run, bold);
        n = 0;
      }
      const CnGlyph *g = findGlyph(cp);
      if (g) {
        u8g2.drawBitmap(x, yTop, (g->w + 7) / 8, CN_FONT_H, CN_BLOB + g->off);
        x += g->adv;
      } else {
        x += CN_FONT_H / 2;
      }
    }
    p = q;
  }
  if (n) {
    run[n] = 0;
    u8g2.setFont(bold ? F_VAL : F_NUM);
    u8g2.drawStr(x, base, run);
  }
}

static void txt(int x, int yTop, const char *s) { drawMix(x, yTop, s, false); }
static void txtB(int x, int yTop, const char *s) { drawMix(x, yTop, s, true); }
static void txtC(int yTop, const char *s) { drawMix((128 - strW(s, false)) / 2, yTop, s, false); }
static void txtR(int xRight, int yTop, const char *s) { drawMix(xRight - strW(s, false), yTop, s, false); }
static void txtBR(int xRight, int yTop, const char *s) { drawMix(xRight - strW(s, true), yTop, s, true); }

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
  txtC(L1, "极空电量表");
  char b[40];
  snprintf(b, sizeof(b), "v%s", FW_VERSION);
  txtC(L2, b);
  if (target && target[0]) {
    // 只显示 MAC 末段（22:33:44:55），整串太长且前后都一样
    size_t n = strlen(target);
    const char *p = (n > 11) ? target + n - 11 : target;
    snprintf(b, sizeof(b), "目标 %s", p);
  } else {
    snprintf(b, sizeof(b), "目标 未设置");
  }
  txtC(L3, b);
  u8g2.sendBuffer();
}

void Ui::scanning(int secLeft, int found) {
  u8g2.clearBuffer();
  char b[32];
  snprintf(b, sizeof(b), "正在搜索 %d秒", secLeft < 0 ? 0 : secLeft);
  txtC(L1, b);
  snprintf(b, sizeof(b), "已发现 %d台", found);
  txtC(L2, b);
  // 第三行原来固定写“请给保护板通电”，扫满 12 秒一动不动，看着像卡死
  txtC(L3, found > 0 ? "寻找保护板" : "轻按立即重搜");
  u8g2.sendBuffer();
}

void Ui::list(const ScanItem *items, int count, int jkCount, int sel) {
  u8g2.clearBuffer();
  char b[32];
  snprintf(b, sizeof(b), "极空%d台", jkCount);
  txt(0, BAR, b);
  txtR(126, BAR, "长按选中");
  u8g2.drawHLine(0, 15, 128);

  // 列表最后追加一行“重新搜索”（v0.12.3）：sel == count 表示选中它
  int totalRows = count + 1;
  int first = 0;
  if (sel >= 3) first = sel - 2;
  for (int i = 0; i < 3; i++) {
    int idx = first + i;
    if (idx >= totalRows) break;
    int y = 16 + i * 16;
    if (idx == sel) {
      u8g2.drawBox(0, y - 1, 128, 16);
      u8g2.setDrawColor(0);
    }
    if (idx == count) {
      txt(3, y, "重新搜索");
      u8g2.setDrawColor(1);
      continue;
    }
    const ScanItem &it = items[idx];
    // 名字常常是空的（极空的广播不一定带名字），一律显示 MAC，用户能对上手机 App
    u8g2.setFont(F_NUM);
    int base = y + 13;
    int x = 3;
    // 左侧 2px 竖条 = 判定为极空（不占字宽，选中反白时自动变黑条）
    if (it.isJk) u8g2.drawBox(0, y - 1, 2, 16);
    u8g2.drawStr(x, base, it.mac);
    int r = it.rssi < -99 ? -99 : it.rssi;
    snprintf(b, sizeof(b), "%d", r);
    u8g2.drawStr(128 - 6 * (int)strlen(b), base, b);
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

void Ui::noDevice(int total, int jkCount) {
  u8g2.clearBuffer();
  char b[32];
  if (total == 0) {
    txtC(L1, "没收到蓝牙");
    txtC(L2, "查供电 天线");
    txtC(L3, "2秒后自动重搜");
  } else if (jkCount == 0) {
    snprintf(b, sizeof(b), "扫到%d台", total);
    txtC(L1, b);
    txtC(L2, "都不是保护板");
    txtC(L3, "2秒后自动重搜");
  } else {
    txtC(L1, "没找到保护板");
    txtC(L2, "检查电量距离");
    txtC(L3, "2秒后自动重搜");
  }
  u8g2.sendBuffer();
}

void Ui::connecting(const char *mac, int attempt) {
  u8g2.clearBuffer();
  txtC(L1, "正在连接");
  txtC(L2, mac && mac[0] ? mac : "-");
  char b[32];
  snprintf(b, sizeof(b), "第%d次", attempt);
  txtC(L3, b);
  u8g2.sendBuffer();
}

void Ui::retry(const char *mac, int attempt, int inSec, bool weak) {
  u8g2.clearBuffer();
  txtC(L1, "连不上");
  txtC(L2, mac && mac[0] ? mac : "-");
  if (weak) {
    txtC(L3, "信号弱 靠近点");
  } else {
    char b[32];
    int err = JkBms::lastConnectError();
    if (err) snprintf(b, sizeof(b), "错%02X 再%d秒", err & 0xFF, inSec < 0 ? 0 : inSec);
    else snprintf(b, sizeof(b), "%d秒后重试", inSec < 0 ? 0 : inSec);
    txtC(L3, b);
  }
  (void)attempt;
  u8g2.sendBuffer();
}

void Ui::message(const char *l1, const char *l2) {
  u8g2.clearBuffer();
  txtC(L1, l1);
  txtC(L2, l2);
  u8g2.sendBuffer();
}

// 由 main.cpp 提供：最近是否收到过桥下发的网络心跳（#NET）。
// 用来在屏上直接告诉用户"现在这套链路通不通、能不能开始测"。
extern bool netLinkOk();
extern bool netEverSeen();
extern bool g_edgeTest;
extern int msgRemainS();

static void drawStatusBar(bool connected, int rssi, bool stale) {
  char b[16];
  if (connected) {
    txt(0, BAR, "已连接");
    snprintf(b, sizeof(b), "%d", rssi);
    txt(strW("已连接", false) + 2, BAR, b);
    // 右上角的意义是"屏幕上这些数是不是活的"，不是网络。
    // 之前被"网OK/网断"顶掉过一版，用户一眼扫过去以为设备坏了，故改回。
    txtR(126, BAR, stale ? "延时" : "实时");
  } else {
    txt(0, BAR, "未连接");
    txtR(126, BAR, "等待");
  }
  u8g2.drawHLine(0, 15, 128);
}

// ======== 首页（总览）v0.11.6 H3 版式 ========
// 顶：信号条(左上) + 状态 放电/充电/静置 + 实时｜左：矮闪电｜中：大功率 + 电流/电压 + 安时比
// 右：功率柱（只画实格，自动量程）
#define F_BIG u8g2_font_logisoso24_tf   // 大号数字：字高 24px、字宽 15px（"1150W" 刚好放得下）

#define PB_SEGS 12
#define PB_SEGH 3
#define PB_GAP  1
#define PB_X    116
#define PB_W    9
#define PB_Y    17
#define PB_H    (PB_SEGS * PB_SEGH + (PB_SEGS - 1) * PB_GAP)   // 47

static uint16_t s_scaleW = 1000;   // 功率柱当前满量程（W），自动升降
static uint32_t s_scaleMs = 0;     // 上次换量程的时刻
static float s_barPos = 0;         // 柱子当前高度（0..1），向目标平滑逼近

// 左侧闪电图标：按 mockup 的 7 个顶点做扫描线填充（矮版：y 20..54）
static void drawBolt() {
  static const int8_t px[7] = {13, 2, 10, 5, 22, 13, 20};
  static const int8_t py[7] = {20, 37, 37, 54, 34, 34, 20};
  for (int y = 20; y <= 54; y++) {
    int xs[8];
    int n = 0;
    for (int i = 0; i < 7; i++) {
      int j = (i + 1) % 7;
      int y0 = py[i], y1 = py[j];
      if (y0 == y1) continue;
      int lo = (y0 < y1) ? y0 : y1;
      int hi = (y0 < y1) ? y1 : y0;
      if (y >= lo && y < hi) {                     // 半开区间：顶点不重复计
        int x = px[i] + (px[j] - px[i]) * (y - y0) / (y1 - y0);
        if (n < 8) xs[n++] = x;
      }
    }
    if (n < 2) continue;
    for (int a = 0; a < n; a++)                    // 2~4 个交点，冒泡排序
      for (int b = a + 1; b < n; b++)
        if (xs[b] < xs[a]) { int t = xs[a]; xs[a] = xs[b]; xs[b] = t; }
    for (int k = 0; k + 1 < n; k += 2)
      if (xs[k + 1] >= xs[k]) u8g2.drawHLine(xs[k], y, xs[k + 1] - xs[k] + 1);
  }
}

// 左上角 4 格蓝牙信号条：x 2..17，底边 y=14；亮格实心、暗格空心
static void drawSignal(int level) {
  static const uint8_t h[4] = {4, 7, 10, 13};
  for (int i = 0; i < 4; i++) {
    int x = 2 + i * 4;
    int yt = 14 - h[i] + 1;
    if (i < level) u8g2.drawBox(x, yt, 3, h[i]);
    else u8g2.drawFrame(x, yt, 3, h[i]);
  }
}

// rssi -> 格数：≥-55 4 格；-56..-65 3 格；-66..-75 2 格；更弱 1 格
static int signalLevel(int8_t rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -65) return 3;
  if (rssi >= -75) return 2;
  return 1;
}

static void drawPowerBar(float frac) {
  int lit = (int)(frac * PB_SEGS + 0.0001f);
  for (int i = 0; i < lit && i < PB_SEGS; i++) {   // 只画实格，空心格不画
    int yb = PB_Y + PB_H - 1 - i * (PB_SEGH + PB_GAP);
    int yt = yb - PB_SEGH + 1;
    u8g2.drawBox(PB_X, yt, PB_W, PB_SEGH);
  }
}

static void screenOverview(const BmsData &d, const UiCtx &ctx, bool stale) {
  char b[32];
  // 顶行：信号条(左上) + 状态（按电流正负自动切） + 数据新鲜度
  // 电流 < -0.3A = 放电；> +0.3A = 充电；中间 = 静置（避免静置时读数抖动来回跳）
  const char *st;
  if (!ctx.connected) st = "未连接";
  else if (d.currentA <= -0.3f) st = "放电";
  else if (d.currentA >= 0.3f) st = "充电";
  else st = "静置";
  if (ctx.connected) drawSignal(signalLevel(ctx.rssi));
  txt(21, 0, st);
  txtR(126, 0, !ctx.connected ? "等待" : (stale ? "延时" : "实时"));

  if (stale && d.valid) {
    // 数据不再新鲜时绝不显示旧数值：昨天剩下的 12.5Ah 冒充今天实时电量，
    // 比读错字段更危险——用户会以为还有电，实际半路就没。
    txtC(L2, "数据超时");
    snprintf(b, sizeof(b), "%lu 秒未更新", (unsigned long)(JkBms::lastFrameAgeMs() / 1000));
    txtC(L3, b);
    return;
  }
  if (!d.valid) {
    txtC(L2, "等数据");
    // 第三行放探测摘要（如 P1N w1/1 rx0）：连上但收不到数时，一眼能看出试过哪种组合
    const char *pl = JkBms::probeLine();
    if (pl && pl[0]) txtC(L3, pl);
    return;
  }

  uint32_t now = millis();

  // 左：矮闪电
  drawBolt();

  // 中：大功率数字（基线 y=41 → 字身 17..41）
  int pw = (int)(d.powerW + 0.5f);
  snprintf(b, sizeof(b), "%d", pw);
  u8g2.setFont(F_BIG);
  u8g2.drawStr(30, 41, b);
  int wn = u8g2.getStrWidth(b);
  u8g2.setFont(F_VAL);
  u8g2.drawStr(30 + wn + 1, 41, "W");

  // 电流（带符号）+ 电压
  snprintf(b, sizeof(b), "%+.2fA", d.currentA);
  txtB(30, 39, b);
  int cw = strW(b, true);
  snprintf(b, sizeof(b), "%.2fV", d.packVoltage);
  txt(30 + cw + 4, 39, b);

  // 安时比：当前 / 额定（额定来自保护板配置帧，没读到就 --），后面跟 SOC 百分比（老样式 87%）
  if (d.capNominalAh > 0.1f) {
    snprintf(b, sizeof(b), "%.1f/%.1fAh", d.capRemainAh, d.capNominalAh);
    txt(30, 50, b);
    int aw = strW(b, false);
    snprintf(b, sizeof(b), "%u%%", (unsigned)d.soc);
    txt(30 + aw + 2, 50, b);
  } else {
    // 额定容量没读到（配置帧没来）就连百分号也不显示：--/--Ah 87% 看着不合理
    txt(30, 50, "--/--Ah");
  }

  // 右：功率柱 —— 自动量程：超过量程立刻抬到 500W 的整数倍；回落时每 2 秒降一档，最低 1000W
  uint16_t want = 1000;
  if (d.powerW > (float)want) {
    int steps = (int)((d.powerW + 499.0f) / 500.0f);
    int w2 = steps * 500;
    want = (w2 > 60000) ? 60000 : (uint16_t)w2;
  }
  if (want > s_scaleW) {
    s_scaleW = want;
    s_scaleMs = now;
  } else if (want < s_scaleW && now - s_scaleMs >= 2000) {
    s_scaleW = (uint16_t)(s_scaleW - 500);
    if (s_scaleW < want) s_scaleW = want;
    if (s_scaleW < 1000) s_scaleW = 1000;
    s_scaleMs = now;
  }
  float target = d.powerW / (float)s_scaleW;
  if (target > 1) target = 1;
  s_barPos += (target - s_barPos) * 0.45f;     // 5Hz 刷新，每帧逼近 45%
  if (fabsf(target - s_barPos) < 0.01f) s_barPos = target;
  drawPowerBar(s_barPos);
}

static void screenCells(const BmsData &d, int firstCell) {
  char b[24];
  int last = firstCell + 6;
  if (last > (int)d.cellCount) last = (int)d.cellCount;
  txt(0, BAR, "单体");
  snprintf(b, sizeof(b), "%d-%d", firstCell + 1, last);
  txt(32, BAR, b);
  snprintf(b, sizeof(b), "均%.3fV", d.avgMv / 1000.0f);
  txtR(126, BAR, b);
  u8g2.drawHLine(0, 15, 128);

  for (int i = 0; i < 6; i++) {
    int idx = firstCell + i;
    if (idx >= d.cellCount) break;
    int col = i / 3;
    int row = i % 3;
    int x0 = col ? 68 : 2;
    int yTop = 17 + row * 16;
    snprintf(b, sizeof(b), "%2d %u.%03u", idx + 1, d.cellMv[idx] / 1000, d.cellMv[idx] % 1000);
    txt(x0, yTop, b);
  }
}

static void screenTemps(const BmsData &d) {
  char b[40];
  txtC(BAR, "温度与开关");
  u8g2.drawHLine(0, 15, 128);

  // 只留一路温度（off 164，与 APP 一致）。另外两路偏移没定位，
  // 显示的是 25.5/35.4 这种假数，宁可撤掉也不给人错信息。
  txt(0, L1, "温度");
  snprintf(b, sizeof(b), "%.1fC", d.t1);
  txtB(34, L1, b);
  snprintf(b, sizeof(b), "均衡%+.3fA", d.balCurrentA);
  txtR(126, L1, b);

  txt(0, L2, "压差");
  snprintf(b, sizeof(b), "%umV", (unsigned)d.deltaMv);
  txtB(34, L2, b);

  txt(0, L3, "充");
  txt(20, L3, d.mosCharge ? "开" : "关");
  txt(64, L3, "放");
  txt(84, L3, d.mosDischarge ? "开" : "关");
}

static void screenInfo(const BmsDeviceInfo &info, const BmsData &d, const UiCtx &ctx, bool stale) {
  (void)stale;
  (void)ctx;
  char b[40];
  txt(0, BAR, "设备");
  txtR(126, BAR, info.valid && info.vendor[0] ? info.vendor : "-");
  u8g2.drawHLine(0, 15, 128);

  txt(0, L1, "硬件");
  snprintf(b, sizeof(b), "%s", info.valid ? info.hw : "-");
  txt(34, L1, b);
  txt(70, L1, "软件");
  snprintf(b, sizeof(b), "%s", info.valid ? info.sw : "-");
  txt(102, L1, b);

  uint32_t up = info.uptimeS;
  txt(0, L2, "运行");
  snprintf(b, sizeof(b), "%lud %02luh", (unsigned long)(up / 86400), (unsigned long)((up % 86400) / 3600));
  txt(34, L2, b);

  txt(0, L3, "串数");
  snprintf(b, sizeof(b), "%u", (unsigned)d.cellCount);
  txt(34, L3, b);
  txt(56, L3, "循环");
  snprintf(b, sizeof(b), "%lu", (unsigned long)d.cycles);
  txt(88, L3, b);
}

void Ui::resetDialog(bool confirm) {
  // 先把底下的内容擦掉，否则会和对话框叠在一起
  u8g2.setDrawColor(0);
  u8g2.drawBox(0, 2, 128, 62);
  u8g2.setDrawColor(1);

  u8g2.drawFrame(2, 4, 124, 42);
  txtC(6, "重置连接?");

  const char *a = "取消";
  const char *b = "确定";
  int aw = strW(a, false);
  int bw = strW(b, false);
  int ax = 20, bx = 80;
  if (!confirm) {
    u8g2.drawBox(ax - 6, 26, aw + 12, 18);
    u8g2.setDrawColor(0);
    txt(ax, 26, a);
    u8g2.setDrawColor(1);
    txt(bx, 26, b);
  } else {
    txt(ax, 26, a);
    u8g2.drawBox(bx - 6, 26, bw + 12, 18);
    u8g2.setDrawColor(0);
    txt(bx, 26, b);
    u8g2.setDrawColor(1);
  }
  txtC(48, "轻按切换 长按定");
  u8g2.sendBuffer();  // 框是独立调用的，必须自己把画面送出去，否则屏幕停在上一个画面
}

// ================= 密码输入页（v0.12.0）=================
// 布局（128×64）：
//   y 0..15    标题「蓝牙密码」
//   y 18..39   6 个格子：18 宽 × 22 高，间隙 3，起点 x=2（2+5*21+18=125）
//   y 45..60   底部提示
// 光标格 = 实心反白（字挖黑）；还没输入的空格 = 只有边框没有数字。
void Ui::pinEntry(const PinView &v) {
  u8g2.clearBuffer();
  txtC(0, "蓝牙密码");
  for (int i = 0; i < 6; i++) {
    int x = 2 + i * 21;
    bool cur = (i == (int)v.cur);
    bool has = (v.digit[i] >= 0);
    char b[2] = {0, 0};
    if (has) b[0] = (char)('0' + v.digit[i]);
    if (cur) {
      u8g2.drawBox(x, 18, 18, 22);
      if (has) {
        u8g2.setDrawColor(0);
        u8g2.setFont(F_VAL);
        u8g2.drawStr(x + 5, 35, b);
        u8g2.setDrawColor(1);
      }
    } else {
      u8g2.drawFrame(x, 18, 18, 22);
      if (has) {
        u8g2.setFont(F_VAL);
        u8g2.drawStr(x + 5, 35, b);
      }
    }
  }
  if (!v.dlg) {
    txtC(45, "短按改数 长按确认");
    u8g2.sendBuffer();
    return;
  }
  // 确认框：盖掉底下的格子（与重置框同一版式）
  u8g2.setDrawColor(0);
  u8g2.drawBox(0, 2, 128, 62);
  u8g2.setDrawColor(1);
  u8g2.drawFrame(2, 4, 124, 42);
  char t[8];
  int n = 0;
  for (int i = 0; i < 6 && v.digit[i] >= 0; i++) t[n++] = (char)('0' + v.digit[i]);
  t[n] = 0;
  char line[32];
  snprintf(line, sizeof(line), "提交密码 %s?", t);
  txtC(6, line);
  const char *a = "提交";
  const char *b = "继续";
  int aw = strW(a, false);
  int bw = strW(b, false);
  int ax = 20, bx = 80;
  if (v.submitSel) {
    u8g2.drawBox(ax - 6, 26, aw + 12, 18);
    u8g2.setDrawColor(0);
    txt(ax, 26, a);
    u8g2.setDrawColor(1);
    txt(bx, 26, b);
  } else {
    txt(ax, 26, a);
    u8g2.drawBox(bx - 6, 26, bw + 12, 18);
    u8g2.setDrawColor(0);
    txt(bx, 26, b);
    u8g2.setDrawColor(1);
  }
  txtC(48, "轻按切换 长按定");
  u8g2.sendBuffer();
}

void Ui::pinMessage(const char *l1, const char *l2) {
  u8g2.clearBuffer();
  txtC(14, l1);
  if (l2 && l2[0]) txtC(36, l2);
  u8g2.sendBuffer();
}

// 诊断页：不依赖连接成功，扫到什么就显示什么，用来判断是空口问题还是过滤问题
static void screenDiag(const BmsData &d, const UiCtx &ctx, bool stale) {
  (void)d;
  (void)stale;
  char b[40];
  txtC(BAR, "诊断");
  u8g2.drawHLine(0, 15, 128);

  snprintf(b, sizeof(b), "蓝牙%d台 极空%d", JkBms::scanCount(), JkBms::scanJkCount());
  txt(0, L1, b);

  // 串口桥的状态只在这里显示，不占状态栏：平时没人看它，出了事才来这页查。
  if (netEverSeen()) txtR(126, L1, netLinkOk() ? "桥通" : "桥断");

  snprintf(b, sizeof(b), "广播包 %lu", (unsigned long)JkBms::scanAdvCount());
  txt(0, L2, b);

  if (ctx.connected) {
    snprintf(b, sizeof(b), "服务%d 特征%d", JkBms::serviceCount(), JkBms::charCount());
    txt(0, L3, b);
    snprintf(b, sizeof(b), "%d", ctx.rssi);
    txtBR(126, L2, b);
  } else {
    snprintf(b, sizeof(b), "帧%lu 错%lu", (unsigned long)JkBms::frameCount(),
             (unsigned long)JkBms::frameErrorCount());
    txt(0, L3, b);
  }
}

// 按像素宽度折行：从 s 里切出能放进 maxW 的前半段，剩下给 out2。
// 单色屏 128 宽，中文 15px 一个字，8 个字就是 120——再长必须折行，
// 硬塞进一行只会被屏幕右边裁掉，看起来像"输出了乱码"。
static void splitByWidth(const char *s, int maxW, char *out1, char *out2) {
  int w = 0;
  const char *p = s;
  const char *cut = s;
  while (*p) {
    const char *q = p;
    uint32_t cp = utf8Next(q);
    int gw = glyphAdv(cp, false);
    if (w + gw > maxW) break;
    w += gw;
    p = q;
    cut = q;
  }
  size_t n = (size_t)(cut - s);
  if (n > 95) n = 95;
  memcpy(out1, s, n);
  out1[n] = 0;
  // 后半段也按宽度截一次，保证不越界
  const char *r = cut;
  int w2 = 0;
  const char *cut2 = cut;
  while (*r) {
    const char *q = r;
    uint32_t cp = utf8Next(q);
    int gw = glyphAdv(cp, false);
    if (w2 + gw > maxW) break;
    w2 += gw;
    r = q;
    cut2 = q;
  }
  size_t m = (size_t)(cut2 - cut);
  if (m > 95) m = 95;
  memcpy(out2, cut, m);
  out2[m] = 0;
}

// 远程喊话覆盖层：任何状态都优先画它——扫描、连接中、重试、运行页全部让位。
// 原来这段只写在 Ui::main() 里，结果"蓝牙没连上"时喊话永远显示不出来，
// 而那正是最需要用屏幕联络的时候（人站在车边等我发指令）。
bool Ui::msgOverlay() {
  // 边缘自检页：故意把框线画在最外一圈，肉眼判断可视区和列偏移。
  // 截图看这个页面是没用的——截的是显存，偏移发生在显存到面板之间。
  if (g_edgeTest) {
    u8g2.clearBuffer();
    u8g2.drawFrame(0, 0, 128, 64);          // 最外一圈
    for (int i = 0; i < 3; i++) {           // 左右刻度，越靠边越能看出被切
      int y = 12 + i * 20;
      u8g2.drawLine(0, y, 7, y);
      u8g2.drawLine(127, y, 120, y);
    }
    u8g2.drawBox(0, 0, 3, 3);               // 四角实心块
    u8g2.drawBox(125, 0, 3, 3);
    u8g2.drawBox(0, 61, 3, 3);
    u8g2.drawBox(125, 61, 3, 3);
    txtC(24, "边缘自检");
    txtC(42, "看四角是否全");
    u8g2.sendBuffer();
    return true;
  }
  const char *m1 = msgLine1();
  if (!m1 || !m1[0]) return false;
  const bool blink = ((msgAgeMs() / 500) % 2) == 0;
  u8g2.clearBuffer();
  // 外框一律内缩 2px。贴边画时右边那一列在实物屏上会被玻璃/外壳咬掉一截，
  // 看着像"框超出屏幕了"。留 2px 白边，就算控制器有 2px 列偏移也还在可视区内。
  u8g2.drawFrame(2, 2, 124, 60);
  u8g2.drawFrame(3, 3, 122, 58);
  if (blink) u8g2.drawFrame(5, 5, 118, 54);

  char l1[96], l2[96];
  const char *a = m1;
  const char *b = msgLine2();
  // 单行话术太长就自动折成两行。切点取总宽的一半，而不是"塞满第一行"——
  // 否则 10 个字会折成 8+2，第二行孤零零一个字，看着像出了错。
  const int tw = strW(m1, false);
  if ((!b || !b[0]) && tw > 122) {
    int half = tw / 2 + 8;
    if (half > 122) half = 122;
    splitByWidth(m1, half, l1, l2);
    a = l1;
    b = l2;
  }
  const bool two = (b && b[0]);
  // 13/29/45：每行 15px，45+15=60，落在外框下沿(61)之内且不压线。
  txtC(two ? 13 : 21, a);
  if (two) txtC(29, b);
  // 第三行带上剩余秒数，让人知道它不会突然消失。
  char close[24];
  int rs = msgRemainS();
  if (rs > 0) snprintf(close, sizeof(close), "按一下关 %ds", rs);
  else strcpy(close, "按一下关闭");
  txtC(45, close);
  u8g2.sendBuffer();
  return true;
}

// 截屏期间禁止重绘。dumpScreen 要花 1 秒多（9 片 + 两次 500ms 排空），
// 这期间主循环还在按 200ms 刷 render，会把 buffer 改掉——结果 9 片来自不同帧，
// 拼出来的图缺块、错位、内容对不上。喊话页每半秒闪一次，最容易撞上，所以以前
// 在弹窗上截屏经常"少半张"。
bool g_dumping = false;

// 截屏：显存 1024 字节 → base64（1368 字符）→ 按 168 字符一行分 8 行发出。
// 之前是 hex 每行 64 字节、共 16 行、无间隔，实测走串口桥时 3 次只收到 2 行，
// 全被丢光——桥扛不住这种突发。现在换 base64（字符数少 33%）并加 80ms 行间隔。
// 截屏改成两段式：Start 抓一帧存成 base64 就返回，Poll 每次只发一片。
//
// 原来是一个函数里连着发 9 片、中间 delay，看着才一两秒，实测在实物屏上要跑
// 二十多秒（每片之间隔着 2~4 秒）——主循环二十多秒不返回，5 秒的看门狗直接把
// 板子复位。结果就是"一截屏就重启"，而且重启前的半张图还缺块，看起来像桥丢数据，
// 查了很久才发现是复位。现在每轮主循环发一片，天然喂狗，屏幕最多卡两秒。
static char s_b64[1500];
static size_t s_b64Len = 0;
static size_t s_b64Pos = 0;
static uint32_t s_nextAt = 0;
static uint32_t s_dumpAt = 0;

void Ui::dumpScreenStart() {
  const uint8_t *b = u8g2.getBufferPtr();
  size_t olen = 0;
  s_b64Len = 0;
  s_b64Pos = 0;
  s_nextAt = 0;
  s_dumpAt = millis();
  g_dumping = true;   // 抓帧之后画面冻住，保证 9 片来自同一帧
  int rc = mbedtls_base64_encode((unsigned char *)s_b64, sizeof(s_b64), &olen, b, 1024);
  if (rc != 0 || olen == 0) {
    g_dumping = false;
    jkLogLine("[SCR]ERR");
    return;
  }
  s_b64Len = olen;
  jkLogf("[SCR]LEN %u\n", (unsigned)olen);
}

void Ui::dumpPoll() {
  if (!g_dumping) return;
  // 兜底解冻。正常 9 片只要 2.3 秒；一旦中途被蓝牙连接阻塞、或编码失败把
  // s_b64Len 清成 0，原来的 `if (!g_dumping || s_b64Len == 0) return;` 会永远
  // return 而 g_dumping 一直是 true，render() 从此不画——实测屏停在
  // "正在连接 第6次" 一动不动，看着像死机。这里强制解冻。
  if (s_b64Len == 0 || millis() - s_dumpAt > 8000) {
    g_dumping = false;
    s_b64Len = 0;
    jkLogLine("[SCR]TIMEOUT 强制解冻");
    return;
  }
  // 片间间隔必须自己控：主循环一圈只要几毫秒，不控的话 9 片会在 50ms 内全灌进去，
  // 桥的缓冲瞬间爆掉，一片都出不来（实测成功率掉到 3/10）。
  if (millis() < s_nextAt) return;
  const int CHUNK = 168;   // 4 的倍数，不破坏 base64 分组
  if (s_b64Pos >= s_b64Len) {
    jkLogLine("[SCR]END");
    g_dumping = false;
    s_b64Len = 0;
    return;
  }
  size_t n = (s_b64Len - s_b64Pos) < (size_t)CHUNK ? (s_b64Len - s_b64Pos) : (size_t)CHUNK;
  char line[200];
  int pre = snprintf(line, sizeof(line), "[SCR]%03u ", (unsigned)s_b64Pos);
  memcpy(line + pre, s_b64 + s_b64Pos, n);
  line[pre + n] = 0;
  jkLogLine(line);
  s_b64Pos += n;
  s_nextAt = millis() + 260;
}

void Ui::main(int screen, int cellScreens, const UiCtx &ctx) {
  BmsData d = JkBms::snapshot();
  BmsDeviceInfo info = JkBms::deviceInfo();
  bool stale = (!ctx.connected || JkBms::lastFrameAgeMs() > 10000) && d.valid;

  // 远程喊话优先级最高：盖住一切，边闪边显示，远处也能一眼看到。
  if (msgOverlay()) return;

  u8g2.clearBuffer();

  if (screen == 0) {
    screenOverview(d, ctx, stale);
  } else if (screen >= 1 && screen <= cellScreens) {
    screenCells(d, (screen - 1) * 6);
  } else if (screen == cellScreens + 1) {
    screenTemps(d);
  } else if (screen == cellScreens + 2) {
    screenInfo(info, d, ctx, stale);
  } else {
    screenDiag(d, ctx, stale);
  }

  if (ctx.dlgOpen) resetDialog(ctx.dlgConfirm);
  else holdBar(ctx.heldMs, ctx.holdTargetMs);

  u8g2.sendBuffer();
}
