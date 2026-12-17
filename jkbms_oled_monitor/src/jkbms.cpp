#include "jkbms.h"

#include "jklog.h"
#define private public          // 诊断用：读 BLEClient::m_lastErr（连接失败时的 NimBLE 错误码，无公开 getter）
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <BLEDevice.h>
#include <BLERemoteCharacteristic.h>
#include <BLERemoteDescriptor.h>
#include <BLERemoteService.h>
#include <BLEScan.h>
#include <BLESecurity.h>
#undef private
#include <string.h>

// 底层 GATT：库的 subscribe() 拿不到 CCCD 时，我们按句柄自己写。
extern "C" {
#include <host/ble_hs.h>
}

#include "config.h"
#include "logbuf.h"

// ---------------- 内部状态 ----------------
// 用 ESP32 自带的 Bluedroid 协议栈（BLE/BLEDevice.h）。
// 之前用的 NimBLE-Arduino 2.x 在这块 C3 上扫描正常、但 connect 一律
// 14ms 内失败（status=13），换 Bluedroid 后连接请求能正常发到空中。
static volatile int s_cccdResult = -1;
static int cccdWriteCb(uint16_t conn, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
  s_cccdResult = (e ? e->status : -1);
  return 0;
}

static BLEClient *s_client = nullptr;
static BLERemoteCharacteristic *s_chr = nullptr;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static BmsData s_data;
static BmsDeviceInfo s_info;
static uint32_t s_frames = 0;
static uint32_t s_ferr = 0;
static uint32_t s_lastFrameMs = 0;
static uint32_t s_lastReqMs = 0;
static uint32_t s_lastDevReqMs = 0;
static bool s_warnedShift = false;

static uint8_t s_buf[FRAME_LEN];
static size_t s_len = 0;

static ScanItem s_items[MAX_SCAN_ITEMS];
static int s_itemCount = 0;
static int s_jkCount = 0;
static uint32_t s_advCount = 0;

// ---------------- 小工具 ----------------
static inline uint16_t rd16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t rdi32(const uint8_t *p) { return (int32_t)rd32(p); }

static void copyAscii(const uint8_t *src, int len, char *dst, size_t dstLen) {
  int n = 0;
  for (int i = 0; i < len && n < (int)dstLen - 1; i++) {
    uint8_t c = src[i];
    if (c >= 0x20 && c < 0x7F) {
      dst[n++] = (char)c;
    } else if (c == 0) {
      break;
    }
  }
  dst[n] = 0;
  // 去掉尾部空格
  while (n > 0 && dst[n - 1] == ' ') dst[--n] = 0;
}

static bool isAsciiRun(const uint8_t *p, int len) {
  int printable = 0;
  for (int i = 0; i < len; i++) {
    if (p[i] >= 0x20 && p[i] < 0x7F) printable++;
  }
  return printable >= len * 3 / 4;
}

// ---------------- 帧内偏移 ----------------
// 极空 JK02 实时帧（byte[4]=0x02）是定长 300 字节，各字段位置固定。
// 24 串机型用 24 个单体槽位；32 串机型（byte[4]=0x03）单体区多 16 字节，
// 后面的字段整体后移 16。下面这组基准值来自 24 槽布局，如与你板子固件不符，
// 只需改 makeLayout() 里的数字（串口日志会打印原始帧，能直接对出来）。
struct Layout {
  int cells;
  float tvScale;   // 总压单位：0.001V 或 0.01V
  int avg, delta, maxc, minc, res, tv, pw, cur;
  float curScale;  // 电流单位：0.001（i32 老布局）或 0.01（i16，BD 帧）
  bool curI16;     // true=2 字节 i16（BD 帧）；false=4 字节 i32（老布局）
  int t1, t2, tmos, warn, bcur, bact, soc;
  int capr, capn, cyc, cycc, mchg, mdsg, balact;
};

static Layout makeLayout(int shift, int cells) {
  Layout l;
  l.cells = cells;
  l.tvScale = 0.001f;
  l.avg = 58 + shift;
  l.delta = 60 + shift;
  l.maxc = 62 + shift;
  l.minc = 63 + shift;
  l.res = 64 + shift;
  l.tv = 118 + shift;
  l.pw = 122 + shift;
  l.cur = 126 + shift;
  l.curScale = 0.001f;
  l.curI16 = false;
  l.t1 = 130 + shift;
  l.t2 = 132 + shift;
  l.tmos = 134 + shift;
  l.warn = 136 + shift;
  l.bcur = 138 + shift;
  l.bact = 140 + shift;
  l.soc = 141 + shift;
  l.capr = 142 + shift;
  l.capn = 146 + shift;
  l.cyc = 150 + shift;
  l.cycc = 154 + shift;
  l.mchg = 166 + shift;
  l.mdsg = 167 + shift;
  l.balact = 191 + shift;
  return l;
}

// BD 系列（实测 JK_BD6A24S4PD / hw=20H / sw=20.11）的真实布局。
// 这份不是从别处抄的表，是拿 300 字节真帧逐字节对出来的：
//   单体   6..53     每 2 字节 mV
//   平均   74        3327mV
//   压差   76        2mV
//   总压   234       u16，单位 0.01V（5322 -> 53.22V）
//   T1     198       i16 0.1℃（257 -> 25.7）
//   T2     214       i16 0.1℃（256 -> 25.6）
//   MOS    196       i16 0.1℃（353 -> 35.3）
//   SOC    173       u8（63 -> 63%），与 APP 的 63% 一致
//   电流   158       i16 0.01A，负=放电 正=充电（拧转把时 -10.25 / -3.41 / -7.52 / -7.17A，逐帧在变）
//   功率   154       u32 0.01W（54455 -> 544.55W，正好 = 53.127V × 10.25A，与电流互校）
//   220 不是电流：拧转把时它固定 8547、静置固定 1，整个带载期间一个数都不变（冻结值）。
//       之前把它当 i32 0.001A 读出 "8.55A"，是假读数；真实电流靠 154/158 这对互校确认。
//   剩余容量 由 SOC×额定容量算：63%×15Ah=9.45Ah，APP 显示 9.4Ah
//   注意 178/190 处的 12482/83 是恒定的静态值（上次满充记录），不是实时量，
//   之前当成剩余容量和 SOC 用，导致屏上一直显示 12.48Ah/83%，与 APP 差 3Ah。
//   温度   164       i16 0.1℃（82 -> 8.2℃，APP 8.6℃）
static Layout makeLayoutBD() {
  Layout l;
  l.cells = 24;
  l.tvScale = 0.01f;
  l.avg = 74;
  l.delta = 76;
  l.maxc = 78;
  l.minc = 79;
  l.res = 80;
  l.tv = 234;
  l.pw = 154;      // u32 0.01W（暂未上屏，留作核对）
  l.cur = 158;
  // 0.11.9：用户要求小数点左移一位（按 ÷10 显示）。原来是 0.01f（与 154 功率字段实测互校一致）。
  l.curScale = 0.001f;
  l.curI16 = true;
  l.t1 = 164;
  l.t2 = 214;
  l.tmos = 196;
  l.warn = 212;
  l.bcur = 200;
  l.bact = 202;
  l.soc = 173;
  l.capr = 178;   // u16 0.001Ah（12482 -> 12.48Ah）
  l.capn = 188;   // BD 帧里没有额定值，实际用 0x01 配置帧 off50=15000
  l.cyc = 246;
  l.cycc = 250;
  l.mchg = 210;
  l.mdsg = 211;
  l.balact = 190;
  return l;
}

