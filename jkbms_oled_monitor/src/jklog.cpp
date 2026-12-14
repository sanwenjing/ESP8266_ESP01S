#include "jklog.h"

#include <stdarg.h>

#include "config.h"

static uint32_t s_dropBytes = 0;

void jkLogInit() {
  // UART0：C3 的 UART0 默认脚就是 GPIO21(TX) / GPIO20(RX)，与 USB-JTAG(18/19) 不冲突。
  Serial0.begin(UART_BRIDGE_BAUD, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  // 上电时 ESP-01 会以 74880 波特率吐一段启动日志，我们按 115200 收到的是乱码。
  // 开机先把 RX 缓冲清干净，别让这段噪声挤掉第一批命令。
  delay(600);
  while (Serial0.available() > 0) Serial0.read();
}

uint32_t jkLogDropped() { return s_dropBytes; }

// 往 UART0 写，最多等 UART_BRIDGE_WAIT_MS 腾出空间；
// 等不到就丢弃并计数——宁可按行丢，也不能把主循环卡住（会喂不上狗）。
static void writeUart0(const uint8_t *data, size_t len) {
  uint32_t t0 = millis();
  while (len > 0) {
    int room = Serial0.availableForWrite();
    if (room > 0) {
      size_t k = (size_t)room < len ? (size_t)room : len;
      Serial0.write(data, k);
      data += k;
      len -= k;
      continue;
    }
    if (millis() - t0 >= UART_BRIDGE_WAIT_MS) {
      s_dropBytes += (uint32_t)len;
      return;
    }
    delay(1);
  }
}

void jkLogWrite(const uint8_t *data, size_t len) {
  if (!data || len == 0) return;
  Serial.write(data, len);   // USB 侧不限流
  writeUart0(data, len);
}

void jkLogf(const char *fmt, ...) {
  char buf[320];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
  jkLogWrite((const uint8_t *)buf, (size_t)n);
}

void jkLogLine(const char *s) {
  if (s) {
    jkLogWrite((const uint8_t *)s, strlen(s));
  }
  static const uint8_t nl[1] = {'\n'};
  jkLogWrite(nl, 1);
}

void jkLogLine() { jkLogLine(""); }