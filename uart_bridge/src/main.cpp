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
static uint16_t gStaFails  = 0;     /* 连续失败轮数（一轮 = 扫描 → 试所有候选） */
static uint32_t gBootAt    = 0;     /* 开机时刻，回滚计时用 */

/* 连接状态机：扫描 → 在已记住的 WiFi 里挑 RSSI 最强 → 连；超时换下一组 */
enum { ST_WAIT = 0, ST_SCANNING, ST_CONNECTING };
static uint8_t  gStaState = ST_WAIT;
static uint32_t gStaTimer = 0;
static int8_t   gCand[WIFI_MAX + 1];
static uint8_t  gCandCnt  = 0;
static uint8_t  gCandIx   = 0;
static const char* gCandSsid[WIFI_MAX + 1];   /* 候选表：cfg 当前项 + 书里其它项 */
static const char* gCandPass[WIFI_MAX + 1];
static bool     gConnChecked = false;         /* 本次连接是否已做过"连上校验/入书" */
static bool     gOnCfgSsid   = false;         /* 连上的网络是不是 cfg.ssid */

/* 重置键状态机 */
static bool     gArmed      = false;  /* 必须先见过高电平才武装 */
static bool     gHeld       = false;
static uint8_t  gLevel      = 0;      /* 0 未触发 / 1 已清凭据 / 2 已出厂 */
static bool     gRawLast    = true;
static uint32_t gRawChange  = 0;
static uint32_t gDownAt     = 0;

static void enterAp(uint32_t now);

/* ==================== 通用 GPIO 通道（v0.3.5） ==================== */
/* 外部只认通道号 gpio0 / gpio1，不认脚号；换板子只改这张映射表。
   通道 0 → GPIO0（空的 strapping 脚）
   通道 1 → GPIO2（与重置键/板载蓝灯共用：输出模式下按键判定暂停，回 in 即恢复）
   状态只在 RAM 里，不存盘；重启一律回到 in（INPUT_PULLUP），保证 strapping 脚上电为高。 */
static const uint8_t kGpioPin[GPIO_CH_MAX] = { 0, 2 };
static int8_t  gGpioState[GPIO_CH_MAX]     = { -1, -1 };   /* -1=in, 0=输出低, 1=输出高 */
static uint8_t gKeyCh = 1;                                 /* 重置键挂的是通道 1（GPIO2） */

static void keyResetState(uint32_t now);

int8_t gpioGet(uint8_t ch) {
  if (ch >= GPIO_CH_MAX) return -2;
  return gGpioState[ch];
}

int8_t gpioSet(uint8_t ch, int8_t val) {
  if (ch >= GPIO_CH_MAX || val < -1 || val > 1) return -2;
  uint8_t pin = kGpioPin[ch];
  if (val < 0) {
    pinMode(pin, INPUT_PULLUP);
  } else {
    digitalWrite(pin, val ? HIGH : LOW);
    pinMode(pin, OUTPUT);
  }
  gGpioState[ch] = val;
  /* 重置键所在的通道被切到输出（或切回输入）：按键状态机清零重来，
     避免把输出电平当按键、或带旧的按住计时 → 输出态干脆不判键 */
  if (ch == gKeyCh) keyResetState(millis());
  return gGpioState[ch];
}

/* ==================== 动作 ==================== */

static void staResetState(uint32_t now) {
  gStaState = ST_WAIT;
  gStaTimer = now;
  gCandCnt  = 0;
  gCandIx   = 0;
}

static void startSta(uint32_t now) {
  WiFi.mode(WIFI_STA);
  gNextSta = now + STA_RETRY_MS;
  gLastHb  = 0;
  staResetState(now);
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
  staResetState(millis());
  gLastHb  = 0;
}

static void doClearSecrets() {
  cfgClearSecrets();                /* ssid / pass / mpass + WiFi 书 + token */
  cfgSave();
  enterAp(millis());                /* 就地进 AP，不重启 */
}

static void doFactoryReset() {
  cfgDefaults(cfg);
  cfgDeriveDevid();
  cfgSave();
  nbClearWifi();
  nbSave();
  enterAp(millis());
}

/* ==================== STA 就近连接 ==================== */
/* 扫描（异步，不阻塞 loop）→ 候选 = cfg 当前项 + 书里记住的组，按 RSSI 从强到弱排 → 逐个连，
   单组 15 秒超时换下一组 → 一轮都失败就等 5 秒再扫。
   只有真连上（且连的就是 cfg.ssid）才把 cfg.ssid/pass 收进 WiFi 书 —— 没连成功过的网络不进书。
   远程改过 WiFi 时（nb.rbPending）加一条回滚：开机 60 秒改后的 SSID 还没连上 → 退回上一组。 */

