#include "bridge.h"
#include "config.h"

#include <ESP8266WiFi.h>
#include <PubSubClient.h>

/* ==================== topic ==================== */

static char tLog[96];
static char tCmd[96];
static char tStat[96];
static char tHb[96];
static char tCfg[96];   /* 远程配置口，和 cmd 分开：cmd 是透明数据，不能混控制指令 */
static char tHelp[96];  /* 帮助：<prefix>/<devid>/help，分片挂在 help/<name> */

static WiFiClient  netClient;
static PubSubClient mqtt(netClient);

/* ==================== 计数 ==================== */

static uint32_t gTx       = 0;   /* 上行消息数 */
static uint32_t gRx       = 0;   /* 下行命令数 */
static uint32_t gDropMsg  = 0;   /* 消息级丢弃：限流 / 截断 / 未连接 */
static uint32_t gLostByte = 0;   /* 环形缓冲溢出丢掉的字节数 */

/* ==================== 环形缓冲 ==================== */

static uint8_t rb[RING_SIZE];
static size_t  rbHead = 0, rbTail = 0, rbLen = 0;
static uint32_t gLastByteMs = 0;

static size_t rbAt(size_t i) { return (rbTail + i) % RING_SIZE; }

static void rbPush(uint8_t b) {
  if (rbLen == RING_SIZE) {          /* 满了：丢最旧 */
    rbTail = (rbTail + 1) % RING_SIZE;
    rbLen--;
    gLostByte++;
  }
  rb[rbHead] = b;
  rbHead = (rbHead + 1) % RING_SIZE;
  rbLen++;
}

static void rbSkip(size_t n) {
  if (n > rbLen) n = rbLen;
  rbTail = (rbTail + n) % RING_SIZE;
  rbLen -= n;
}

/* 在 [0, rbLen) 内找 '\n'，找到返回下标，否则 SIZE_MAX */
static size_t rbFindNl(size_t limit) {
  size_t n = rbLen < limit ? rbLen : limit;
  for (size_t i = 0; i < n; i++)
    if (rb[rbAt(i)] == '\n') return i;
  return SIZE_MAX;
}

/* ==================== 限流 ==================== */

static uint32_t gSecStart = 0;
static uint16_t gMsgInSec = 0;

static bool rateAllow(uint32_t now) {
  if (now - gSecStart >= 1000) { gSecStart = now; gMsgInSec = 0; }
  if (gMsgInSec >= RATE_PER_SEC) return false;
  gMsgInSec++;
  return true;
}

/* ==================== 发布 ==================== */

static uint32_t gLastDropReport = 0;

static void reportDrops(uint32_t now) {
  if (now - gLastDropReport < DROP_REPORT_MS) return;
  gLastDropReport = now;
  if (gDropMsg == 0 && gLostByte == 0) return;
  if (!mqtt.connected()) return;

  char s[48];
  if (gLostByte)
    snprintf(s, sizeof(s), "[BRIDGE] drop=%lu lost=%lu",
             (unsigned long)gDropMsg, (unsigned long)gLostByte);
  else
    snprintf(s, sizeof(s), "[BRIDGE] drop=%lu", (unsigned long)gDropMsg);

  mqtt.publish(tLog, (const uint8_t*)s, strlen(s), false);   /* 不受限流约束 */
  gDropMsg  = 0;
  gLostByte = 0;
}

/* 把 ring 里 [0,n) 发出去；trunc 为真时补截断标记 */
static bool publishSegment(size_t n, bool trunc, uint32_t now) {
  static char buf[MSG_MAX + 16];

  if (n > MSG_MAX) n = MSG_MAX;
  for (size_t i = 0; i < n; i++) buf[i] = rb[rbAt(i)];

  size_t len = n;
  if (trunc) {
    const char* mark = "...[trunc]";
    size_t m = strlen(mark);
    memcpy(buf + len, mark, m);
    len += m;
  }

  if (!mqtt.connected()) { gDropMsg++; return false; }
  if (!rateAllow(now))    { gDropMsg++; return false; }
  if (!mqtt.publish(tLog, (const uint8_t*)buf, len, false)) { gDropMsg++; return false; }

  gTx++;
  return true;
}