// ---------------- 解析 ----------------
static float s_capNomAh = 0;   // 额定容量，从 0x01 配置帧 off=50 取（15000 -> 15Ah）
static void parseCell(const uint8_t *f, const Layout &l, BmsData &d) {
  d.cellCount = 0;
  for (int i = 0; i < l.cells && i < MAX_CELLS; i++) {
    uint16_t mv = rd16(f + 6 + i * 2);
    d.cellMv[i] = mv;
    if (mv > 300 && mv < 5000) d.cellCount = i + 1;
  }
  for (int i = d.cellCount; i < MAX_CELLS; i++) d.cellMv[i] = 0;

  uint32_t sum = 0;
  uint16_t mn = 0xFFFF, mx = 0;
  uint8_t mnNo = 0, mxNo = 0;
  for (int i = 0; i < d.cellCount; i++) {
    uint16_t v = d.cellMv[i];
    sum += v;
    if (v < mn) {
      mn = v;
      mnNo = i + 1;
    }
    if (v > mx) {
      mx = v;
      mxNo = i + 1;
    }
  }
  d.packVoltage = sum / 1000.0f;
  d.avgMv = d.cellCount ? (uint16_t)(sum / d.cellCount) : 0;
  d.deltaMv = (d.cellCount > 1) ? (uint16_t)(mx - mn) : 0;
  d.minCellNo = mnNo;
  d.maxCellNo = mxNo;

  d.rawTotalVoltage = rd16(f + l.tv) * l.tvScale;
  // 兜底：单位猜错时，用单体求和反推一次
  if (d.packVoltage > 1.0f && d.rawTotalVoltage < d.packVoltage * 0.5f) {
    d.rawTotalVoltage = rd16(f + l.tv) * 0.01f;
  }

  d.currentA = (l.curI16 ? (float)(int16_t)rd16(f + l.cur) : (float)rdi32(f + l.cur)) * l.curScale;
  // 功率：直接用 总压×电流，不依赖帧里 154 那个字段的符号约定（和 154 实核对过：53.127×10.25=544.55W）
  d.powerW = fabsf(d.packVoltage * d.currentA);
  d.t1 = rd16(f + l.t1) / 10.0f;
  d.t2 = rd16(f + l.t2) / 10.0f;
  d.tMos = rd16(f + l.tmos) / 10.0f;
  d.warn = rd16(f + l.warn);
  d.balCurrentA = (int16_t)rd16(f + l.bcur) / 1000.0f;
  d.balActive = f[l.balact] != 0;

  uint8_t soc = f[l.soc];
  if (soc > 100) {
    // 偏移不对的典型症状：随手兜底，同时串口报警
    if (!s_warnedShift) {
      s_warnedShift = true;
      jkLogf("[JK] WARN soc=%u 超出 0..100，字段偏移可能不匹配本机固件\n", soc);
    }
    soc = 100;
  }
  d.soc = soc;

  // 剩余容量：帧里没有直接给 Ah（178 那个 12482 是静态记录），
// 但 SOC 和额定容量都可靠，乘出来就是。63%×15Ah=9.45Ah，与 APP 的 9.4Ah 吻合。
  // 额定容量只认保护板配置帧推过来的值；没收到就是 0（未知），绝不编一个默认值
  d.capNominalAh = s_capNomAh;
  d.capRemainAh = (d.capNominalAh > 0.1f) ? (d.soc * d.capNominalAh / 100.0f) : 0.0f;
  d.cycles = rd32(f + l.cyc);
  d.cycleCapAh = rd32(f + l.cycc) / 1000.0f;
  d.mosCharge = f[l.mchg] != 0;
  d.mosDischarge = f[l.mdsg] != 0;
  d.valid = d.cellCount > 0;
}

static void parseDevice(const uint8_t *f, BmsDeviceInfo &o) {
  copyAscii(f + 6, 16, o.vendor, sizeof(o.vendor));
  copyAscii(f + 22, 8, o.hw, sizeof(o.hw));
  copyAscii(f + 30, 8, o.sw, sizeof(o.sw));
  o.uptimeS = rd32(f + 38);
  copyAscii(f + 78, 8, o.mfg, sizeof(o.mfg));
  o.valid = true;
}

// ---------------- 定位未知识段 ----------------
// 电流、容量这些"只有带载才变"的字段，靠读偏移猜不出来。
// 这里对比前后两帧，把变化最大的三个位置打出来：用户一拧转把，
// 变的最厉害的那个偏移就是电流。
static uint8_t s_prevFrame[FRAME_LEN];
static bool s_hasPrevFrame = false;
static uint32_t s_lastDiffMs = 0;

static void diffDiag(const uint8_t *f) {
  if (!s_hasPrevFrame) {
    memcpy(s_prevFrame, f, FRAME_LEN);
    s_hasPrevFrame = true;
    return;
  }
  if (millis() - s_lastDiffMs < 1500) {  // 最多 1.5 秒一条，别刷屏
    memcpy(s_prevFrame, f, FRAME_LEN);
    return;
  }
  int bo[3] = {-1, -1, -1};
  int32_t bv[3] = {0, 0, 0};
  // 只看 54..232：这段是"数据区"，240 以后是尾部序号/CRC，一抖就能差出上亿，
  // 会把真正的电流挤掉。再加上合理区间过滤，避免噪声占位。
  for (int off = 54; off <= 232; off += 2) {
    int32_t d = (int32_t)rd32(f + off) - (int32_t)rd32(s_prevFrame + off);
    if (d < 0) d = -d;
    if (d < 30 || d > 2000000) continue;
    if (d > bv[0]) {
      bv[2] = bv[1]; bo[2] = bo[1];
      bv[1] = bv[0]; bo[1] = bo[0];
      bv[0] = d; bo[0] = off;
    } else if (d > bv[1]) {
      bv[2] = bv[1]; bo[2] = bo[1];
      bv[1] = d; bo[1] = off;
    } else if (d > bv[2]) {
      bv[2] = d; bo[2] = off;
    }
  }
  if (bv[0] > 50) {
    jkLogf("[JK] DIFF off=%d i32=%ld d=%ld | off=%d i32=%ld | off=%d i32=%ld\n",
                  bo[0], (long)(int32_t)rd32(f + bo[0]), (long)bv[0],
                  bo[1], (long)(int32_t)rd32(f + bo[1]),
                  bo[2], (long)(int32_t)rd32(f + bo[2]));
  }
  s_lastDiffMs = millis();
  memcpy(s_prevFrame, f, FRAME_LEN);
}

// 每 4 秒把数据区的原始 u16 摊开打一遍。拧转把前后各留一帧，
// 就能在本地逐字段对比，比在固件里猜阈值靠谱。
static uint32_t s_lastSnapMs = 0;
static void snapVals(const uint8_t *f) {
  if (millis() - s_lastSnapMs < 4000) return;
  s_lastSnapMs = millis();
  for (int base = 112; base < 240; base += 32) {
    char b[200];
    int n = snprintf(b, sizeof(b), "[JK] S%d", base);
    for (int off = base; off < base + 32 && off < 240; off += 2)
      n += snprintf(b + n, sizeof(b) - n, " %u", (unsigned)rd16(f + off));
    jkLogf("%s\n", b);
  }
}

// 开机头几帧扫一遍：5..20 之间（按不同单位）的 u32，帮着找容量字段
static void scanCaps(const uint8_t *f) {
  for (int off = 100; off < FRAME_LEN - 4; off++) {
    uint32_t v = rd32(f + off);
    if (v >= 5000 && v <= 20000)
      jkLogf("[JK] SCAN off=%d u32=%u (0.001Ah=%.1f / 0.01Ah=%.2f)\n",
                    off, (unsigned)v, v / 1000.0, v / 100.0);
  }
}

