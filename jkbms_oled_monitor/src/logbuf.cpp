#include "logbuf.h"

#include "jklog.h"
#include <Preferences.h>
#include <stdarg.h>
#include <string.h>

namespace Logbuf {
void flush();  // 前向声明：appendRaw 里要用
static void dumpOneReport(const char *key, const char *title);  // 定义在文件后部
}

namespace {

// 4 个槽，每个 600 字节，滚动覆盖最旧的，总共约 2.4KB。
// 这块 NVS 分区实际能给的不多：之前 6×2000=12KB 时 putBytes 静默失败，
// 日志只剩零星几行、顺序还乱；缩到 2.4KB 后稳定。
// 真正关键的连接结论另存一份（report，见文件末尾），不会被滚动冲掉。
const int kSlots = 5;
const size_t kSlotMax = 1200;
const size_t kBufMax = 1000;

Preferences prefs;
bool ready = false;

char buf[kBufMax];
size_t blen = 0;
uint8_t nextSlot = 0;  // 下一个要写的槽
uint8_t filled = 0;    // 已写满的槽数（最多 kSlots）
uint32_t lastFlush = 0;

void saveMeta() {
  prefs.putUChar("n", nextSlot);
  prefs.putUChar("c", filled);
}

void appendRaw(const char *s, size_t n) {
  if (!ready) return;
  if (blen + n > kBufMax) {
    Logbuf::flush();
    if (n > kBufMax) n = kBufMax;
  }
  memcpy(buf + blen, s, n);
  blen += n;
}

}  // namespace

namespace Logbuf {

void begin() {
  ready = prefs.begin("jklog", false);
  if (!ready) return;

  // 布局版本：早期版本用的是 6 个 2000 字节的槽，那些大块占着分区页不放，
  // 导致后来的写入全失败（日志只剩零星几行就是这个原因）。
  // 版本号一变就把整个命名空间清空，重新开始，保证空间是干净的。
  const uint8_t kLayoutVer = 2;
  if (prefs.getUChar("v", 0) != kLayoutVer) {
    prefs.clear();
    prefs.putUChar("v", kLayoutVer);
  }

  nextSlot = prefs.getUChar("n", 0);
  filled = prefs.getUChar("c", 0);
  if (nextSlot >= kSlots) nextSlot = 0;
  if (filled > kSlots) filled = kSlots;
  blen = 0;
  lastFlush = millis();
}

void flush() {
  if (!ready || blen == 0) return;
  char key[8];
  snprintf(key, sizeof(key), "s%u", (unsigned)nextSlot);
  size_t wrote = prefs.putBytes(key, buf, blen);
  if (wrote == 0) {
    // 空间不够时会返回 0。先腾掉这个槽再写一次，别让日志悄悄消失。
    prefs.remove(key);
    wrote = prefs.putBytes(key, buf, blen);
    if (wrote == 0) jkLogLine("[LOG] NVS 写入失败，日志可能丢失");
  }
  nextSlot = (nextSlot + 1) % kSlots;
  if (filled < kSlots) filled++;
  blen = 0;
  lastFlush = millis();
  saveMeta();
}

void printf(const char *fmt, ...) {
  if (!ready) return;
  char line[256];
  int n = snprintf(line, sizeof(line), "[%lus] ", (unsigned long)(millis() / 1000));
  va_list ap;
  va_start(ap, fmt);
  int m = vsnprintf(line + n, sizeof(line) - n - 2, fmt, ap);
  va_end(ap);
  if (m < 0) return;
  n += m;
  if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
  line[n++] = '\n';
  appendRaw(line, n);
}

void dumpSerial() {
  jkLogLine();
  jkLogLine("========== 历史日志开始 ==========");
  if (!ready) {
    jkLogLine("(日志未挂载)");
  } else if (filled == 0 && blen == 0) {
    jkLogLine("(还没有记录)");
  } else {
    // 先把内存里没落盘的也写进去，保证顺序完整
    flush();
    uint8_t oldest = (uint8_t)((nextSlot + kSlots - filled) % kSlots);
    for (uint8_t i = 0; i < filled; i++) {
      char key[8];
      snprintf(key, sizeof(key), "s%u", (unsigned)((oldest + i) % kSlots));
      size_t len = prefs.getBytesLength(key);
      if (len == 0 || len > kSlotMax) continue;
      uint8_t *tmp = (uint8_t *)malloc(len + 1);
      if (!tmp) continue;
      size_t got = prefs.getBytes(key, tmp, len);
      tmp[got] = 0;
      jkLogWrite((const uint8_t *)tmp, got);
      free(tmp);
    }
  }
  jkLogLine("========== 历史日志结束 ==========");

  // 两份连接报告单独打出来：这是判断"连不上/收不到数"的第一手材料
  if (ready) {
    dumpOneReport("rpt", "---------- 最近一次【连接成功】报告 ----------");
    dumpOneReport("rpf", "---------- 最近一次【连接失败】报告 ----------");
  }
  jkLogLine();
}

// ---------------- 连接报告（独立 key，不被滚动日志冲掉） ----------------
void reportClear() {
  if (!ready) return;
  prefs.remove("rpt");
  prefs.remove("rpf");
}

void reportSet(const char *text, size_t len, bool success) {
  if (!ready || !text || len == 0) return;
  if (len > 500) len = 500;
  const char *key = success ? "rpt" : "rpf";
  if (prefs.putBytes(key, text, len) == 0) {
    prefs.remove(key);
    prefs.putBytes(key, text, len);
  }
}

// 把两份报告都打出来
static void dumpOneReport(const char *key, const char *title) {
  size_t len = prefs.getBytesLength(key);
  if (len == 0 || len > 600) return;
  uint8_t *tmp = (uint8_t *)malloc(len + 1);
  if (!tmp) return;
  size_t got = prefs.getBytes(key, tmp, len);
  tmp[got] = 0;
  jkLogLine(title);
  jkLogWrite((const uint8_t *)tmp, got);
  jkLogLine("--------------------------------------");
  free(tmp);
}

void tick() {
  // 串口收到任意字符 = 请求导出历史日志
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    dumpSerial();
    return;
  }
  if (blen > 0 && millis() - lastFlush > 4000) flush();
}

}  // namespace Logbuf
