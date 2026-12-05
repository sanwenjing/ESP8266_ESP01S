/*
 * ESP-01S MQTT 跳闸探针  v0.3
 * ------------------------------------------------------------
 * 本版新增：
 *   1. device_id 默认取 MAC 去冒号（12 位十六进制），出厂唯一
 *   2. 双槽 EEPROM + CRC32，配置永不因掉电写坏而丢失
 *   3. 短接 GPIO2 到 GND 分级清配置：
 *        按住 8-30 秒松手  → 只清 WiFi（ssid/pass），broker 配置保留
 *        按住 >=30 秒松手   → 恢复出厂（全部回默认，dev 回自己的 MAC）
 *   4. AP 页面加「只清 WiFi」「恢复出厂」两个按钮
 *   5. 启动后 3 秒内不检测 GPIO2，防上电毛刺
 *
 * 引脚：
 *   GPIO0  输出   低电平 = 继电器吸合
 *   GPIO1  输出   日志 TX（SERIAL_TX_ONLY，不占 GPIO3）
 *   GPIO2  输入   清配置，短接 GND（板载蓝灯会微亮）
 *   GPIO3  输入   跳闸检测，低电平 = 跳闸
 *
 * 主题：probe/<dev>/state | lwt | relay/set | relay/state | hb
 * ------------------------------------------------------------
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <PubSubClient.h>

/* ==================== 出厂默认 ==================== */
#define CFG_MAGIC   0xE501
#define CFG_VER     1

const char*    DEF_HOST = "192.168.1.10";
const uint16_t DEF_PORT = 1883;
/* ================================================== */

struct Config {
  uint16_t magic;
  uint8_t  ver;
  uint8_t  rsv;
  uint32_t seq;          // 写入序号，越大越新
  char     ssid[33];
  char     pass[65];
  char     host[64];
  uint16_t port;
  char     dev[32];
  char     user[33];
  char     mpass[33];
};

struct Slot {
  Config   cfg;
  uint32_t crc;
};

Config cfg;
char   gDefaultDev[16];   // MAC 去冒号，12 位

#define EEPROM_TOTAL  1024
#define SLOT_SIZE     ((int)sizeof(Slot))

/* ==================== 引脚与阈值 ==================== */
#define PIN_TRIP        3
#define PIN_RELAY       0
#define PIN_CLEAR       2

#define RELAY_ACTIVE_LOW true

#define DEBOUNCE_TICKS     3
#define TICK_MS            20
#define BEAT_MS            300000UL
#define WIFI_TIMEOUT_MS    10000UL
#define AP_RETRY_MS        60000UL

#define STARTUP_QUIET_MS   3000UL
#define CLEAR_WIFI_MS      8000UL
#define FACTORY_MS         30000UL

enum Mode { M_CONNECT, M_ONLINE, M_AP };

WiFiClient       netClient;
PubSubClient     mqtt(netClient);
ESP8266WebServer webServer(80);
DNSServer        dnsServer;

Mode mode = M_CONNECT;

char tState[64], tLwt[64], tRelaySet[64], tRelayState[64], tBeat[64];

bool     tripState  = false;
bool     relayState = false;
bool     rawLast    = false;
uint8_t  stableCnt  = 0;

bool     clrRawLast = false;
uint8_t  clrStable  = 0;

bool          clearHeld  = false;
unsigned long clearStart = 0;
uint8_t       clearLevel = 0;
bool          clearing   = false;

unsigned long lastBeat = 0;
unsigned long tConnect = 0;
unsigned long tMqttTry = 0;
unsigned long tApRetry = 0;

/* ==================== 工具 ==================== */
void logs(const char* s) { Serial.println(s); }

uint32_t crc32Of(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t j = 0; j < 8; j++) {
      crc = (crc >> 1) ^ (0xEDB88320UL & (uint32_t)(-(int32_t)(crc & 1)));
    }
  }
  return ~crc;
}