static void dumpFrame(const uint8_t *f, uint32_t idx) {
#if DUMP_FRAMES
  jkLogf("[JK] ---- frame #%u type=0x%02X ----\n", idx, f[4]);
  for (int i = 0; i < FRAME_LEN; i++) {
    jkLogf("%02X ", f[i]);
    if ((i & 31) == 31) jkLogLine();
  }
  if (FRAME_LEN & 31) jkLogLine();
#endif
}

// 保存最近一帧原始字节，供串口命令 H 导出。字段定位全靠它：
// 屏和日志只能看到我解析出来的值，一旦某个字段读错，只能回到原始字节重新对。
static uint8_t s_lastRaw[FRAME_LEN];
static bool s_hasRaw = false;
static uint8_t s_lastRawType = 0;

void JkBms::dumpRaw() {
  if (!s_hasRaw) {
    jkLogLine("[RAW] 还没有收到任何帧");
    return;
  }
  jkLogf("[RAW] type=%02X len=%d\n", (unsigned)s_lastRawType, FRAME_LEN);
  for (int i = 0; i < FRAME_LEN; i += 24) {
    char b[128];
    int n = snprintf(b, sizeof(b), "R%03d", i);
    for (int j = i; j < i + 24 && j < FRAME_LEN; j++)
      n += snprintf(b + n, sizeof(b) - n, " %02X", s_lastRaw[j]);
    jkLogLine(b);
  }
}

static void handleFrame(const uint8_t *f) {
  uint8_t crc = 0;
  for (int i = 0; i < FRAME_LEN - 1; i++) crc += f[i];
  if (crc != f[FRAME_LEN - 1]) {
    s_ferr++;
    return;
  }

  const uint8_t type = f[4];
  if (type == 0x02 || type == 0x03) {
    memcpy(s_lastRaw, f, FRAME_LEN);
    s_lastRawType = type;
    s_hasRaw = true;
  }
  if (type == 0x01) {
    // 配置帧里唯一有用的是额定容量：off=50，u32，0.001Ah（15000 = 15Ah）
    // 原始帧实测：off50..53 = 98 3A 00 00（watch_car1.txt 的 0x01 帧），所以是 4 字节。
    uint32_t capn = rd32(f + 50);
    if (capn >= 1000 && capn <= 3000000) {   // 1Ah ~ 3000Ah，换多大的电池都能读
      float v = capn / 1000.0f;
      if (fabsf(v - s_capNomAh) > 0.01f) {
        s_capNomAh = v;
        jkLogf("[JK] 额定容量 %.2fAh（配置帧）\n", v);
      }
    } else {
      jkLogf("[JK] WARN 配置帧额定容量 off50=%lu 不像容量（0x%08lX），忽略\n",
             (unsigned long)capn, (unsigned long)capn);
    }
    return;   // 其余字段都是保护阈值，不能当实时数据解析
  }
  if (type != 0x02 && type != 0x03) return;
  {
    const bool isDevice = (type == 0x03) && isAsciiRun(f + 6, 8);
    if (type == 0x03 && !isDevice) return;   // 不是设备信息帧就丢掉，否则会解析出一堆垃圾
    BmsData d;
    if (isDevice) {
      BmsDeviceInfo info = s_info;
      parseDevice(f, info);
      portENTER_CRITICAL(&s_mux);
      s_info = info;
      portEXIT_CRITICAL(&s_mux);
      jkLogf("[JK] dev vendor=%s hw=%s sw=%s up=%us\n", info.vendor, info.hw, info.sw,
                    (unsigned)info.uptimeS);
    } else {
      Layout l = (type == 0x03) ? makeLayout(16, 32) : makeLayoutBD();
      d.infoType = type;
      parseCell(f, l, d);
      portENTER_CRITICAL(&s_mux);
      s_data = d;
      portEXIT_CRITICAL(&s_mux);
      if (s_frames < 3) {
        jkLogf("[JK] DBG u32@226=%d u32@230=%d u16@234=%u soc@182=%u\n",
                      (int)rd32(f + 226), (int)rd32(f + 230), (unsigned)rd16(f + 234), (unsigned)f[182]);
      }
      jkLogf("[JK] cells=%u soc=%u%% cap=%.2f/%.2fAh U=%.2fV(raw %.2f) I=%+.2fA d=%umV T=%.1f/%.1f/%.1f\n",
                    (unsigned)d.cellCount, d.soc, d.capRemainAh, d.capNominalAh, d.packVoltage,
                    d.rawTotalVoltage, d.currentA, (unsigned)d.deltaMv, d.t1, d.t2, d.tMos);
    }
  }

  // 字段定位期留下的诊断：diffDiag 找变化最大的偏移、snapVals 打数据区快照、
  // dumpFrame 每 20 帧吐一整帧。偏移已经定死，这些默认关闭，改 DIAG_FRAME=1 才恢复。
#if DIAG_FRAME
  if (type == 0x02) diffDiag(f);
  if (type == 0x02) snapVals(f);
  if (type == 0x02 && s_frames < 6) scanCaps(f);
#endif
  s_frames++;
  s_lastFrameMs = millis();
#if DIAG_FRAME
  if (s_frames <= 3 || s_frames % 20 == 0) dumpFrame(f, s_frames);
#endif
}

static void pushByte(uint8_t b) {
  if (s_len < 4) {
    if (s_len == 0) {
      if (b == 0x55) s_buf[s_len++] = b;
      return;
    }
    if (s_len == 1) {
      if (b == 0xAA) {
        s_buf[s_len++] = b;
      } else {
        s_len = (b == 0x55) ? 1 : 0;
        if (s_len) s_buf[0] = 0x55;
      }
      return;
    }
    if (s_len == 2) {
      if (b == 0xEB) {
        s_buf[s_len++] = b;
      } else {
        s_len = (b == 0x55) ? 1 : 0;
        if (s_len) s_buf[0] = 0x55;
      }
      return;
    }
    if (s_len == 3) {
      if (b == 0x90) {
        s_buf[s_len++] = b;
      } else {
        s_len = (b == 0x55) ? 1 : 0;
        if (s_len) s_buf[0] = 0x55;
      }
      return;
    }
  }
  s_buf[s_len++] = b;
  if (s_len >= FRAME_LEN) {
    handleFrame(s_buf);
    s_len = 0;
  }
}

// 收到的通知字节数：用来判断"订阅上没上、回包有没有来"，
// 屏上看不到串口时就靠这两个数进日志。
static volatile uint32_t s_rxBytes = 0;
static volatile uint32_t s_rxNotifyCount = 0;

// 最近一个小包的内容：在 BLE 回调里不写 Flash（会拖慢/卡住协议栈），
// 只存内存，回到连接流程里再一起写进「连接报告」。
static char s_lastSmall[40] = {0};

static void onNotify(BLERemoteCharacteristic *chr, uint8_t *data, size_t len, bool isNotify) {
  (void)chr;
  (void)isNotify;
  s_rxBytes += (uint32_t)len;
  s_rxNotifyCount++;
  // 小包单独记下来：极空正常情况下不会发这么短的包，
  // 收到 3 字节之类的基本都是状态/错误提示，是定位问题的关键线索。
  if (len <= 16) {
    int n = 0;
    for (size_t i = 0; i < len && n < (int)sizeof(s_lastSmall) - 3; i++)
      n += snprintf(s_lastSmall + n, sizeof(s_lastSmall) - n, "%02X", data[i]);
    s_lastSmall[n] = 0;
  }
  for (size_t i = 0; i < len; i++) pushByte(data[i]);
}