/* ==================== 串口 → MQTT ==================== */

void bridgePump(uint32_t now) {
  /* 一次 loop 最多取 256 字节，读满 UART 就返回，不阻塞 */
  int avail = Serial.available();
  if (avail > 0) {
    int take = avail > 256 ? 256 : avail;
    while (take-- > 0) {
      int b = Serial.read();
      if (b < 0) break;
      rbPush((uint8_t)b);
      gLastByteMs = now;
    }
  }

  /* 打包：优先按行，其次静默超时 */
  for (uint8_t guard = 0; guard < 8; guard++) {
    if (rbLen == 0) break;

    size_t nl = rbFindNl(rbLen);
    if (nl != SIZE_MAX) {
      if (nl > MSG_MAX) {                  /* 一行太长：截前 512 并标记 */
        publishSegment(MSG_MAX, true, now);
        rbSkip(nl + 1);
        gDropMsg++;
      } else {
        publishSegment(nl, false, now);
        rbSkip(nl + 1);
      }
      continue;
    }

    if (rbLen > MSG_MAX) {                 /* 一直没换行：整段截断 */
      publishSegment(MSG_MAX, true, now);
      rbSkip(MSG_MAX);
      gDropMsg++;
      continue;
    }

    if (rbLen >= IDLE_MIN_BYTES && now - gLastByteMs >= IDLE_FLUSH_MS) {
      publishSegment(rbLen, false, now);
      rbSkip(rbLen);
      continue;
    }
    break;
  }

  reportDrops(now);
}

/* ==================== 帮助分区 ====================
   文本全部放 PROGMEM（Flash），不占 RAM；每条 ≤ 500 字节，保证不超 MQTT 缓冲。
   键名用英文，解释用短中文。绝不写密码，host 只给格式不给真实地址。 */

static const char kHelpIdx[] PROGMEM =
"[help] uart_bridge " FW_VERSION "\n"
"订阅 <prefix>/<devid>/# 可一次收全\n"
"发 ? 到本 topic 重取全部；发分片名取单篇\n"
"分片: usage cmd cfg topic limit reset";

static const char kHelpUsage[] PROGMEM =
"[usage] 最小可用三步\n"
"1) 订阅 <prefix>/<devid>/# 看状态与日志\n"
"2) 发 <prefix>/<devid>/cmd，内容原样进串口\n"
"3) 发 <prefix>/<devid>/cfg  \"baud=9600\" 改参数\n"
"顺序: 先确认 stat=online，再发 cmd。";

static const char kHelpCmd[] PROGMEM =
"[cmd] 透明下行：payload 逐字节写进串口，不补换行、不加工\n"
"要换行请自己带 \\r\\n\n"
"QoS1 可能重复投递，主机侧要能容忍\n"
"上行超过 512 字节会截断，上行 20 条/秒限流";

static const char kHelpCfg[] PROGMEM =
"[cfg] k=v&k=v；?=查询(不验token)；非法值不生效，回执写 xxx=非法\n"
"baud=9600  立即生效\n"
"prefix/devid/host/port/user/mpass  存盘后重启\n"
"ssid=xx&pass=yy  改WiFi：连上才入记列表，60秒连不上回滚\n"
"token=xx  开放态签发；之后写操作都要带 token=xx\n"
"token=旧&newtoken=新  私有态轮换\n"
"tokenclear=1&token=当前  清token回开放态\n"
"gpio0/1=0|1|in  通用GPIO通道(0低/1高/in输入上拉)，不存盘、重启回in；gpio1输出时重置键停用\n"
"save=0  只改本次，重启回原值\n"
"scan  列附近WiFi(只读诊断)";

static const char kHelpTopic[] PROGMEM =
"[topic] log← 日志与上行数据  cmd→ 串口下行  stat← online|offline(retain)\n"
"hb← 每 60 秒一条 JSON(含 ip/ssid 当前连的网)   cfg→ 远程配置   help← 本帮助\n"
"prefix 限 [a-z0-9_-] 1-16；devid 同上 1-24，兼作 clientId 不可与别人重复\n"
"改 prefix 后旧前缀的 retain 消息要在 Broker 手动清";