static void staBeginCand() {
  int idx = gCand[gCandIx];                 /* gCand[] 是按 RSSI 排过序的候选下标表 */
  WiFi.disconnect();
  WiFi.begin(gCandSsid[idx], gCandPass[idx]);
  if (DBG_SERIAL) {
    Serial.print(F("[STA] begin ix=")); Serial.print((int)gCandIx);
    Serial.print(F(" ssid=")); Serial.print(gCandSsid[idx]);
    Serial.print(F(" passlen=")); Serial.println((int)strlen(gCandPass[idx]));
  }
}

/* 回滚：远程刚改的 WiFi 60 秒内没连上（包括连到书里别的旧网络、不是改后的那个）→
   退回上一组并重启。改后的那组没连上过、从没进书，没什么要清的；旧一组在书里也没动过。 */
static void staDoRollback() {
  memset(cfg.ssid, 0, sizeof(cfg.ssid));
  strncpy(cfg.ssid, nb.prevSsid, sizeof(cfg.ssid) - 1);
  memset(cfg.pass, 0, sizeof(cfg.pass));
  strncpy(cfg.pass, nb.prevPass, sizeof(cfg.pass) - 1);
  cfgSave();
  nb.rbPending = 0;
  nbSave();
  ESP.restart();
}

/* 连上了：确认是不是 cfg.ssid；是的话算验证通过 → 收进书 + 撤回滚标记 */
static void staOnConnected() {
  gConnChecked = true;
  gOnCfgSsid = (WiFi.SSID() == String(cfg.ssid));
  if (gOnCfgSsid) {
    int ix = nbFind(cfg.ssid);
    bool dirty = (ix < 0) || (strcmp(nb.items[ix].pass, cfg.pass) != 0);
    if (dirty) nbUpsert(cfg.ssid, cfg.pass);
    if (nb.rbPending) { nb.rbPending = 0; dirty = true; }
    if (dirty) nbSave();
  }
}

static void staTick(uint32_t now) {
  if (WiFi.status() == WL_CONNECTED) {
    gStaFails = 0;
    if (!gConnChecked) staOnConnected();
    if (nb.rbPending && !gOnCfgSsid && nb.prevSsid[0] && now - gBootAt >= ROLLBACK_MS)
      staDoRollback();                                  /* 连上的还是旧网络，新 WiFi 没验证通过 */
    gStaState = ST_WAIT;
    return;
  }
  gConnChecked = false;
  gOnCfgSsid   = false;

  if (nb.rbPending && nb.prevSsid[0] && now - gBootAt >= ROLLBACK_MS) staDoRollback();

  switch (gStaState) {
    case ST_WAIT:
      if ((int32_t)(now - gStaTimer) >= 0) {
        WiFi.scanDelete();
        WiFi.scanNetworks(true, true);          /* 异步扫描 */
        gStaState = ST_SCANNING;
        gStaTimer = now + WIFI_SCAN_MS;
      }
      break;

    case ST_SCANNING: {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) {
        if ((int32_t)(now - gStaTimer) >= 0) {  /* 扫太久，当这轮失败 */
          WiFi.scanDelete();
          gStaState = ST_WAIT;
          gStaTimer = now + WIFI_WAIT_MS;
          if (++gStaFails >= WIFI_FAIL_RESTART) ESP.restart();
        }
        break;
      }

      /* 扫完了（n>=0）。候选表：cfg 当前项（可能还没验证过、不在书里）+ 书里其它组，去重 */
      int nCand = 0;
      if (cfg.ssid[0] && cfg.pass[0]) {
        gCandSsid[nCand] = cfg.ssid;
        gCandPass[nCand] = cfg.pass;
        nCand++;
      }
      for (int i = 0; i < nb.cnt && nCand <= WIFI_MAX; i++) {
        if (strcmp(nb.items[i].ssid, cfg.ssid) == 0) continue;  /* 与 cfg 重复：以 cfg.ssid 的当前密码为准 */
        gCandSsid[nCand] = nb.items[i].ssid;
        gCandPass[nCand] = nb.items[i].pass;
        nCand++;
      }

      /* 对每个候选，找它在扫描结果里的最强 RSSI */
      if (DBG_SERIAL) {
        Serial.print(F("[STA] raw scan:"));
        for (int k = 0; k < n; k++) { Serial.print(" ["); Serial.print(WiFi.SSID(k)); Serial.print(","); Serial.print(WiFi.RSSI(k)); Serial.print("]"); }
        Serial.println();
      }
      gCandCnt = 0;
      if (n > 0 && nCand > 0) {
        int32_t best[WIFI_MAX + 1];
        for (int i = 0; i < nCand; i++) best[i] = -1000;
        for (int k = 0; k < n; k++) {
          String s = WiFi.SSID(k);
          int32_t r = WiFi.RSSI(k);
          for (int i = 0; i < nCand; i++)
            if (s == String(gCandSsid[i]) && r > best[i]) best[i] = r;
        }
        for (int i = 0; i < nCand; i++)
          if (best[i] > -1000) gCand[gCandCnt++] = (int8_t)i;
        if (DBG_SERIAL) {
          Serial.print(F("[STA] nCand=")); Serial.print(nCand);
          Serial.print(F(" best="));
          for (int i = 0; i < nCand; i++) { Serial.print((int)best[i]); Serial.print(","); }
          Serial.println();
        }
        /* 按信号从强到弱（插入排序，最多 9 条） */
        for (int i = 1; i < gCandCnt; i++) {
          int8_t c = gCand[i];
          int32_t b = best[c];
          int j = i - 1;
          while (j >= 0 && best[gCand[j]] < b) { gCand[j + 1] = gCand[j]; j--; }
          gCand[j + 1] = c;
        }
      }
      WiFi.scanDelete();

      if (DBG_SERIAL) {
        Serial.print(F("[STA] scan n=")); Serial.print(n);
        Serial.print(F(" book=")); Serial.print((int)nb.cnt);
        Serial.print(F(" cand=")); Serial.print((int)gCandCnt);
        Serial.print(F(" ssid=")); Serial.println(cfg.ssid);
      }

      if (gCandCnt == 0) {
        gStaState = ST_WAIT;
        gStaTimer = now + WIFI_WAIT_MS;
        if (++gStaFails >= WIFI_FAIL_RESTART) ESP.restart();
        break;
      }
      gCandIx = 0;
      staBeginCand();
      gStaState = ST_CONNECTING;
      gStaTimer = now + WIFI_TRY_MS;
      break;
    }

    case ST_CONNECTING:
      if ((int32_t)(now - gStaTimer) >= 0) {
        if ((uint8_t)(gCandIx + 1) < gCandCnt) {  /* 换下一组 */
          gCandIx++;
          staBeginCand();
          gStaTimer = now + WIFI_TRY_MS;
        } else {                                   /* 一轮结束 */
          gStaState = ST_WAIT;
          gStaTimer = now + WIFI_WAIT_MS;
          if (++gStaFails >= WIFI_FAIL_RESTART) ESP.restart();
        }
      }
      break;
  }
}