// ---------------- 请求帧 ----------------
// 20 字节：AA 55 90 EB <cmd> 00 ... 00 <checksum>
// cmd: 0x96 实时数据（同时当心跳），0x97 设备信息
static bool sendRequest(uint8_t cmd, bool withResponse = false) {
  if (!s_chr) return false;
  uint8_t f[20] = {0};
  f[0] = 0xAA;
  f[1] = 0x55;
  f[2] = 0x90;
  f[3] = 0xEB;
  f[4] = cmd;
  f[5] = 0x00;
  uint8_t crc = 0;
  for (int i = 0; i < 19; i++) crc += f[i];
  f[19] = crc;
  s_lastReqMs = millis();
  return s_chr->writeValue(f, sizeof(f), withResponse);
}

static inline int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

// 蓝牙地址前缀匹配（形如 "28:d4:1e"，忽略大小写）
static bool macHasPrefix(const std::string &mac, const char *prefix) {
  if (!prefix || !prefix[0]) return false;
  size_t n = strlen(prefix);
  if (mac.size() < n) return false;
  for (size_t i = 0; i < n; i++) {
    if (lc((unsigned char)mac[i]) != lc((unsigned char)prefix[i])) return false;
  }
  return true;
}

// 名字像序列号：>=14 位、首字符是数字、其余全是大写字母或数字（如 50930AM62136333）
static bool nameLooksSerial(const std::string &name) {
  if (name.size() < 14) return false;
  if (!(name[0] >= '0' && name[0] <= '9')) return false;
  for (char c : name) {
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) return false;
  }
  return true;
}

// ---------------- 扫描 ----------------
// 诊断优先：附近**所有**蓝牙设备都记录下来（不再只留极空），
// 屏上和串口都能看出「到底有没有收到广播」「收到了几台」「哪台是极空」。
class ScanCb : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    s_advCount++;

    std::string name = dev.haveName() ? std::string(dev.getName().c_str()) : std::string();
    std::string mac = dev.getAddress().toString().c_str();
    uint8_t why = 0;  // 1=名字JK 2=厂家数据含4A4B 3=广播FFE0 4=MAC前缀 5=序列号式名字
    bool isJK = false;
    if (name.rfind("JK", 0) == 0 || name.rfind("jk", 0) == 0) {
      isJK = true;
      why = 1;
    }
    bool hasServiceFFE0 = dev.isAdvertisingService(BLEUUID((uint16_t)0xFFE0));
    if (!isJK && dev.haveManufacturerData()) {
      // 极空的厂家数据里会带 JK(4A4B)，但**很多无关设备的数据里也会恰好出现这两个字节**
      // （实测某传感器广播里就有一段 ...34 35 4A 4B 10...）。
      // 所以单独出现 4A4B 不能当证据，必须和极空的服务 UUID FFE0 同时出现才算。
      String md = dev.getManufacturerData();
      size_t n = md.length();
      bool hasJK = false;
      for (size_t k = 0; k + 1 < n; k++) {
        if ((uint8_t)md[k] == 0x4A && (uint8_t)md[k + 1] == 0x4B) {
          hasJK = true;
          break;
        }
      }
      if (hasJK && hasServiceFFE0) {
        isJK = true;
        why = 2;
      }
    }
    if (!isJK && hasServiceFFE0) {
      isJK = true;
      why = 3;
    }
    if (!isJK && macHasPrefix(mac, JK_MAC_PREFIX)) {
      isJK = true;
      why = 4;
    }
#if JK_NAME_AS_SERIAL
    if (!isJK && nameLooksSerial(name)) {
      isJK = true;
      why = 5;
    }
#endif
    int8_t rssi = (int8_t)dev.getRSSI();

    for (int i = 0; i < s_itemCount; i++) {
      if (mac == s_items[i].mac) {  // 同一台的后续广播：只更新信号，不重复入表
        if (rssi > s_items[i].rssi) s_items[i].rssi = rssi;
        if (s_items[i].name[0] == 0 && !name.empty()) {
          strncpy(s_items[i].name, name.c_str(), sizeof(s_items[i].name) - 1);
        }
        if (isJK && !s_items[i].isJk) {
          s_items[i].isJk = true;
          s_items[i].reason = why;
          s_jkCount++;
        }
        return;
      }
    }
    if (s_itemCount >= MAX_SCAN_ITEMS) return;

    ScanItem &it = s_items[s_itemCount];
    memset(&it, 0, sizeof(it));
    strncpy(it.name, name.c_str(), sizeof(it.name) - 1);
    strncpy(it.mac, mac.c_str(), sizeof(it.mac) - 1);
    it.rssi = rssi;
    it.type = dev.getAddressType();
    it.isJk = isJK;
    it.reason = why;
    uint8_t *pl = dev.getPayload();
    size_t plen = dev.getPayloadLength();
    if (plen > sizeof(it.adv)) plen = sizeof(it.adv);
    if (pl && plen) memcpy(it.adv, pl, plen);
    it.advLen = (uint8_t)plen;
    s_itemCount++;
    if (isJK) s_jkCount++;
  }
};

static ScanCb *s_scanCb = nullptr;  // 只 new 一次，反复注册同一个对象

// 扫描结束后排序：极空在前，同组内信号强的在前。
// 扫描期间不打串口：每打印一次都会阻塞几毫秒，容易丢掉后续广播包。
static void sortItems() {
  for (int i = 1; i < s_itemCount; i++) {
    ScanItem key = s_items[i];
    int j = i - 1;
    while (j >= 0 && (s_items[j].rssi < key.rssi) && (s_items[j].isJk == key.isJk)) {
      s_items[j + 1] = s_items[j];
      j--;
    }
    s_items[j + 1] = key;
  }
  // 再把极空整体提到前面（稳定，不打乱组内顺序）
  ScanItem tmp[MAX_SCAN_ITEMS];
  int n = 0;
  for (int i = 0; i < s_itemCount; i++)
    if (s_items[i].isJk) tmp[n++] = s_items[i];
  for (int i = 0; i < s_itemCount; i++)
    if (!s_items[i].isJk) tmp[n++] = s_items[i];
  memcpy(s_items, tmp, sizeof(ScanItem) * n);
}

// ---------------- 对外接口 ----------------
// ---- BLE 配对密码（v0.12.6）----
// 新版极空保护板连接后要求配对密码（SMP Passkey Entry，6 位数字）。
// C3 用 KeyboardOnly（ESP_IO_CAP_IN），连上后协议栈自动发起配对（BLESecurity 的 m_forceSecurity 默认开）；
// 对端要密码时库回调 onPassKeyRequest()（跑在 NimBLE 任务里）阻塞等这里给的信号量，
// 主循环弹出屏幕密码页，用户输 6 位 → pairPinSubmit() 叫醒它。
static SemaphoreHandle_t s_pairSem = nullptr;
static volatile bool s_pairWanted = false;
static volatile int s_pairState = 0;     // 0 没配对 / 1 等输入 / 2 已提交 / 3 成功 / 4 失败
static volatile uint32_t s_pairPin = 0;
static char s_pairText[8] = {0};

bool JkBms::pairPinWanted() { return s_pairWanted; }
int JkBms::pairState() { return s_pairState; }
const char *JkBms::pairPinText() { return s_pairText; }

void JkBms::presetPasskey(const char *pin6) {
  if (!pin6) return;
  size_t n = strlen(pin6);
  if (n < 4 || n > 6) return;
  for (size_t i = 0; i < n; i++)
    if (pin6[i] < '0' || pin6[i] > '9') return;
  uint32_t v = (uint32_t)strtoul(pin6, nullptr, 10);  // "1234" → 1234，SMP 里就是 6 位的 001234
  BLESecurity::setPassKey(true, v);
  jkLogf("[PAIR] 预置静态配对密码 %06lu（输入 %s）\n", (unsigned long)v, pin6);
}