static const char kHelpLimit[] PROGMEM =
"[limit] 单条上行 ≤512 字节，超长截断并补 ...[trunc]\n"
"限流 20 条/秒；无换行时静默 30ms 且累计 ≥20 字节才打包\n"
"串口无流控，高速灌入可能丢字节，不承诺字节零丢失";

static const char kHelpReset[] PROGMEM =
"[reset] 重置键接 GPIO2 与 GND\n"
"满 10 秒：清 WiFi、全部已记住的 WiFi、Broker 密码与 token，其它配置保留，到点即生效\n"
"满 30 秒：恢复出厂\n"
"配网热点 UARTBRIDGE-<chipid 后 4 位>，浏览器开 192.168.4.1\n"
"上电时不要按住按键";

struct HelpSec { const char* name; const char* text; };
static const HelpSec kHelpSecs[] = {
  {"usage", kHelpUsage},
  {"cmd",   kHelpCmd},
  {"cfg",   kHelpCfg},
  {"topic", kHelpTopic},
  {"limit", kHelpLimit},
  {"reset", kHelpReset},
};
static const int kHelpSecCnt = sizeof(kHelpSecs) / sizeof(kHelpSecs[0]);

/* 发一条帮助消息：name 为空 = 目录本身。全部 retain，新订阅者一连就收到。 */
static void publishHelpMsg(const char* name, const char* text) {
  if (!mqtt.connected()) return;
  static char buf[700];                 /* MQTT 缓冲 768，扣掉 topic 后最多约 700 */
  size_t n = strlen_P(text);
  if (n >= sizeof(buf)) n = sizeof(buf) - 1;
  memcpy_P(buf, text, n);

  char topic[112];
  if (name && name[0]) snprintf(topic, sizeof(topic), "%s/%s", tHelp, name);
  else                 snprintf(topic, sizeof(topic), "%s", tHelp);
  mqtt.publish(topic, (const uint8_t*)buf, n, true);
}

static void publishAllHelp() {
  publishHelpMsg("", kHelpIdx);
  for (int i = 0; i < kHelpSecCnt; i++) publishHelpMsg(kHelpSecs[i].name, kHelpSecs[i].text);
}

/* MQTT → 串口 */
static void publishLog(const String& s) {
  if (!mqtt.connected()) return;
  mqtt.publish(tLog, (const uint8_t*)s.c_str(), s.length(), false);
}

/* ---- 远程配置：<prefix>/<devid>/cfg ----
   payload 形如 baud=9600&save=1，和配网页表单同一套写法；空或 "?" = 查询当前配置。
   支持：baud / prefix / devid / host / port / user / mpass / save
   save=0 只改运行期不写 Flash；默认写。改 prefix/devid/host/port/user/mpass 需要重连或重建
   topic，统一走"存盘后重启"，避免半套配置生效。 */

static String cfgSummary() {
  String s = F("[CFG] baud=");
  s += String((unsigned long)cfg.baud);
  s += F(" prefix="); s += cfg.prefix;
  s += F(" devid=");  s += cfg.devid;
  s += F(" host=");   s += cfg.host;
  s += F(":");        s += String((unsigned)cfg.port);
  s += F(" user=");   s += (cfg.user[0] ? cfg.user : "(空)");
  s += F(" mpass=");  s += (cfg.mpass[0] ? "(已设)" : "(空)");   /* 不回明文 */
  s += F(" token=");  s += (nb.token[0] ? "(已设)" : "(空)");    /* 不回明文 */
  s += F(" wifi=");   s += String((unsigned)nb.cnt); s += F("组"); /* 不列 SSID */
  for (uint8_t i = 0; i < GPIO_CH_MAX; i++) {
    int8_t st = gpioGet(i);
    s += F(" gpio"); s += String((unsigned)i); s += F("=");
    if (st < 0) s += F("in"); else s += String((int)st);
  }
  return s;
}

