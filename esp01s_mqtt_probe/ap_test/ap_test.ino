/*
 * ESP-01S AP 最小测试
 * ------------------------------------------------------------
 * 只做一件事：开热点，然后把状态打在串口上。
 * 用来判断"看不见热点"是硬件/电源问题，还是业务代码问题。
 *
 * 接线看日志：
 *   ESP GPIO1 (TX)  →  USB-TTL 的 RXD
 *   ESP GND         →  USB-TTL 的 GND
 *   只接这两根，不要接 GPIO0（接了就进下载模式）
 *
 * 串口 115200
 * ------------------------------------------------------------
 */

#include <ESP8266WiFi.h>

void setup() {
  // 只开 TX，不占用 GPIO3
  Serial.begin(115200, SERIAL_8N1, SERIAL_TX_ONLY);
  delay(100);

  Serial.println();
  Serial.println("================================");
  Serial.println("[t] AP test start");

  // 关键：不让 core 把 WiFi 配置反复写 Flash
  WiFi.persistent(false);

  Serial.println("[t] set mode AP...");
  WiFi.mode(WIFI_AP);
  delay(200);

  String name = "ESP01S-";
  name += String(ESP.getChipId() & 0xFFFF, HEX);

  Serial.print("[t] calling softAP, ssid=");
  Serial.println(name);

  bool ok = WiFi.softAP(name.c_str(), "");

  Serial.print("[t] softAP result: ");
  Serial.println(ok ? "OK" : "FAIL");

  Serial.print("[t] AP IP: ");
  Serial.println(WiFi.softAPIP());

  Serial.print("[t] AP MAC: ");
  Serial.println(WiFi.softAPmacAddress());

  Serial.print("[t] free heap: ");
  Serial.println(ESP.getFreeHeap());

  Serial.println("================================");
}

void loop() {
  static unsigned long t = 0;

  if (millis() - t > 3000) {
    t = millis();

    Serial.print("[t] alive ");
    Serial.print(millis() / 1000);
    Serial.print("s  stations=");
    Serial.print(WiFi.softAPgetStationNum());
    Serial.print("  heap=");
    Serial.println(ESP.getFreeHeap());
  }

  delay(100);
}