bool JkBms::pairPinSubmit(const char *pin6) {
  if (!pin6) return false;
  size_t n = strlen(pin6);
  if (n < 4 || n > 6) return false;
  for (size_t i = 0; i < n; i++)
    if (pin6[i] < '0' || pin6[i] > '9') return false;
  s_pairPin = (uint32_t)strtoul(pin6, nullptr, 10);
  strncpy(s_pairText, pin6, sizeof(s_pairText) - 1);
  s_pairText[sizeof(s_pairText) - 1] = 0;
  s_pairWanted = false;
  s_pairState = 2;
  if (s_pairSem) xSemaphoreGive(s_pairSem);
  return true;
}

class JkSecCallbacks : public BLESecurityCallbacks {
  uint32_t onPassKeyRequest() override {
    jkLogLine("[PAIR] 保护板要求 BLE 配对密码，等屏幕输入 6 位");
    Logbuf::printf("PAIR ask");
    if (!s_pairSem) s_pairSem = xSemaphoreCreateBinary();
    xSemaphoreTake(s_pairSem, 0);
    s_pairState = 1;
    s_pairWanted = true;
    if (s_pairSem && xSemaphoreTake(s_pairSem, pdMS_TO_TICKS(28000)) == pdTRUE) {
      s_pairWanted = false;
      jkLogf("[PAIR] 提交配对密码 %06lu\n", (unsigned long)s_pairPin);
      return s_pairPin;
    }
    s_pairWanted = false;
    s_pairState = 4;
    jkLogLine("[PAIR] 等配对密码超时（28 秒）");
    return 0;  // 超时只能返回 0，这次配对会失败
  }
  void onPassKeyNotify(uint32_t passkey) override {
    jkLogf("[PAIR] 对端显示 passkey=%06lu 等着输入（本机没有显示确认能力）\n", (unsigned long)passkey);
  }
  void onAuthenticationComplete(ble_gap_conn_desc *desc) override {
    s_pairState = desc ? 3 : 4;
    jkLogf("[PAIR] 配对%s\n", desc ? "成功" : "失败");
    Logbuf::printf(desc ? "PAIR ok" : "PAIR fail");
  }
};

void JkBms::begin() {
  BLEDevice::init("JK-OLED");
  BLEDevice::setPower(ESP_PWR_LVL_P9);
  BLEDevice::setMTU(247);
  // v0.12.6：BLE 配对密码。C3 = KeyboardOnly（负责输密码），绑定 + MITM + LE Secure Connections
  if (!s_pairSem) s_pairSem = xSemaphoreCreateBinary();
  static JkSecCallbacks s_secCb;
  BLEDevice::setSecurityCallbacks(&s_secCb);
  BLESecurity::setCapability(ESP_IO_CAP_IN);
  BLESecurity::setAuthenticationMode(true, true, true);
  BLESecurity::setInitEncryptionKey();
  BLESecurity::setRespEncryptionKey();
  if (!s_scanCb) s_scanCb = new ScanCb();
}

// 连接建立后协议栈会自动发起配对。给 3 秒看它进没进配对；进了就等出结果
// （用户用单键输 6 位要时间，等够 90 秒；中途有 abort 也退出）。
static volatile bool s_abortReq = false;  // 中止请求（探测/配对等待循环里要能读到）
static void waitForPairing() {
  uint32_t t0 = millis();
  while (millis() - t0 < 3000 && s_pairState == 0 && !s_abortReq) vTaskDelay(pdMS_TO_TICKS(20));
  if (s_pairState == 1 || s_pairState == 2) {
    t0 = millis();
    while (millis() - t0 < 90000 && s_pairState != 3 && s_pairState != 4 && !s_abortReq)
      vTaskDelay(pdMS_TO_TICKS(50));
  }
  if (s_pairState != 0) jkLogf("[PAIR] 等待配对结束 state=%d\n", s_pairState);
}

// ---------------- 连接后探测 ----------------
static int s_svcCount = 0;
static int s_lastErr = 0;
static int s_chrCount = 0;
static int s_dataOk = 0;
static char s_probeLine[24] = {0};  // 屏上显示的探测摘要

// 把对端所有服务/特征打到串口。设备型号不确定时，这一张表就是全部线索。
static void dumpServices() {
  s_svcCount = 0;
  s_chrCount = 0;
  if (!s_client) return;
  std::map<std::string, BLERemoteService *> *svcs = s_client->getServices();
  s_svcCount = svcs ? (int)svcs->size() : 0;
  jkLogf("[BLE] 服务 %d 个\n", s_svcCount);
  Logbuf::printf("SVC 服务=%d", s_svcCount);
  if (!svcs) return;
  for (auto &kv : *svcs) {
    BLERemoteService *s = kv.second;
    if (!s) continue;
    const char *su = s->getUUID().toString().c_str();
    jkLogf("[BLE]  %s\n", su);
    Logbuf::printf("  SVC %s", su);
    std::map<std::string, BLERemoteCharacteristic *> *chrs = s->getCharacteristics();
    if (!chrs) continue;
    for (auto &kc : *chrs) {
      BLERemoteCharacteristic *c = kc.second;
      if (!c) continue;
      s_chrCount++;
      const char *cu = c->getUUID().toString().c_str();
      jkLogf("[BLE]    %s 读%d 写%d 无应写%d 通知%d\n", cu, c->canRead(), c->canWrite(),
                    c->canWriteNoResponse(), c->canNotify());
      Logbuf::printf("    CHR %s r%d w%d n%d", cu, c->canRead(), c->canWrite(), c->canNotify());
    }
  }
}

// ---------------- 连接 ----------------
static bool connectBlocking(const char *mac, uint8_t addrType);  // 定义在下面

bool JkBms::connectTo(const char *mac, uint8_t addrType) {
  return connectBlocking(mac, addrType);
}

// ---------------- 后台连接 ----------------
// Bluedroid 的 connect() 会一直阻塞到连上或链路超时（约 30 秒）。
// 直接在 loop 里调，屏幕会整整卡住 30 秒、按键也没反应，
// 所以放到独立任务里跑，主循环只轮询结果。
static volatile int s_connState = 0;  // 0=空闲 1=进行中 2=成功 3=失败
static char s_connMac[20] = {0};
static uint8_t s_connType = 0;
static TaskHandle_t s_connTaskHandle = nullptr;
// 绝对不能用 vTaskDelete 杀掉连接任务：任务被删之后，蓝牙协议栈收到
// GAP 断开/连接取消事件还会去 notify 它持有的信号量，访问已释放内存直接 panic
// （实测：xTaskGenericNotify ← handleGAPEvent ← ble_gap_master_connect_cancelled）。
// 改成协作式中止：只置标志 + 断开连接，让任务自己走完并退出。
static volatile bool s_taskAlive = false;

static void connTask(void *param) {
  (void)param;
  s_taskAlive = true;
  char mac[20];
  strncpy(mac, s_connMac, sizeof(mac) - 1);
  mac[sizeof(mac) - 1] = 0;
  bool ok = connectBlocking(mac, s_connType);
  if (s_abortReq) {
    s_connState = 0;           // 被中止：交给主循环重新发起
  } else {
    s_connState = ok ? 2 : 3;
  }
  s_taskAlive = false;
  s_connTaskHandle = nullptr;
  vTaskDelete(NULL);           // 只允许自己删自己
}