static void handleCfg(const char* body) {
  String in = body;
  in.trim();

  /* 查询不验 token：只读、不回密码/SSID（用户已确认） */
  if (in.length() == 0 || in == "?") { publishLog(cfgSummary()); return; }

  /* scan：同步扫一次附近 WiFi（约 2~3 秒，期间 MQTT 可能短暂卡顿），按信号强弱列前 8 个。
     只读诊断命令，不验 token；密码不回，已记住的网络标 *。 */
  if (in == "scan") {
    publishLog(F("[CFG] scan 扫附近 WiFi…"));
    int n = WiFi.scanNetworks(false, true);
    String out = F("[CFG] scan ");
    if (n <= 0) {
      out += F("没扫到网络(或扫描失败)");
    } else {
      String ss[16]; int32_t rs[16]; int m = 0;
      for (int k = 0; k < n; k++) {
        String s = WiFi.SSID(k);
        if (s.length() == 0) continue;                 /* 隐藏 SSID 不列 */
        int32_t r = WiFi.RSSI(k);
        int j = -1;
        for (int i = 0; i < m; i++) if (ss[i] == s) { j = i; break; }
        if (j >= 0) { if (r > rs[j]) rs[j] = r; }
        else if (m < 16) { ss[m] = s; rs[m] = r; m++; }
      }
      /* 按 RSSI 从强到弱 */
      for (int i = 1; i < m; i++) {
        String s = ss[i]; int32_t r = rs[i]; int j = i - 1;
        while (j >= 0 && rs[j] < r) { ss[j + 1] = ss[j]; rs[j + 1] = rs[j]; j--; }
        ss[j + 1] = s; rs[j + 1] = r;
      }
      out += String(n); out += F("个:");
      int shown = 0;
      for (int i = 0; i < m && shown < 8; i++) {
        out += F(" ");
        out += ss[i];
        out += F("("); out += String((long)rs[i]); out += F(")");
        if (nbFind(ss[i].c_str()) >= 0) out += F("*");
        shown++;
      }
    }
    WiFi.scanDelete();
    publishLog(out);
    return;
  }

  /* 第一遍：只取 token / newtoken / tokenclear，判断是不是"纯 token 命令"
     token= 在私有态是当前令牌（用于校验）；newtoken= 是要换上的新令牌。 */
  String tokGiven; bool tokPresent = false;
  String newTok;   bool newTokPresent = false;
  bool clearTok = false; bool hasWrite = false;
  {
    int start = 0;
    while (start < (int)in.length()) {
      int amp = in.indexOf('&', start);
      if (amp < 0) amp = (int)in.length();
      String kv = in.substring(start, amp);
      start = amp + 1;
      int eq = kv.indexOf('=');
      if (eq <= 0) continue;
      String k = kv.substring(0, eq); k.trim();
      String v = kv.substring(eq + 1); v.trim();
      if (k == "token")           { tokGiven = v; tokPresent = true; }
      else if (k == "newtoken")   { newTok = v; newTokPresent = true; }
      else if (k == "tokenclear") clearTok = (v == "1" || v == "true");
      else if (k != "save")       hasWrite = true;
    }
  }

  bool locked = (nb.token[0] != 0);
  bool tokOk  = locked && tokPresent && tokGiven == String(nb.token);

  /* 清除 token：要带当前 token；一条命令只干这一件事 */
  if (clearTok) {
    if (!locked) { publishLog(F("[CFG] token=本来就是空")); return; }
    if (!tokOk)  { publishLog(F("[CFG] 拒绝：token 不对")); return; }
    memset(nb.token, 0, sizeof(nb.token));
    nbSave();
    publishLog(F("[CFG] token=已清（回到开放态）"));
    return;
  }

  /* 签发 / 轮换 token：单独一条命令（不混其它写键）
     开放态：token=<新> 或 newtoken=<新> 均可
     私有态：必须带当前 token=<旧>，并用 newtoken=<新> 换上新令牌 */
  if ((tokPresent || newTokPresent) && !hasWrite) {
    String target = newTokPresent ? newTok : tokGiven;
    if (locked && !tokOk)       { publishLog(F("[CFG] 拒绝：token 不对")); return; }
    if (target.length() == 0)   { publishLog(F("[CFG] token=非法(为空)")); return; }
    if (!cfgValidToken(target.c_str())) {
      publishLog(F("[CFG] token=非法(1-32 位 a-z0-9_-)")); return;
    }
    if (target == String(nb.token)) { publishLog(F("[CFG] token=未变")); return; }
    memset(nb.token, 0, sizeof(nb.token));
    strncpy(nb.token, target.c_str(), sizeof(nb.token) - 1);
    nbSave();
    /* 永不回显明文：签发者自己知道签了什么 */
    publishLog(F("[CFG] token=已设"));
    return;
  }

  /* 普通写操作：私有态必须带对 token，整条拒绝、一个字节都不改 */
  if (locked && !tokOk) { publishLog(F("[CFG] 拒绝：token 不对")); return; }

  bool     save     = true;
  bool     needBoot = false;      /* 改了要重连/换 topic 的项 */
  bool     netChanged = false;    /* WiFi 书/回滚信息变了，要 nbSave() */
  String   ack      = F("[CFG]");
  bool     anyOk    = false;
  bool     cfgDirty = false;      /* 真有配置项变了，才需要存盘；gpio 不存盘 */
  String   newSsid, newPass;      /* WiFi 两项先收着，循环完统一处理 */
  bool     hasSsid = false, hasPass = false;

  int start = 0;
  while (start < (int)in.length()) {
    int amp = in.indexOf('&', start);
    if (amp < 0) amp = (int)in.length();
    String kv = in.substring(start, amp);
    start = amp + 1;

    int eq = kv.indexOf('=');
    if (eq <= 0) continue;
    String k = kv.substring(0, eq); k.trim();
    String v = kv.substring(eq + 1); v.trim();

    if (k == "save") {
      save = (v != "0");
    } else if (k == "token" || k == "newtoken" || k == "tokenclear") {
      /* 第一遍已处理 */
    } else if (k == "ssid") {
      newSsid = v; hasSsid = true;
    } else if (k == "pass") {
      newPass = v; hasPass = true;
    } else if (k == "baud") {
      long b = v.toInt();
      if (!cfgValidBaud((uint32_t)b)) {
        ack += F(" baud=非法"); continue;
      }
      if ((uint32_t)b != cfg.baud) {
        uint32_t old = cfg.baud;
        cfg.baud = (uint32_t)b;
        bridgeSetBaud(cfg.baud);          /* 立刻生效，不用重启 */
        ack += F(" baud:"); ack += String((unsigned long)old);
        ack += F("->");     ack += String((unsigned long)cfg.baud);
        anyOk = true; cfgDirty = true;
      } else {
        ack += F(" baud=未变");
      }
    } else if (k == "prefix") {
      if (!cfgValidPrefix(v.c_str())) { ack += F(" prefix=非法"); continue; }
      if (v != cfg.prefix) {
        memset(cfg.prefix, 0, sizeof(cfg.prefix));
        strncpy(cfg.prefix, v.c_str(), sizeof(cfg.prefix) - 1);
        ack += F(" prefix="); ack += v;
        needBoot = true; anyOk = true; cfgDirty = true;
      }
    } else if (k == "devid") {
      if (!cfgValidDevid(v.c_str())) { ack += F(" devid=非法"); continue; }
      if (v != cfg.devid) {
        memset(cfg.devid, 0, sizeof(cfg.devid));
        strncpy(cfg.devid, v.c_str(), sizeof(cfg.devid) - 1);
        ack += F(" devid="); ack += v;
        needBoot = true; anyOk = true; cfgDirty = true;
      }
    } else if (k == "host") {
      if (v.length() == 0 || v.length() >= (int)sizeof(cfg.host)) { ack += F(" host=非法"); continue; }
      if (v != cfg.host) {
        memset(cfg.host, 0, sizeof(cfg.host));
        strncpy(cfg.host, v.c_str(), sizeof(cfg.host) - 1);
        ack += F(" host="); ack += v;
        needBoot = true; anyOk = true; cfgDirty = true;
      }
    } else if (k == "port") {
      long p = v.toInt();
      if (p <= 0 || p > 65535) { ack += F(" port=非法"); continue; }
      if ((uint16_t)p != cfg.port) {
        cfg.port = (uint16_t)p;
        ack += F(" port="); ack += String((unsigned)cfg.port);
        needBoot = true; anyOk = true; cfgDirty = true;
      }
    } else if (k == "user" || k == "mpass") {
      char* dst = (k == "user") ? cfg.user : cfg.mpass;
      size_t cap = (k == "user") ? sizeof(cfg.user) : sizeof(cfg.mpass);
      if (v.length() >= (int)cap) { ack += F(" "); ack += k; ack += F("=太长"); continue; }
      if (v != dst) {
        memset(dst, 0, cap);
        strncpy(dst, v.c_str(), cap - 1);
        ack += F(" "); ack += k; ack += F("=已改");
        needBoot = true; anyOk = true; cfgDirty = true;
      }
    } else if (k.startsWith("gpio")) {
      /* 通用 GPIO 通道：gpio0 / gpio1 …，值 0 / 1 / in。只改运行期，不存盘。
         通道号 → 实际引脚由 main.cpp 映射表决定，对外不暴露脚号。 */
      String idx = k.substring(4);
      bool digits = idx.length() > 0;
      for (unsigned i = 0; i < idx.length(); i++) if (!isDigit(idx[i])) digits = false;
      long ch = digits ? idx.toInt() : -1;
      int8_t val = -9;
      if (v == "in") val = -1;
      else if (v == "0") val = 0;
      else if (v == "1") val = 1;
      if (!digits || ch < 0 || ch >= GPIO_CH_MAX || val == -9) {
        ack += F(" "); ack += k; ack += F("=非法");
        continue;
      }
      gpioSet((uint8_t)ch, val);
      ack += F(" "); ack += k; ack += F("="); ack += v;
      anyOk = true;                 /* 只改运行期，不触发存盘 */
    } else {
      ack += F(" "); ack += k; ack += F("=不认识");
    }
  }

  /* WiFi 变更：ssid / pass 收齐后统一处理 */
  if (hasSsid || hasPass) {
    String s2 = hasSsid ? newSsid : String(cfg.ssid);
    String p2;
    if (hasPass) p2 = newPass;
    else {
      int ix = nbFind(s2.c_str());
      p2 = (ix >= 0) ? String(nb.items[ix].pass) : String(cfg.pass);
    }
    if (s2.length() == 0 || s2.length() > 32) {
      ack += F(" ssid=非法");
    } else if (p2.length() < 8 || p2.length() > 63) {
      ack += F(" pass=非法(要8-63位)");
    } else if (s2 == String(cfg.ssid) && p2 == String(cfg.pass)) {
      ack += F(" wifi=未变");
    } else {
      /* 记下改之前的那组，60 秒连不上就回滚它。
         注意：这里**不**写 WiFi 书 —— 只有真连上（staTick 里）才入书，
         没连成功过的网络不进书、不占位置、不拖慢以后的扫描。 */
      if (cfg.ssid[0]) {
        memset(nb.prevSsid, 0, sizeof(nb.prevSsid));
        strncpy(nb.prevSsid, cfg.ssid, sizeof(nb.prevSsid) - 1);
        memset(nb.prevPass, 0, sizeof(nb.prevPass));
        strncpy(nb.prevPass, cfg.pass, sizeof(nb.prevPass) - 1);
        nb.rbPending = 1;
      }
      memset(cfg.ssid, 0, sizeof(cfg.ssid));
      strncpy(cfg.ssid, s2.c_str(), sizeof(cfg.ssid) - 1);
      memset(cfg.pass, 0, sizeof(cfg.pass));
      strncpy(cfg.pass, p2.c_str(), sizeof(cfg.pass) - 1);
      ack += F(" wifi="); ack += s2;
      ack += F("(60秒连不上回滚)");
      netChanged = true; needBoot = true; anyOk = true; cfgDirty = true;
    }
  }

  if (!anyOk) ack += F(" 没有可应用的项");

  if (cfgDirty && save) {
    ack += cfgSave() ? F(" 已存盘") : F(" 存盘失败");
    if (netChanged) nbSave();
  } else if (cfgDirty) {
    ack += F(" 未存盘(重启后回原值)");
  }
  if (needBoot) ack += F(" 重启生效");
  publishLog(ack);

  if (needBoot) {
    delay(400);                 /* 先把 ack 发出去 */
    ESP.restart();
  }
}