/* ==================== 双槽配置 ==================== */
void fillDefaults(Config& c) {
  memset(&c, 0, sizeof(c));
  c.magic = CFG_MAGIC;
  c.ver   = CFG_VER;
  c.seq   = 1;
  strncpy(c.host, DEF_HOST, sizeof(c.host) - 1);
  c.port  = DEF_PORT;
  strncpy(c.dev, gDefaultDev, sizeof(c.dev) - 1);
}

bool readSlot(int idx, Config& out) {
  Slot s;
  EEPROM.get(idx * SLOT_SIZE, s);
  if (s.cfg.magic != CFG_MAGIC || s.cfg.ver != CFG_VER) return false;
  if (crc32Of((const uint8_t*)&s.cfg, sizeof(Config)) != s.crc) return false;
  out = s.cfg;
  return true;
}

bool writeSlot(int idx, const Config& in) {
  Slot s;
  s.cfg = in;
  s.crc = crc32Of((const uint8_t*)&s.cfg, sizeof(Config));
  EEPROM.put(idx * SLOT_SIZE, s);
  if (!EEPROM.commit()) return false;

  // 读回校验，确认落盘
  Slot v;
  EEPROM.get(idx * SLOT_SIZE, v);
  return (v.crc == s.crc) && (memcmp(&v.cfg, &s.cfg, sizeof(Config)) == 0);
}

void loadConfig() {
  EEPROM.begin(EEPROM_TOTAL);

  Config a, b;
  bool oka = readSlot(0, a);
  bool okb = readSlot(1, b);

  if (oka && okb)      cfg = (a.seq >= b.seq) ? a : b;
  else if (oka)        cfg = a;
  else if (okb)        cfg = b;
  else { fillDefaults(cfg); writeSlot(0, cfg); }

  if (cfg.dev[0] == 0) strncpy(cfg.dev, gDefaultDev, sizeof(cfg.dev) - 1);

  cfg.ssid[sizeof(cfg.ssid) - 1] = 0;
  cfg.pass[sizeof(cfg.pass) - 1] = 0;
  cfg.host[sizeof(cfg.host) - 1] = 0;
  cfg.dev[sizeof(cfg.dev) - 1]   = 0;
  cfg.user[sizeof(cfg.user) - 1] = 0;
  cfg.mpass[sizeof(cfg.mpass) - 1] = 0;
}

/* 保存到"较旧"的那个槽，写坏也不影响当前有效槽 */
bool saveConfig() {
  Config a, b;
  bool oka = readSlot(0, a);
  bool okb = readSlot(1, b);

  int target = 0;
  if (oka && okb) target = (a.seq >= b.seq) ? 1 : 0;  // 写较旧槽
  else if (oka)   target = 1;
  else if (okb)   target = 0;

  cfg.seq++;

  if (writeSlot(target, cfg)) return true;
  // 目标槽坏了就试另一个
  return writeSlot(target == 0 ? 1 : 0, cfg);
}

/* ==================== 清配置 ==================== */
void doClearWifi() {
  logs("[cfg] CLEAR WIFI -> ssid/pass only, host/port/user kept");
  memset(cfg.ssid, 0, sizeof(cfg.ssid));
  memset(cfg.pass, 0, sizeof(cfg.pass));
  if (!saveConfig()) logs("[cfg] SAVE FAILED");
  delay(200);
  ESP.restart();
}

void doFactoryReset() {
  logs("[cfg] FACTORY RESET -> all fields back to default");
  memset(cfg.ssid, 0, sizeof(cfg.ssid));
  memset(cfg.pass, 0, sizeof(cfg.pass));
  memset(cfg.host, 0, sizeof(cfg.host));
  memset(cfg.user, 0, sizeof(cfg.user));
  memset(cfg.mpass, 0, sizeof(cfg.mpass));
  strncpy(cfg.host, DEF_HOST, sizeof(cfg.host) - 1);
  cfg.port = DEF_PORT;
  memset(cfg.dev, 0, sizeof(cfg.dev));
  strncpy(cfg.dev, gDefaultDev, sizeof(cfg.dev) - 1);
  if (!saveConfig()) logs("[cfg] SAVE FAILED");
  delay(200);
  ESP.restart();
}