void JkBms::connectStart(const char *mac, uint8_t addrType) {
  if (s_taskAlive) {  // 上一个连接任务还活着，别再开第二个（两个任务抢同一个蓝牙栈必崩）
    jkLogLine("[JK] 上一次连接任务还没退出，跳过本次");
    return;
  }
  strncpy(s_connMac, mac, sizeof(s_connMac) - 1);
  s_connMac[sizeof(s_connMac) - 1] = 0;
  s_connType = addrType;
  s_abortReq = false;
  s_connState = 1;
  if (xTaskCreate(connTask, "conn", 8192, nullptr, 1, &s_connTaskHandle) != pdPASS) {
    jkLogLine("[JK] 连接任务创建失败");
    s_connTaskHandle = nullptr;
    s_connState = 3;
  }
}

// 主循环等太久时调用：只"请求"中止，绝不删任务（删了会让蓝牙栈崩）。
// 断开会把任务里正在等的信号量释放掉，任务自己就能走完退出。
void JkBms::connectAbort() {
  if (!s_taskAlive) {
    s_connState = 0;
    return;
  }
  jkLogLine("[JK] 请求中止连接");
  Logbuf::printf("请求中止连接");
  s_abortReq = true;
  JkBms::disconnect();   // 让阻塞中的 connect/write 立刻返回错误
}

int JkBms::connectPoll() {
  int s = s_connState;
  if (s == 2) {
    s_connState = 0;
    return 1;
  }
  if (s == 3) {
    s_connState = 0;
    return -1;
  }
  if (s == 0 && !s_taskAlive) return -1;  // 被中止且任务已退出：可以重新发起
  return 0;
}

// ---------------- 连接报告拼装 ----------------
// 先在内存里拼好整份文本，连接结束时一次写进 NVS。
// （NVS 按页分配，逐行读改写很快就会把分区写满，之前日志只剩几行就是这个原因。）
static char s_rep[420];
static size_t s_repLen = 0;

static void repReset() {
  s_repLen = 0;
  s_rep[0] = 0;
}

static void repAddf(const char *fmt, ...) {
  if (s_repLen + 8 >= sizeof(s_rep)) return;
  va_list ap;
  va_start(ap, fmt);
  int m = vsnprintf(s_rep + s_repLen, sizeof(s_rep) - s_repLen - 2, fmt, ap);
  va_end(ap);
  if (m < 0) return;
  s_repLen += (size_t)m;
  if (s_repLen > sizeof(s_rep) - 2) s_repLen = sizeof(s_rep) - 2;
  s_rep[s_repLen++] = '\n';
  s_rep[s_repLen] = 0;
}

static bool connectBlockingImpl(const char *mac, uint8_t addrType);

// 统一出口：无论成功失败，都把这一轮的结论落盘
static bool connectBlocking(const char *mac, uint8_t addrType) {
  repReset();
  bool ok = connectBlockingImpl(mac, addrType);
  Logbuf::reportSet(s_rep, s_repLen, ok);
  return ok;
}