static void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  if (strcmp(topic, tCmd) == 0) {
    /* 原样写入，不补换行、不加工 */
    size_t w = Serial.write(payload, len);
    gRx++;
    if (w != len) {
      gDropMsg++;
      mqtt.publish(tLog, (const uint8_t*)"[BRIDGE] cmd-drop",
                   strlen("[BRIDGE] cmd-drop"), false);
    }
    return;
  }
  if (strcmp(topic, tCfg) == 0) {
    static char buf[192];
    unsigned int n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, payload, n);
    buf[n] = 0;
    handleCfg(buf);
    return;
  }
  if (strcmp(topic, tHelp) == 0) {
    if (len == 0) return;
    static char buf[40];
    unsigned int n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, payload, n);
    buf[n] = 0;

    /* 设备订阅了 help 用来接请求，但它自己也往 help 发目录 —— 自己发的会被
       自己的订阅收回来。正文一律以 '[' 开头（[help]/[usage]/...），见到就忽略，
       否则会 "发布→收到→再发布" 无限循环，把 Broker 灌满。 */
    if (buf[0] == '[') return;

    String req = buf;
    req.trim();
    if (req.length() == 0) return;
    if (req == "?") { publishAllHelp(); return; }
    for (int i = 0; i < kHelpSecCnt; i++) {
      if (req == kHelpSecs[i].name) {
        publishHelpMsg(kHelpSecs[i].name, kHelpSecs[i].text);
        return;
      }
    }
    /* 不认识就不回话：回目录会再次触发自己，风险不值得 */
  }
}