void pollClearPin() {
  if (clearing) return;
  if (millis() < STARTUP_QUIET_MS) return;

  bool low = readClearDebounced();

  if (low) {
    if (!clearHeld) {
      clearHeld  = true;
      clearStart = millis();
      clearLevel = 0;
      logs("[cfg] clear pin DOWN");
    }
    unsigned long held = millis() - clearStart;
    if (held >= FACTORY_MS)       clearLevel = 2;
    else if (held >= CLEAR_WIFI_MS) clearLevel = 1;
  } else {
    if (clearHeld) {
      clearHeld = false;
      unsigned long held = millis() - clearStart;
      Serial.print("[cfg] clear pin UP after ");
      Serial.print(held / 1000);
      Serial.println("s");
      if (clearLevel == 2) {
        clearing = true;
        doFactoryReset();
      } else if (clearLevel == 1) {
        clearing = true;
        doClearWifi();
      } else {
        logs("[cfg] too short, ignored");
      }
      clearLevel = 0;
    }
  }
}

/* ==================== 主题 ==================== */
void buildTopics() {
  snprintf(tState,      sizeof(tState),      "probe/%s/state",       cfg.dev);
  snprintf(tLwt,        sizeof(tLwt),        "probe/%s/lwt",         cfg.dev);
  snprintf(tRelaySet,   sizeof(tRelaySet),   "probe/%s/relay/set",   cfg.dev);
  snprintf(tRelayState, sizeof(tRelayState), "probe/%s/relay/state", cfg.dev);
  snprintf(tBeat,       sizeof(tBeat),       "probe/%s/hb",          cfg.dev);
}

/* ==================== 继电器 ==================== */
void applyRelay(bool on) {
  relayState = on;
  bool level = RELAY_ACTIVE_LOW ? !on : on;
  digitalWrite(PIN_RELAY, level ? HIGH : LOW);
  if (mqtt.connected()) mqtt.publish(tRelayState, on ? "ON" : "OFF", true);
  logs(on ? "[relay] ON" : "[relay] OFF");
}

void onMqttMessage(char* topic, byte* payload, unsigned int len) {
  if (strcmp(topic, tRelaySet) != 0) return;
  char cmd[8];
  unsigned int n = (len < sizeof(cmd) - 1) ? len : sizeof(cmd) - 1;
  memcpy(cmd, payload, n);
  cmd[n] = 0;
  if (strcasecmp(cmd, "ON") == 0)       applyRelay(true);
  else if (strcasecmp(cmd, "OFF") == 0) applyRelay(false);
}

/* ==================== 去抖 ==================== */
/* 清配置脚：连续 3 次采样一致才认，约 60ms，防噪声误判 */
bool readClearDebounced() {
  bool raw = (digitalRead(PIN_CLEAR) == LOW);
  if (raw == clrRawLast) {
    if (clrStable < 3) clrStable++;
  } else {
    clrRawLast = raw;
    clrStable  = 0;
  }
  if (clrStable >= 3) return raw;
  return clearHeld;   // 还没稳，保持上一次的判定
}

bool readTripDebounced() {
  bool raw = (digitalRead(PIN_TRIP) == LOW);
  if (raw == rawLast) {
    if (stableCnt < DEBOUNCE_TICKS) stableCnt++;
  } else {
    rawLast   = raw;
    stableCnt = 0;
  }
  if (stableCnt >= DEBOUNCE_TICKS) return raw;
  return tripState;
}