static bool connectBlockingImpl(const char *mac, uint8_t addrType) {
  // 每次连接都重开一份「连接报告」：这份不会被滚动日志冲掉，是事后判断的主要依据
  repAddf("连接 %s type=%u", mac, (unsigned)addrType);
  // 连接期间不扫描，射频时间片全给连接
  BLEScan *scan = BLEDevice::getScan();
  if (scan->isScanning()) scan->stop();
  JkBms::disconnect();
  vTaskDelay(pdMS_TO_TICKS(300));
  s_len = 0;

  if (!s_client) {
    s_client = BLEDevice::createClient();
    if (!s_client) {
      jkLogLine("[JK] createClient 失败");
      return false;
    }
  }

  // 一次只尝试一种地址类型。实测在这块 C3 上，超时失败后紧接着再连
  // 另一种类型会永久卡死（拿不到 GAP 事件），所以“换类型重试”交给主循环
  // 下一轮退避后再做，不在这里连做两次。
  bool ok = false;
  {
    // 连接参数照抄跑通的实现（peff74/Arduino-jk-bms，C3 + NimBLE 实测可用）：
    // 15ms 间隔、latency 0、超时 1.5 秒。这个库只能在连上之后再要求改参数。
    BLEAddress addr(String(mac), addrType);
    uint32_t t0 = millis();
    ok = s_client->connect(addr, addrType, (uint32_t)CONNECT_TIMEOUT_S * 1000UL);
    uint32_t dur = millis() - t0;
    jkLogf("[JK] 连接尝试 type=%u 用时%ums -> %s (err=%d)\n", addrType, dur, ok ? "成功" : "失败",
           ok ? 0 : (int)s_client->m_lastErr);
    repAddf("CONN try type=%u %ums ok=%d", addrType, dur, (int)ok);
    if (ok) {
      bool cp = s_client->updateConnParams(12, 12, 0, 150);
      jkLogf("[JK] 改连接参数(12,12,0,150) -> %d\n", (int)cp);
    }
  }
  if (!ok) {
    jkLogf("[JK] 连接 %s 失败\n", mac);
    Logbuf::printf("CONN fail %s type=%u", mac, addrType);
    s_lastErr = 0x3E;  // 屏上统一显示“对端无响应”，具体用时看日志
    return false;
  }

  // v0.12.6：BLE 配对。连上后协议栈已自动发起配对，这里等结果再继续找服务
  // （没开配对/板子不要密码时最多白等 3 秒）。
  waitForPairing();

  // 连上以后先把它有什么全打出来：型号/固件不认识时，这是唯一能定条件的证据
  dumpServices();

  // 不主动改 MTU。跑通的实现（peff74/Arduino-jk-bms）根本不碰 MTU，
  // 用默认 23 靠分包收 300 字节帧。之前强制 setMTU(247) 之后，
  // 后面发现描述符直接失败（日志里 dsc0 sub0），订阅就永远建不起来。
  jkLogf("[JK] MTU = %u（保持默认，不主动协商）\n", (unsigned)s_client->getMTU());
  repAddf("MTU=%u (default)", (unsigned)s_client->getMTU());
  vTaskDelay(pdMS_TO_TICKS(300));

  // ---------------- 找数据通道并探测 ----------------
  // 不同批次/型号的极空，FFE1 的写属性（有响应 / 无响应）和通知配置并不完全一样。
  // 这里不再"猜一种写法"，而是把候选特征 × 两种写方式挨个试一遍，
  // 每种组合都记一条日志（写成功没、收到几条通知、多少字节）。
  // 上车跑一次，日志就能告诉我们卡在哪一步。
  BLERemoteCharacteristic *cands[4] = {nullptr, nullptr, nullptr, nullptr};
  int nCand = 0;
  auto pushCand = [&](BLERemoteCharacteristic *c) {
    if (!c || nCand >= 4) return;
    for (int i = 0; i < nCand; i++)
      if (cands[i] == c) return;
    cands[nCand++] = c;
  };

  // 重连时 Bluedroid 常常第一次服务发现只拿到"服务"，拿不到特征
  // （日志现象：服务 4 个，但 FFE0 下没有 FFE1，于是判定"没有可用特征"）。
  // 这里最多试 6 次，每次重新 getServices()，直到 FFE1 出现为止。
  std::map<std::string, BLERemoteService *> *svcs = nullptr;
  BLERemoteCharacteristic *ffe1 = nullptr;
  for (int att = 0; att < 6 && !ffe1; att++) {
    if (att) vTaskDelay(pdMS_TO_TICKS(300));
    svcs = s_client->getServices();  // 内部会 clearServices() 后重新搜索
    if (!svcs) continue;
    for (auto &kv : *svcs) {
      if (!kv.second) continue;
      if (!kv.second->getUUID().equals(BLEUUID((uint16_t)0xFFE0))) continue;
      std::map<std::string, BLERemoteCharacteristic *> *chrs = kv.second->getCharacteristics();
      if (!chrs) continue;
      for (auto &kc : *chrs) {
        if (kc.second && kc.second->getUUID().equals(BLEUUID((uint16_t)0xFFE1))) {
          ffe1 = kc.second;
          break;
        }
      }
    }
    jkLogf("[JK] 找 FFE1 第 %d 次 -> %s（服务 %d 个）\n", att + 1, ffe1 ? "找到" : "没有",
                  (int)(svcs ? svcs->size() : 0));
  }
  if (ffe1) {
    pushCand(ffe1);
    jkLogLine("[JK] 精确命中 FFE0/FFE1");
  }

  BLERemoteService *svc = nullptr;
  if (svcs) {
    for (auto &kv : *svcs) {
      if (kv.second && kv.second->getUUID().equals(BLEUUID((uint16_t)0xFFE0))) {
        svc = kv.second;
        break;
      }
    }
  }
  if (svc) {
    std::map<std::string, BLERemoteCharacteristic *> *chrs = svc->getCharacteristics();
    if (chrs) {
      for (auto &kc : *chrs)  // FFE1 最优先
        if (kc.second && kc.second->getUUID().equals(BLEUUID((uint16_t)0xFFE1))) pushCand(kc.second);
      for (auto &kc : *chrs)  // 其次 FFE0 里其它"能通知+能写"的
        if (kc.second && kc.second->canNotify() && (kc.second->canWrite() || kc.second->canWriteNoResponse()))
          pushCand(kc.second);
    }
  }
  if (svcs) {  // 最后：全场任何"能通知+能写"的
    for (auto &kv : *svcs) {
      BLERemoteService *s = kv.second;
      if (!s) continue;
      std::map<std::string, BLERemoteCharacteristic *> *chrs = s->getCharacteristics();
      if (!chrs) continue;
      for (auto &kc : *chrs) {
        BLERemoteCharacteristic *c = kc.second;
        if (c && c->canNotify() && (c->canWrite() || c->canWriteNoResponse())) {
          pushCand(c);
          break;
        }
      }
    }
  }
  if (nCand == 0) {
    jkLogLine("[JK] 这台设备没有可用的通知+写特征，拿不到数据");
    repAddf("没有 通知+写 特征");
    JkBms::disconnect();
    return false;
  }
  jkLogf("[JK] 候选数据通道 %d 个\n", nCand);

  // 这里严格照抄已经跑通的实现（peff74/Arduino-jk-bms，同样是 C3 + NimBLE，
  // 实测能出数）：FFE1 订通知 → 等 500ms → 写 0x97 → 等 500ms → 写 0x96 → 等回包。
  // 不再自己发明"6 个候选 × 2 种写法"的组合，那是瞎试。
  bool got = false;
  BLERemoteCharacteristic *c = nullptr;
  for (int i = 0; i < nCand; i++) {
    if (cands[i]->getUUID().equals(BLEUUID((uint16_t)0xFFE1))) {
      c = cands[i];
      break;
    }
  }
  if (!c) c = cands[0];
  s_chr = c;

  // 先把描述符主动拉一遍（记录几个），再订阅；订阅失败等 500ms 重试一次。
  int nd = -1;
  if (auto *dm = c->getDescriptors()) nd = (int)dm->size();
  jkLogf("[JK] 描述符 %d 个\n", nd);
  bool subN = c->subscribe(true, onNotify, true);
  if (!subN) {
    vTaskDelay(pdMS_TO_TICKS(400));
    if (auto *dm2 = c->getDescriptors()) nd = (int)dm2->size();
    subN = c->subscribe(true, onNotify, true);
    jkLogf("[JK] 订阅重试 -> %d（描述符 %d）\n", (int)subN, nd);
  }
  // 兜底：库的 subscribe()/setNotify() 在"描述符表为空"时会提前返回，
  // 开启通知的两个字节根本没写到板子上（回调倒是挂上了）。
  // 这里按标准布局自己算 CCCD 句柄（= 特征值句柄 + 1），直接写 0x0001。
  if (!subN) {
    uint16_t cccdH = (uint16_t)(c->getHandle() + 1);
    uint8_t on[2] = {0x01, 0x00};
    s_cccdResult = -1;
    int rc = ble_gattc_write_flat(s_client->getConnId(), cccdH, on, 2, cccdWriteCb, nullptr);
    uint32_t t0 = millis();
    while (millis() - t0 < 2000 && s_cccdResult < 0) vTaskDelay(pdMS_TO_TICKS(20));
    jkLogf("[JK] 直写 CCCD ffe1=%u cccd=%u rc=%d st=%d\n",
                  c->getHandle(), cccdH, rc, (int)s_cccdResult);
    repAddf("CCCD h%d rc%d st%d", cccdH, rc, (int)s_cccdResult);
    vTaskDelay(pdMS_TO_TICKS(400));
    subN = (rc == 0 && s_cccdResult == 0);
  }
  jkLogf("[JK] 通道 %s 描述符=%d 订阅=%d\n", c->getUUID().toString().c_str(), nd, (int)subN);
  repAddf("CH %s dsc%d sub%d", c->getUUID().toString().c_str(), nd, (int)subN);
  vTaskDelay(pdMS_TO_TICKS(500));

  s_rxBytes = 0;
  s_rxNotifyCount = 0;
  bool w1 = sendRequest(0x97);  // 设备信息
  vTaskDelay(pdMS_TO_TICKS(500));
  bool w2 = sendRequest(0x96);  // 实时数据
  uint32_t t0 = millis();
  while (millis() - t0 < 5000 && s_rxBytes == 0 && !s_abortReq) vTaskDelay(pdMS_TO_TICKS(50));
  got = (s_rxBytes > 0);
  jkLogf("[JK] 写97=%d 写96=%d 通知=%lu条 收到=%lu字节\n", (int)w1, (int)w2,
                (unsigned long)s_rxNotifyCount, (unsigned long)s_rxBytes);
  repAddf("SEND 97=%d 96=%d nt=%lu rx=%lu 小包=%s", (int)w1, (int)w2,
          (unsigned long)s_rxNotifyCount, (unsigned long)s_rxBytes,
          s_lastSmall[0] ? s_lastSmall : "-");
  snprintf(s_probeLine, sizeof(s_probeLine), "sub%d rx%lu", (int)subN, (unsigned long)s_rxBytes);
  if (!got) repAddf("FFE1 无回包");
  if (got) {
    jkLogf("[JK] 数据通道确定：%s\n", c->getUUID().toString().c_str());
  }

  if (!got) s_chr = cands[0];  // 有成功通道就保留它，别改回第一个
  if (!got) repAddf("全部通道都无回包");
  s_dataOk = 1;  // 通道已就绪（能不能收到数据看上一条 PROBE 日志）
  s_lastDevReqMs = millis();

  int r = (int)s_client->getRssi();
  if (got) {
    jkLogf("[JK] 已连接 %s，RSSI %d\n", mac, r);
    repAddf("CONN ok rssi=%d", r);
  } else {
    jkLogLine("[JK] 连上了但四种组合都没收到数据，见上面 PROBE 日志");
    repAddf("CONN ok 但无数据 rssi=%d", r);
  }
  return true;
}

void JkBms::disconnect() {
  s_chr = nullptr;
  if (s_client) {
    if (s_client->isConnected()) s_client->disconnect();
    // client 只创建一次、反复复用：Bluedroid 下每次 createClient 都会 new 一个对象，
    // 反复删建既浪费内存也容易留下没释放的连接状态。
  }
  s_len = 0;
}

bool JkBms::isConnected() { return s_client && s_client->isConnected(); }

int JkBms::serviceCount() { return s_svcCount; }
int JkBms::charCount() { return s_chrCount; }
int JkBms::dataCharReady() { return s_dataOk; }
int JkBms::lastConnectError() { return s_lastErr; }
const char *JkBms::probeLine() { return s_probeLine; }

