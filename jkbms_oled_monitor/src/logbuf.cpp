#include "logbuf.h"

#include <stdarg.h>
#include <string.h>

#include "jklog.h"

// 日志只走串口 + RAM，**不再写 Flash**。
// 原因：NVS 反复擦写会磨损 Flash（每个扇区约 10 万次），而这里每秒都在记日志，
// 一天就是几万次，几个月就能把分区写坏。
// 代价：重启后历史日志清空。现在有 ESP-01 串口桥，日志实时外发，断电丢历史可以接受。

namespace {

// 内存里保留最近约 4KB 文本（约 100 行），只用于 D 命令导出。
const size_t kRingMax = 4096;

char ring[kRingMax];
size_t rlen = 0;

// 两份连接报告留在 RAM 里，供 D 命令回看
const size_t kReportMax = 500;
char reportOk[kReportMax + 1];
char reportFail[kReportMax + 1];
size_t reportOkLen = 0;
size_t reportFailLen = 0;

void appendRaw(const char *s, size_t n) {
  if (n == 0) return;
  if (n >= kRingMax) {  // 单行就超上限：只留最后一段
    s += (n - kRingMax);
    n = kRingMax;
    rlen = 0;
  }
  if (rlen + n > kRingMax) {  // 满了就丢掉最旧的，腾出空间
    size_t drop = rlen + n - kRingMax;
    memmove(ring, ring + drop, rlen - drop);
    rlen -= drop;
  }
  memcpy(ring + rlen, s, n);
  rlen += n;
}

}  // namespace

namespace Logbuf {

void begin() {
  rlen = 0;
  reportOkLen = 0;
  reportFailLen = 0;
  ring[0] = 0;
}

void flush() {
  // 不再有落盘动作，保留空实现是为了不动调用方
}

void printf(const char *fmt, ...) {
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

  appendRaw(line, (size_t)n);                                  // 留一份在 RAM
  jkLogWrite((const uint8_t *)line, (size_t)n);                // 实时打到串口（USB + 桥）
}

void dumpSerial() {
  jkLogLine();
  jkLogLine("========== 历史日志开始（仅 RAM，重启即清空） ==========");
  if (rlen == 0) {
    jkLogLine("(还没有记录)");
  } else {
    jkLogWrite((const uint8_t *)ring, rlen);
    if (ring[rlen - 1] != '\n') jkLogLine();
  }
  jkLogLine("========== 历史日志结束 ==========");

  if (reportOkLen > 0) {
    jkLogLine("---------- 最近一次【连接成功】报告 ----------");
    jkLogWrite((const uint8_t *)reportOk, reportOkLen);
    jkLogLine("--------------------------------------");
  }
  if (reportFailLen > 0) {
    jkLogLine("---------- 最近一次【连接失败】报告 ----------");
    jkLogWrite((const uint8_t *)reportFail, reportFailLen);
    jkLogLine("--------------------------------------");
  }
  jkLogLine();
}

// ---------------- 连接报告（RAM） ----------------
void reportClear() {
  reportOkLen = 0;
  reportFailLen = 0;
}

void reportSet(const char *text, size_t len, bool success) {
  if (!text || len == 0) return;
  if (len > kReportMax) len = kReportMax;
  char *dst = success ? reportOk : reportFail;
  size_t *dlen = success ? &reportOkLen : &reportFailLen;
  memcpy(dst, text, len);
  *dlen = len;
}

void tick() {
  // USB 侧收到任意字符 = 请求导出 RAM 里的历史日志（桥那边的入口是 D 命令）
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    dumpSerial();
  }
}

}  // namespace Logbuf