/* ==================== AP 页面 ==================== */
static const char INDEX_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP-01S 配网</title>
<style>
*{box-sizing:border-box}
body{font-family:-apple-system,"Microsoft YaHei",sans-serif;max-width:430px;margin:0 auto;padding:20px;background:#f4f5f7;color:#222}
h2{font-size:19px;margin:0 0 4px}
.sub{font-size:12px;color:#888;margin-bottom:16px}
label{display:block;margin:14px 0 6px;font-size:13px;color:#555}
input,select{width:100%;padding:11px;border:1px solid #d0d0d0;border-radius:8px;font-size:15px;background:#fff}
button{width:100%;padding:13px;border:0;border-radius:8px;font-size:16px;color:#fff}
.b1{background:#2b7de9;margin-top:22px}
.b2{background:#8a8f99;margin-top:10px}
.b3{background:#d9534f;margin-top:10px}
.hint{font-size:12px;color:#999;margin-top:16px;line-height:1.6}
hr{border:0;border-top:1px solid #e2e4e8;margin:24px 0}
</style></head><body>
<h2>ESP-01S 跳闸探针</h2>
<div class="sub">设备 %DEV%</div>
<form method="post" action="/save">
<label>WiFi 名称</label>
<select name="ssid">%SCAN%</select>
<label>WiFi 密码</label>
<input name="pass" type="password" placeholder="%PASSPH%">
<label>MQTT 服务器</label>
<input name="host" value="%HOST%" placeholder="192.168.1.10">
<label>MQTT 端口</label>
<input name="port" value="%PORT%">
<label>设备 ID</label>
<input name="dev" value="%DEV%">
<label>MQTT 用户名（可选）</label>
<input name="user" value="%USER%">
<label>MQTT 密码（可选）</label>
<input name="mpass" type="password" placeholder="%MPASSPH%">
<button class="b1" type="submit">保存并重启</button>
</form>

<hr>

<form method="post" action="/clearwifi" onsubmit="return confirm('只清 WiFi？MQTT 配置会保留')">
<button class="b2" type="submit">只清 WiFi 配置</button>
</form>

<form method="post" action="/factory" onsubmit="return confirm('恢复出厂？全部配置将回到默认值')">
<button class="b3" type="submit">恢复出厂设置</button>
</form>

<div class="hint">
不联网也能清：短接 GPIO2 到 GND<br>
按 8-30 秒松手 = 只清 WiFi<br>
按满 30 秒松手 = 恢复出厂<br>
（先上电等 3 秒再短接）
</div>
</body></html>
)HTML";

void startAP() {
  mode = M_AP;

  WiFi.mode(WIFI_AP);
  String apName = "ESP01S-";
  apName += String(ESP.getChipId() & 0xFFFF, HEX);
  WiFi.softAP(apName.c_str(), "");
  delay(200);

  dnsServer.start(53, "*", WiFi.softAPIP());

  webServer.on("/", HTTP_GET, []() {
    String page = FPSTR(INDEX_HTML);

    String scan = "";
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; i++) {
      String ssid = WiFi.SSID(i);
      scan += "<option value=\"" + ssid + "\"";
      if (ssid == String(cfg.ssid)) scan += " selected";
      scan += ">" + ssid + " (" + String(WiFi.RSSI(i)) + "dBm)</option>";
    }
    if (cfg.ssid[0]) {
      scan = "<option value=\"" + String(cfg.ssid) + "\" selected>当前：" + String(cfg.ssid) + "</option>" + scan;
    }

    page.replace("%DEV%",     String(cfg.dev));
    page.replace("%SCAN%",    scan);
    page.replace("%PASSPH%",  cfg.pass[0] ? "已保存，留空不改" : "输入 WiFi 密码");
    page.replace("%HOST%",    String(cfg.host));
    page.replace("%PORT%",    String(cfg.port));
    page.replace("%USER%",    String(cfg.user));
    page.replace("%MPASSPH%", cfg.mpass[0] ? "已保存，留空不改" : "可选");

    webServer.send(200, "text/html; charset=utf-8", page);
  });

  webServer.on("/save", HTTP_POST, []() {
    String s;
    s = webServer.arg("ssid");  if (s.length()) { memset(cfg.ssid, 0, sizeof(cfg.ssid)); strncpy(cfg.ssid, s.c_str(), sizeof(cfg.ssid) - 1); }
    s = webServer.arg("pass");  if (s.length()) { memset(cfg.pass, 0, sizeof(cfg.pass)); strncpy(cfg.pass, s.c_str(), sizeof(cfg.pass) - 1); }
    s = webServer.arg("host");  if (s.length()) { memset(cfg.host, 0, sizeof(cfg.host)); strncpy(cfg.host, s.c_str(), sizeof(cfg.host) - 1); }
    s = webServer.arg("dev");   if (s.length()) { memset(cfg.dev,  0, sizeof(cfg.dev));  strncpy(cfg.dev,  s.c_str(), sizeof(cfg.dev) - 1); }
    s = webServer.arg("user");  if (s.length()) { memset(cfg.user, 0, sizeof(cfg.user)); strncpy(cfg.user, s.c_str(), sizeof(cfg.user) - 1); }
    s = webServer.arg("mpass"); if (s.length()) { memset(cfg.mpass,0, sizeof(cfg.mpass));strncpy(cfg.mpass,s.c_str(), sizeof(cfg.mpass) - 1); }

    long port = webServer.arg("port").toInt();
    if (port > 0 && port < 65536) cfg.port = (uint16_t)port;

    bool ok = saveConfig();

    webServer.send(200, "text/html; charset=utf-8",
      String("<meta charset='utf-8'><body style='font-family:sans-serif;padding:30px;text-align:center'>"
             "<h3>") + (ok ? "已保存" : "保存失败，请重试") + "</h3>"
             "<p>设备重启中，请把手机切回原来的 WiFi</p></body>");
    delay(600);
    ESP.restart();
  });

  webServer.on("/clearwifi", HTTP_POST, []() {
    webServer.send(200, "text/html; charset=utf-8",
      "<meta charset='utf-8'><body style='font-family:sans-serif;padding:30px;text-align:center'>"
      "<h3>WiFi 已清除</h3><p>设备重启后开热点，重新配网</p></body>");
    delay(500);
    doClearWifi();
  });

  webServer.on("/factory", HTTP_POST, []() {
    webServer.send(200, "text/html; charset=utf-8",
      "<meta charset='utf-8'><body style='font-family:sans-serif;padding:30px;text-align:center'>"
      "<h3>已恢复出厂</h3><p>设备重启后开热点</p></body>");
    delay(500);
    doFactoryReset();
  });

  webServer.onNotFound([]() {
    webServer.sendHeader("Location", "http://192.168.4.1/", true);
    webServer.send(302, "text/plain", "");
  });

  webServer.begin();
  tApRetry = millis();

  Serial.print("[ap] ssid: ESP01S-");
  Serial.println(ESP.getChipId() & 0xFFFF, HEX);
}

/* ==================== MQTT ==================== */
void ensureMqtt() {
  if (mqtt.connected()) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() - tMqttTry < 3000) return;
  tMqttTry = millis();

  logs("[mqtt] connecting...");

  bool ok;
  if (strlen(cfg.user) == 0) ok = mqtt.connect(cfg.dev, tLwt, 1, true, "offline");
  else                       ok = mqtt.connect(cfg.dev, cfg.user, cfg.mpass, tLwt, 1, true, "offline");

  if (ok) {
    logs("[mqtt] connected");
    mqtt.publish(tLwt, "online", true);
    mqtt.subscribe(tRelaySet, 1);
    mqtt.publish(tState, tripState ? "trip" : "normal", true);
    mqtt.publish(tRelayState, relayState ? "ON" : "OFF", true);
  } else {
    logs("[mqtt] failed");
  }
}

/* ==================== 初始化 ==================== */
void setup() {
  // 只开 TX，不占用 GPIO3
  Serial.begin(115200, SERIAL_8N1, SERIAL_TX_ONLY);
  delay(50);
  Serial.println();
  Serial.println("[boot] ESP-01S probe v0.3");
  Serial.print("[boot] clear pin: >= ");
  Serial.print(CLEAR_WIFI_MS / 1000);
  Serial.print("s clear wifi, >= ");
  Serial.print(FACTORY_MS / 1000);
  Serial.println("s factory reset");

  // 取 MAC 作为出厂设备 ID
  WiFi.persistent(false);          // 不把 WiFi 配置反复写 Flash
  WiFi.mode(WIFI_STA);
  delay(10);
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(gDefaultDev, sizeof(gDefaultDev), "%02X%02X%02X%02X%02X%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

  Serial.print("[boot] MAC=");
  Serial.print(WiFi.macAddress());
  Serial.print("  dev=");
  Serial.println(gDefaultDev);

  pinMode(PIN_TRIP, INPUT_PULLUP);
  // GPIO2 只有板载 LED 经 2k2 到 VCC，高阻输入时电平不确定，
  // 必须开内部上拉，否则会一直读到低，被误判为"一直按住"
  pinMode(PIN_CLEAR, INPUT_PULLUP);
  delay(5);
  Serial.print("[boot] GPIO2 idle level = ");
  Serial.println(digitalRead(PIN_CLEAR));

  digitalWrite(PIN_RELAY, HIGH);   // 先写电平再设输出，避免上电误吸合
  pinMode(PIN_RELAY, OUTPUT);
  digitalWrite(PIN_RELAY, HIGH);

  loadConfig();
  buildTopics();

  Serial.print("[cfg] dev=");  Serial.println(cfg.dev);
  Serial.print("[cfg] host="); Serial.print(cfg.host);
  Serial.print(":");           Serial.println(cfg.port);

  delay(30);
  tripState = readTripDebounced();

  if (!cfg.ssid[0]) {
    logs("[cfg] no wifi, going to AP");
    startAP();
    return;
  }

  logs("[wifi] connecting...");
  WiFi.begin(cfg.ssid, cfg.pass);
  tConnect = millis();
  mode = M_CONNECT;

  mqtt.setServer(cfg.host, cfg.port);
  mqtt.setCallback(onMqttMessage);
  mqtt.setKeepAlive(30);
  mqtt.setBufferSize(256);

  lastBeat = millis();
}

/* ==================== 主循环 ==================== */
void loop() {
  pollClearPin();

  if (mode == M_AP) {
    dnsServer.processNextRequest();
    webServer.handleClient();

    if (millis() - tApRetry >= AP_RETRY_MS && cfg.ssid[0]) {
      tApRetry = millis();
      logs("[ap] retry sta...");
      WiFi.begin(cfg.ssid, cfg.pass);
      unsigned long t0 = millis();
      while (millis() - t0 < 8000) {
        if (WiFi.status() == WL_CONNECTED) break;
        delay(100);
      }
      if (WiFi.status() == WL_CONNECTED) {
        logs("[ap] sta ok");
        dnsServer.stop();
        webServer.stop();
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        mqtt.setServer(cfg.host, cfg.port);
        mqtt.setCallback(onMqttMessage);
        mqtt.setKeepAlive(30);
        mqtt.setBufferSize(256);
        mode = M_ONLINE;
        lastBeat = millis();
      }
    }
    delay(TICK_MS);
    return;
  }

  if (mode == M_CONNECT) {
    if (WiFi.status() == WL_CONNECTED) {
      mode = M_ONLINE;
      logs("[wifi] connected");
    } else if (millis() - tConnect > WIFI_TIMEOUT_MS) {
      logs("[wifi] timeout, going to AP");
      WiFi.disconnect(true);
      startAP();
      return;
    }
  }

  if (mode == M_ONLINE) {
    if (WiFi.status() != WL_CONNECTED) {
      mode = M_CONNECT;
      tConnect = millis();
      logs("[wifi] lost");
    }
    ensureMqtt();
    if (mqtt.connected()) mqtt.loop();
  }

  bool now = readTripDebounced();
  if (now != tripState) {
    tripState = now;
    logs(now ? "[evt] TRIP" : "[evt] NORMAL");
    if (mqtt.connected()) mqtt.publish(tState, now ? "trip" : "normal", true);
  }

  if (millis() - lastBeat >= BEAT_MS) {
    lastBeat = millis();
    if (mqtt.connected()) mqtt.publish(tBeat, "1", false);
  }

  delay(TICK_MS);
}
