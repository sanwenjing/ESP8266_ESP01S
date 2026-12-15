#include "jklog.h"

#include <stdarg.h>

#include <esp_task_wdt.h>

#include "config.h"

static uint32_t s_dropBytes = 0;

void jkLogInit() {
  // UART0：C3 的 UART0 默认脚就是 GPIO21(TX) / GPIO20(RX)，与 USB-JTAG(18/19) 不冲突。
  // RX 缓冲必须放在 begin 之前设，默认只有 256 字节。实测发 100 个汉字（302 字节）
  // 时整条在串口层就被吃掉，连"超长行已丢弃"的日志都不打，屏上更是一片安静——
  // 排查时会误判成"MQTT 没通"。放到 1024，足够容纳任何一条合理的喊话。
  Serial0.setRxBufferSize(1024);
  Serial0.begin(UART_BRIDGE_BAUD, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  // 上电时 ESP-01 会以 74880 波特率吐一段启动日志，我们按 115200 收到的是乱码。
  // 开机先把 RX 缓冲清干净，别让这段噪声挤掉第一批命令。
  delay(600);
  while (Serial0.available() > 0) Serial0.read();
}

uint32_t jkLogDropped() { return s_dropBytes; }

// 往 UART0 写，最多等 UART_BRIDGE_WAIT_MS 腾出空间；
// 等不到就丢弃并计数——宁可按行丢，也不能把主循环卡住（会喂不上狗）。
// 桥掉线时每行都要等满这个时长，一行行攒下来同样能把 5 秒的看门狗熬爆，
// 所以等待期间自己喂一次狗——这是我们唯一敢在这种循环里做的事。
static void writeUart0(const uint8_t *data, size_t len) {
  uint32_t t0 = millis();
  uint32_t lastFeed = t0;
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
    if (millis() - lastFeed >= 1000) {
      esp_task_wdt_reset();
      lastFeed = millis();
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