/* ==================== 重置键 ==================== */

static void keyResetState(uint32_t now) {
  gArmed = false;
  gHeld  = false;
  gLevel = 0;
  uint8_t pin = kGpioPin[gKeyCh];
  bool low = (gGpioState[gKeyCh] >= 0) ? false : (digitalRead(pin) == LOW);
  gRawLast   = low;
  gRawChange = now;
  if (DBG_SERIAL) {
    Serial.print(F("[CFG] key 状态已复位 armed=0 t=")); Serial.println(now);
  }
}

static void keyTick(uint32_t now) {
  if (gGpioState[gKeyCh] >= 0) return;                   /* 通道 1 被当输出占用：重置键暂停 */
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
  nbLoad();                                             /* 读 WiFi 书（旧配置在此迁入） */

  Serial.begin(cfg.baud, SERIAL_8N1);                   /* 切到配置的波特率 */
  cfgEchoAll("boot 从 Flash 读到的配置");

  WiFi.persistent(false);                               /* 不让 WiFi 栈反复写 Flash */
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);                   /* 实时转发，不省电 */
  delay(20);

  if (cfg.devid[0] == 0) { cfgDeriveDevid(); cfgSave(); }  /* 首次启动派生 devid */

  /* 先把所有 GPIO 通道置成 in（输入上拉）并复位按键状态机：
     既保证 strapping 脚上电为高，也避免 GPIO2 一开机读到低 */
  for (uint8_t i = 0; i < GPIO_CH_MAX; i++) {
    pinMode(kGpioPin[i], INPUT_PULLUP);
    gGpioState[i] = -1;
  }
  delay(5);
  keyResetState(millis());
  if (DBG_SERIAL) {
    Serial.print(F("[CFG] key 引脚开机电平="));
    Serial.println(digitalRead(PIN_KEY) ? F("HIGH(未按下)") : F("LOW(按下或对地)"));
  }

  bridgeInit();

  uint32_t now = millis();
  gBootAt = now;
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

  staTick(now);               /* 连上也跑：收尾回滚标记 / 到点回滚；没连上：扫描、逐组试 */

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
  }

  delay(1);
}
