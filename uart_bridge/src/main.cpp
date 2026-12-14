/*
 * uart_bridge v0.1.0 — 串口 ↔ MQTT 透明桥（ESP-01S）
 *
 * 引脚：
 *   GPIO1 (TX)  → 主机 RX      数据口，UART0
 *   GPIO3 (RX)  ← 主机 TX      数据口，UART0
 *   GPIO2       → 重置键(GND)  10 秒清凭据 / 30 秒恢复出厂；板载蓝灯随按下点亮
 *   GPIO0       → 烧录脚，运行期悬空
 *
 * 约定：数据口平时一个字节都不打调试信息；只有配网（AP）期间会打 [CFG] 回显，
 *       用来核对"网页上填的东西到底变成什么存进了设备"。发布版可关掉。
 */

#include <ESP8266WiFi.h>

#include "config.h"
#include "bridge.h"
#include "webcfg.h"

/* ==================== 运行状态 ==================== */

/* 正式版必须 false：数据口要留给主机。排查时改 true 再烧。 */
static const bool DBG_SERIAL = false;

static bool     gInAp      = false;
static uint32_t gNextSta   = 0;     /* 下一次尝试连 STA */
static uint32_t gNextProbe = 0;     /* AP 模式下后台试 STA */
static uint32_t gLastHb    = 0;
static uint16_t gStaFails  = 0;     /* 连续连不上 WiFi 的轮数 */

/* 重置键状态机 */
static bool     gArmed      = false;  /* 必须先见过高电平才武装 */
static bool     gHeld       = false;
static uint8_t  gLevel      = 0;      /* 0 未触发 / 1 已清凭据 / 2 已出厂 */
static bool     gRawLast    = true;
static uint32_t gRawChange  = 0;
static uint32_t gDownAt     = 0;

static void enterAp(uint32_t now);

/* ==================== 动作 ==================== */

static void startSta(uint32_t now) {
  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg.ssid, cfg.pass);
  gNextSta = now + STA_RETRY_MS;
  gLastHb  = 0;
}

static void enterAp(uint32_t now) {
  bridgeShutdown();                 /* 先挂 offline 再断开 */
  WiFi.disconnect(true);
  webcfgStart();
  gInAp      = true;
  gLastHb    = 0;
  gNextProbe = now;
}

static void leaveAp() {
  webcfgStop();
  gInAp = false;
  WiFi.begin(cfg.ssid, cfg.pass);
  gNextSta = millis() + STA_RETRY_MS;
  gLastHb  = 0;
}

static void doClearSecrets() {
  cfgClearSecrets();                /* ssid / pass / mpass */
  cfgSave();
  enterAp(millis());                /* 就地进 AP，不重启 */
}

static void doFactoryReset() {
  cfgDefaults(cfg);
  cfgDeriveDevid();
  cfgSave();
  enterAp(millis());
}

/* ==================== 重置键 ==================== */

static void keyTick(uint32_t now) {
  if (now < KEY_QUIET_MS) return;                       /* 上电静默，防毛刺 */

  bool pressed = (digitalRead(PIN_KEY) == LOW);   /* true = 按下（脚对地） */

  if (pressed != gRawLast) {
    gRawLast = pressed; gRawChange = now;
    if (DBG_SERIAL) {
      Serial.print(F("[CFG] key ")); Serial.print(pressed ? "按下(LOW)" : "松开(HIGH)");
      Serial.print(F("  t=")); Serial.println(now);
    }
  }

  if (!gArmed) {                                        /* 启动后必须先见到高电平 */
    if (!pressed && now - gRawChange >= KEY_SETTLE_MS) {
      gArmed = true;
      if (DBG_SERIAL) {
        Serial.print(F("[CFG] key 已武装（等按下） t=")); Serial.println(now);
      }
    }
    return;
  }

  if (!pressed) {                                       /* 松开：清零，允许下一次 */
    gHeld  = false;
    gLevel = 0;
    return;
  }

  if (!gHeld) {                                         /* 按下要稳定 KEY_SETTLE_MS 才算 */
    if (now - gRawChange < KEY_SETTLE_MS) return;
    gHeld  = true;
    gDownAt = now;
    if (DBG_SERIAL) {
      Serial.print(F("[CFG] key 开始计时按下 t=")); Serial.println(now);
    }
    return;
  }

  if (gLevel >= 2) return;                              /* 本次已出厂，按住不再触发 */

  uint32_t held = now - gDownAt;

  /* 到点即生效；继续按住会从"清凭据"升级到"恢复出厂" */
  if (held >= KEY_FACTORY_MS) {
    gLevel = 2;
    doFactoryReset();
    return;
  }
  if (held >= KEY_CLEAR_MS && gLevel == 0) {
    gLevel = 1;
    doClearSecrets();
    return;
  }
}

/* ==================== AP 后台试 STA ==================== */