int8_t JkBms::rssi() { return s_client ? s_client->getRssi() : 0; }

// 密码帧（v0.12.0 初稿）：AA 55 90 EB 05 <len> <ASCII 数字 × len> 00... <累加和>
// 注意：这是按极空“命令字 0x05 = 对密码指令、写帧 = cmd + len + data”的惯例拼的，
// 还没在升级后的板子上实测过；发出去后保护板回什么（小包/0x02 帧）都打在日志里，
// 拿到实测数据再校正格式。
bool JkBms::sendPin(const char *pin, uint8_t len) {
  if (!s_chr || !pin || len < 1 || len > 6) return false;
  uint8_t f[20] = {0};
  f[0] = 0xAA;
  f[1] = 0x55;
  f[2] = 0x90;
  f[3] = 0xEB;
  f[4] = 0x05;   // 对密码指令
  f[5] = len;
  for (uint8_t i = 0; i < len; i++) f[6 + i] = (uint8_t)pin[i];
  uint8_t crc = 0;
  for (int i = 0; i < 19; i++) crc += f[i];
  f[19] = crc;
  char hex[64];
  int n = 0;
  for (int i = 0; i < 20 && n < (int)sizeof(hex) - 3; i++)
    n += snprintf(hex + n, sizeof(hex) - n, "%02X", f[i]);
  jkLogf("[JK] 发密码帧(%u位) %s\n", (unsigned)len, hex);
  bool ok = s_chr->writeValue(f, sizeof(f), false);
  jkLogf("[JK] 密码帧写入=%d\n", (int)ok);
  return ok;
}

const char *JkBms::lastSmallHex() { return s_lastSmall; }

static uint32_t s_scanT0 = 0;
static uint32_t s_scanDurMs = 0;

// Bluedroid 的 start(duration, cb, is_continue) 只负责把硬件扫描开起来就返回，
// 不会阻塞；到点由 scanPoll() 里的 stop() 收尾。
void JkBms::scanBegin(int seconds) {
  BLEScan *scan = BLEDevice::getScan();
  if (!s_scanCb) s_scanCb = new ScanCb();
  scan->stop();  // 上一次扫描可能还没彻底停，先停干净
  s_itemCount = 0;
  s_jkCount = 0;
  s_advCount = 0;
  scan->clearResults();
  scan->setAdvertisedDeviceCallbacks(s_scanCb, false);
  scan->setActiveScan(true);  // 主动扫描：多要一次 scan response，能拿到名字和更稳的信号
  scan->setInterval(100);
  scan->setWindow(99);  // 窗口接近间隔，占空比高，尽量不漏广播
  s_scanDurMs = (uint32_t)seconds * 1000;
  s_scanT0 = millis();
  jkLogf("[SCAN] 开始扫描 %ds\n", seconds);
  scan->start((uint32_t)seconds, nullptr, false);
}

// 轻按“不等了”：把开始时刻往前拨，下一次 scanPoll 立刻走收尾流程（停扫、排序、出结果）。
void JkBms::scanEndNow() {
  if (s_scanDurMs == 0) return;
  s_scanT0 = millis() - s_scanDurMs;
}

bool JkBms::scanPoll() {
  if (millis() - s_scanT0 < s_scanDurMs) return false;

  BLEScan *scan = BLEDevice::getScan();
  scan->stop();
  scan->clearResults();
  sortItems();

  jkLogf("[SCAN] 结束：广播包 %lu 个，设备 %d 台，其中极空 %d 台\n",
                (unsigned long)s_advCount, s_itemCount, s_jkCount);
  Logbuf::printf("SCAN 包=%lu 设备=%d 极空=%d", (unsigned long)s_advCount, s_itemCount, s_jkCount);
  if (s_itemCount == 0) {
    jkLogLine("[SCAN] 一个广播都没收到：空口问题，不是过滤问题。"
                   "查 3.3V 供电、天线别被手/金属挡住、半径 1 米内有没有任何 BLE 设备");
  }
  for (int i = 0; i < s_itemCount; i++) {
    const ScanItem &it = s_items[i];
    static const char *kWhy[] = {"-", "名字JK", "4A4B", "FFE0", "MAC前缀", "序列号名"};
    jkLogf("[SCAN] #%d %s %s rssi=%d type=%u 命中=%s name=\"%s\" adv=",
                  i + 1, it.isJk ? "极空" : "其它", it.mac, it.rssi, it.type,
                  kWhy[it.reason <= 5 ? it.reason : 0], it.name[0] ? it.name : "");
    for (int k = 0; k < it.advLen; k++) jkLogf("%02X", it.adv[k]);
    jkLogLine();

    char hex[80];
    int hn = 0;
    for (int k = 0; k < it.advLen && hn < (int)sizeof(hex) - 3; k++) {
      hn += snprintf(hex + hn, sizeof(hex) - hn, "%02X", it.adv[k]);
    }
    hex[hn] = 0;
    Logbuf::printf("  #%d %s %s rssi=%d 命中=%s name=\"%s\" adv=%s", i + 1,
                   it.isJk ? "极空" : "其它", it.mac, it.rssi,
                   kWhy[it.reason <= 5 ? it.reason : 0], it.name[0] ? it.name : "", hex);
  }
  if (s_itemCount > 0 && s_jkCount == 0) {
    jkLogLine("[SCAN] 有广播但没识别出极空：看上面 adv= 的字节，"
                   "名字不是 JK*、厂家数据不是 4A4B、也没带 FFE0 就会判成“其它”");
  }
  return true;
}

void JkBms::scanClear() {
  s_itemCount = 0;
  s_jkCount = 0;
  s_advCount = 0;
}
int JkBms::scanCount() { return s_itemCount; }
int JkBms::scanJkCount() { return s_jkCount; }
uint32_t JkBms::scanAdvCount() { return s_advCount; }
const ScanItem *JkBms::scanItem(int idx) {
  if (idx < 0 || idx >= s_itemCount) return nullptr;
  return &s_items[idx];
}

BmsData JkBms::snapshot() {
  BmsData d;
  portENTER_CRITICAL(&s_mux);
  d = s_data;
  portEXIT_CRITICAL(&s_mux);
  return d;
}

BmsDeviceInfo JkBms::deviceInfo() {
  BmsDeviceInfo i;
  portENTER_CRITICAL(&s_mux);
  i = s_info;
  portEXIT_CRITICAL(&s_mux);
  return i;
}

uint32_t JkBms::frameCount() { return s_frames; }
uint32_t JkBms::frameErrorCount() { return s_ferr; }
uint32_t JkBms::lastFrameAgeMs() {
  if (s_lastFrameMs == 0) return 0xFFFFFFFF;
  return millis() - s_lastFrameMs;
}

void JkBms::loop() {
  if (!s_client) return;
  if (!s_client->isConnected()) return;

  uint32_t now = millis();
  if (now - s_lastReqMs >= POLL_INTERVAL_MS) sendRequest(0x96);
  if (now - s_lastDevReqMs >= DEVINFO_INTERVAL_MS) {
    sendRequest(0x97);
    s_lastDevReqMs = now;
  }

  // 每 30 秒记一行运行状态：回来翻日志就能看出链路是不是一直在跳
  static uint32_t lastBeat = 0;
  if (now - lastBeat >= 30000) {
    lastBeat = now;
    Logbuf::printf("BEAT rssi=%d 帧=%lu 坏帧=%lu 电池=%u%%", (int)s_client->getRssi(),
                   (unsigned long)s_frames, (unsigned long)s_ferr, (unsigned)s_data.soc);
  }
}