/* ==================== 连接管理 ==================== */

static uint32_t gNextTry   = 0;
static uint8_t  gBackoffIx = 0;
static uint16_t gMqttFails = 0;     /* 连续连不上 Broker 的次数 */
static const uint32_t kBackoff[] = {1000, 2000, 5000, 10000, 30000};

static void scheduleRetry(uint32_t now) {
  uint32_t wait = kBackoff[gBackoffIx];
  if (gBackoffIx < sizeof(kBackoff) / sizeof(kBackoff[0]) - 1) gBackoffIx++;
  gNextTry = now + wait;
}

bool bridgeConnected() { return mqtt.connected(); }

void bridgeOnConnected() {
  gBackoffIx = 0;
  gMqttFails = 0;

  mqtt.publish(tStat, (const uint8_t*)"online", 6, true);   /* retain */
  mqtt.subscribe(tCmd, 1);
  mqtt.subscribe(tCfg, 1);
  mqtt.subscribe(tHelp, 1);

  char s[128];
  snprintf(s, sizeof(s), "[BOOT] ver=%s reason=%s ip=%s baud=%lu",
           FW_VERSION, ESP.getResetReason().c_str(),
           WiFi.localIP().toString().c_str(), (unsigned long)cfg.baud);
  mqtt.publish(tLog, (const uint8_t*)s, strlen(s), false);

  snprintf(s, sizeof(s), "[BRIDGE] key idle=%d", digitalRead(PIN_KEY));
  mqtt.publish(tLog, (const uint8_t*)s, strlen(s), false);

  /* 连上网后第一条日志就带上当前 SSID 和 IP（不是 cfg.ssid，是真连上的那个） */
  snprintf(s, sizeof(s), "[STA] connected ssid=%s ip=%s rssi=%d",
           WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
  mqtt.publish(tLog, (const uint8_t*)s, strlen(s), false);

  /* 每次连上都重发一遍帮助，retain 内容跟着固件版本走，不会过期 */
  publishAllHelp();
}

void bridgeTick(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return;

  if (mqtt.connected()) { mqtt.loop(); return; }
  if ((int32_t)(now - gNextTry) < 0) return;
  gNextTry = now;

  bool ok;
  if (cfg.user[0] == 0)
    ok = mqtt.connect(cfg.devid, tStat, 1, true, "offline");
  else
    ok = mqtt.connect(cfg.devid, cfg.user, cfg.mpass, tStat, 1, true, "offline");

  if (ok) bridgeOnConnected();
  else {
    /* 连不上 Broker 太久：TCP 半开、Broker 端口变了、会话卡死都靠重启清干净。
       重启不清配置，起来后拿的还是同一份凭据，等于把重试重新开一轮。 */
    if (++gMqttFails >= MQTT_FAIL_RESTART) ESP.restart();
    else                                   scheduleRetry(now);
  }
}

/* JSON 字符串转义：引号、反斜杠、控制字符；其余字节（含 UTF-8 中文）原样保留。
   超长截断（按字节，宁可少几个字也不破坏 JSON 结构）。 */
static void jsonEsc(char* dst, size_t cap, const char* src) {
  size_t o = 0;
  for (const unsigned char* p = (const unsigned char*)src; *p && o + 7 < cap; p++) {
    if (*p == '"' || *p == '\\') { dst[o++] = '\\'; dst[o++] = (char)*p; }
    else if (*p < 0x20) { o += snprintf(dst + o, cap - o, "\\u%04x", (unsigned)*p); }
    else dst[o++] = (char)*p;
  }
  dst[o] = 0;
}

void bridgeHeartbeat(uint32_t now) {
  if (!mqtt.connected()) return;

  char ssid[100];
  jsonEsc(ssid, sizeof(ssid), WiFi.SSID().c_str());
  char s[288];
  snprintf(s, sizeof(s),
           "{\"up\":%lu,\"rssi\":%d,\"heap\":%u,\"tx\":%lu,\"rx\":%lu,\"drop\":%lu,"
           "\"ip\":\"%s\",\"ssid\":\"%s\",\"ver\":\"%s\"}",
           (unsigned long)(now / 1000), (int)WiFi.RSSI(), (unsigned)ESP.getFreeHeap(),
           (unsigned long)gTx, (unsigned long)gRx, (unsigned long)gDropMsg,
           WiFi.localIP().toString().c_str(), ssid, FW_VERSION);
  mqtt.publish(tHb, (const uint8_t*)s, strlen(s), false);
}

void bridgeShutdown() {
  if (mqtt.connected()) {
    mqtt.publish(tStat, (const uint8_t*)"offline", 7, true);
    mqtt.disconnect();
  }
  netClient.stop();
}

void bridgeLog(const char* s) {
  if (!mqtt.connected()) return;
  char buf[128];
  snprintf(buf, sizeof(buf), "[BRIDGE] %s", s);
  mqtt.publish(tLog, (const uint8_t*)buf, strlen(buf), false);
}

/* ==================== 初始化 ==================== */

void bridgeSetBaud(uint32_t baud) {
  Serial.begin(baud, SERIAL_8N1);
}

void bridgeInit() {
  snprintf(tLog,  sizeof(tLog),  "%s/%s/log",  cfg.prefix, cfg.devid);
  snprintf(tCmd,  sizeof(tCmd),  "%s/%s/cmd",  cfg.prefix, cfg.devid);
  snprintf(tStat, sizeof(tStat), "%s/%s/stat", cfg.prefix, cfg.devid);
  snprintf(tHb,   sizeof(tHb),   "%s/%s/hb",   cfg.prefix, cfg.devid);
  snprintf(tCfg,  sizeof(tCfg),  "%s/%s/cfg",  cfg.prefix, cfg.devid);
  snprintf(tHelp, sizeof(tHelp), "%s/%s/help", cfg.prefix, cfg.devid);

  mqtt.setServer(cfg.host, cfg.port);
  mqtt.setCallback(onMessage);
  mqtt.setKeepAlive(60);
  mqtt.setBufferSize(768);      /* 默认 256 装不下 512 字节消息 */

  gSecStart = millis();
  gLastDropReport = millis();
  gNextTry = millis();
}

uint32_t bridgeTxCount()   { return gTx; }
uint32_t bridgeRxCount()   { return gRx; }
uint32_t bridgeDropCount() { return gDropMsg; }
uint32_t bridgeLostBytes() { return gLostByte; }