static void apProbeTick(uint32_t now) {
  if (cfgWifiEmpty()) return;                           /* 没凭据就别试了 */

  if (WiFi.status() == WL_CONNECTED) { leaveAp(); return; }

  if ((int32_t)(now - gNextProbe) < 0) return;
  gNextProbe = now + AP_RETRY_MS;
  WiFi.begin(cfg.ssid, cfg.pass);                       /* 非阻塞发起 */
}

/* ==================== setup / loop ==================== */

void setup() {
  Serial.setRxBufferSize(512);                          /* 必须在 begin 之前 */
  Serial.begin(115200);                                 /* 先用固定波特率，好打印读配置的过程 */
  delay(50);
  if (DBG_SERIAL) {
    Serial.println();
    Serial.println(F("[CFG] ===== uart_bridge " FW_VERSION " 启动 ====="));
  }

  cfgLoad();                                            /* 读配置，波特率在里面 */

  Serial.begin(cfg.baud, SERIAL_8N1);                   /* 切到配置的波特率 */
  cfgEchoAll("boot 从 Flash 读到的配置");

  WiFi.persistent(false);                               /* 不让 WiFi 栈反复写 Flash */
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);                   /* 实时转发，不省电 */
  delay(20);

  if (cfg.devid[0] == 0) { cfgDeriveDevid(); cfgSave(); }  /* 首次启动派生 devid */

  pinMode(PIN_KEY, INPUT_PULLUP);
  delay(5);
  gRawLast = (digitalRead(PIN_KEY) == LOW);   /* true = 按下 */
  if (DBG_SERIAL) {
    Serial.print(F("[CFG] key 引脚开机电平="));
    Serial.println(digitalRead(PIN_KEY) ? F("HIGH(未按下)") : F("LOW(按下或对地)"));
  }

  bridgeInit();

  uint32_t now = millis();
  if (cfgWifiEmpty()) enterAp(now);                     /* 无 WiFi 凭据 → AP */
  else                startSta(now);

  ESP.wdtEnable(8000);                                  /* 看门狗：卡死 8 秒重启 */
}

void loop() {
  uint32_t now = millis();
  ESP.wdtFeed();

  {                                                     /* 调试：每秒打一次 GPIO2 真实状态 */
    static uint32_t nextDbg = 0;
    static const bool KEY_DBG = false;                  /* 排查完关掉，别占串口 */
    if (KEY_DBG && (int32_t)(now - nextDbg) >= 0) {
      nextDbg = now + 1000;
      Serial.print(F("[CFG] key t=")); Serial.print(now);
      Serial.print(F(" raw=")); Serial.print(digitalRead(PIN_KEY));
      Serial.print(F(" armed=")); Serial.print(gArmed ? 1 : 0);
      Serial.print(F(" held=")); Serial.print(gHeld ? 1 : 0);
      Serial.print(F(" lvl=")); Serial.println(gLevel);
    }
  }

  {                                                     /* 调试：每 10 秒报一次联网状态 */
    static uint32_t nextNet = 0;
    static const bool NET_DBG = DBG_SERIAL;
    if (NET_DBG && (int32_t)(now - nextNet) >= 0) {
      nextNet = now + 10000;
      Serial.print(F("[CFG] net st=")); Serial.print((int)WiFi.status());
      Serial.print(F(" ip=")); Serial.print(WiFi.localIP().toString());
      Serial.print(F(" rssi=")); Serial.print(WiFi.RSSI());
      Serial.print(F(" mqtt=")); Serial.print(bridgeConnected() ? 1 : 0);
      Serial.print(F(" tx=")); Serial.print((unsigned long)bridgeTxCount());
      Serial.print(F(" rx=")); Serial.println((unsigned long)bridgeRxCount());
    }
  }

  keyTick(now);

  if (gInAp) {
    webcfgLoop();
    bridgePump(now);          /* AP 期间也收串口，发不出去就计数，不让 UART 溢出 */
    apProbeTick(now);
    delay(1);
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    gStaFails = 0;
    bridgeTick(now);          /* MQTT 重连 + loop */
    bridgePump(now);          /* 串口 → 打包 → 发布 */
    if (bridgeConnected()) {
      if (gLastHb == 0) gLastHb = now;
      else if (now - gLastHb >= HB_MS) { gLastHb = now; bridgeHeartbeat(now); }
    } else {
      gLastHb = 0;
    }
  } else {
    bridgePump(now);
    if ((int32_t)(now - gNextSta) >= 0) {               /* 5 秒一轮，无限重试，永不进 AP */
      gNextSta = now + STA_RETRY_MS;
      if (++gStaFails >= WIFI_FAIL_RESTART) {           /* 连不上太久 → 重启再来一轮 */
        ESP.restart();
      }
      WiFi.begin(cfg.ssid, cfg.pass);
    }
  }

  delay(1);
}
