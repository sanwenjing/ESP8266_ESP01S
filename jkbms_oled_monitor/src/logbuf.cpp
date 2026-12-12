#include "logbuf.h"

#include <Preferences.h>
#include <stdarg.h>
#include <string.h>

namespace Logbuf {
void flush();  // 前向声明：appendRaw 里要用
}

namespace {

// 6 个槽，每个 2000 字节，滚动覆盖最旧的：总共约 12KB 文本，
// 按每轮扫描 15 行算，够存 60 轮左右。NVS 分区 24KB，留出余量给设置。
const int kSlots = 6;
const size_t kSlotMax = 2000;
const size_t kBufMax = 1300;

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
  prefs.putBytes(key, buf, blen);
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
  Serial.println();
  Serial.println("========== 历史日志开始 ==========");
  if (!ready) {
    Serial.println("(日志未挂载)");
  } else if (filled == 0 && blen == 0) {
    Serial.println("(还没有记录)");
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
      Serial.write(tmp, got);
      free(tmp);
    }
  }
  Serial.println("========== 历史日志结束 ==========");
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
