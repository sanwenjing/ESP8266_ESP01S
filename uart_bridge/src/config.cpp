#include "config.h"

#include <EEPROM.h>
#include <ESP8266WiFi.h>

Config cfg;

struct Slot {
  Config   c;
  uint32_t crc;
};

#define SLOT_SIZE ((int)sizeof(Slot))

/* ==================== CRC32 ==================== */

static uint32_t crc32Of(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t j = 0; j < 8; j++)
      crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
  }
  return ~crc;
}

/* ==================== 槽读写 ==================== */

/* ==================== 调试日志 ==================== */
/* 正式版必须 false：数据口要留给主机，一个字节都不能打。 */
static const bool DBG_CFG = false;

static void cfgLogS(const char* s) {
  if (!DBG_CFG) return;
  Serial.print(F("[CFG] ")); Serial.println(s);
}

/* Arduino 核心把 EEPROM 放在倒数第 5 个扇区（末尾 4 个扇区留给 SDK）。
   EEPROM.get() 读的是内存镜像，写完永远"校验通过"，证明不了落盘；
   这里绕开它，直接从 Flash 物理读回。 */
static uint32_t eepromBase() {
  return ESP.getFlashChipSize() - 5u * 4096u;
}

static bool physReadSlot(int idx, Slot& out) {
  if (sizeof(Slot) % 4) return false;                 /* 必须 4 字节对齐 */
  uint32_t words[sizeof(Slot) / 4];
  if (!ESP.flashRead(eepromBase() + idx * SLOT_SIZE, words, sizeof(words))) return false;
  memcpy(&out, words, sizeof(Slot));
  return true;
}

static bool readSlot(int idx, Config& out) {
  Slot s;
  EEPROM.get(idx * SLOT_SIZE, s);
  if (s.c.magic != CFG_MAGIC || s.c.ver != CFG_VER) {
    if (DBG_CFG) {
      Serial.print(F("[CFG] slot")); Serial.print(idx);
      Serial.print(F(" 拒绝：magic=0x")); Serial.print(s.c.magic, HEX);
      Serial.print(F(" ver=")); Serial.println(s.c.ver);
    }
    return false;
  }
  uint32_t crc = crc32Of((const uint8_t*)&s.c, sizeof(Config));
  if (crc != s.crc) {
    if (DBG_CFG) {
      Serial.print(F("[CFG] slot")); Serial.print(idx);
      Serial.print(F(" 拒绝：crc 算得 0x")); Serial.print(crc, HEX);
      Serial.print(F(" 存着 0x")); Serial.println(s.crc, HEX);
    }
    return false;
  }
  out = s.c;
  return true;
}

static bool writeSlot(int idx, const Config& in) {
  Slot s;
  memset(&s, 0, sizeof(s));
  s.c   = in;
  s.crc = crc32Of((const uint8_t*)&s.c, sizeof(Config));
  EEPROM.put(idx * SLOT_SIZE, s);
  if (!EEPROM.commit()) { cfgLogS("commit 返回 false"); return false; }

  /* 内存镜像校验（证明不了落盘，只是留个参照） */
  Slot v;
  EEPROM.get(idx * SLOT_SIZE, v);
  bool ramOk = (v.crc == s.crc) && (memcmp(&v.c, &s.c, sizeof(Config)) == 0);

  /* 物理校验：直接从 Flash 读回，这个才算数 */
  Slot p;
  bool physOk = physReadSlot(idx, p) &&
                (p.crc == s.crc) && (memcmp(&p.c, &s.c, sizeof(Config)) == 0);

  if (DBG_CFG) {
    Serial.print(F("[CFG] writeSlot idx=")); Serial.print(idx);
    Serial.print(F(" ram=")); Serial.print(ramOk ? 1 : 0);
    Serial.print(F(" phys=")); Serial.print(physOk ? 1 : 0);
    Serial.print(F(" base=0x")); Serial.print(eepromBase(), HEX);
    Serial.print(F(" magic=0x")); Serial.print(p.c.magic, HEX);
    Serial.print(F(" ver=")); Serial.print(p.c.ver);
    Serial.print(F(" seq=")); Serial.println((unsigned long)p.c.seq);
  }

  return physOk;
}

/* ==================== 默认值 ==================== */

void cfgDeriveDevid() {
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  char buf[16];
  snprintf(buf, sizeof(buf), "%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  memset(cfg.devid, 0, sizeof(cfg.devid));
  strncpy(cfg.devid, buf, sizeof(cfg.devid) - 1);
}

void cfgDefaults(Config& c) {
  memset(&c, 0, sizeof(c));
  c.magic = CFG_MAGIC;
  c.ver   = CFG_VER;
  c.seq   = 1;
  strncpy(c.host,   DEF_HOST,   sizeof(c.host)   - 1);
  strncpy(c.prefix, DEF_PREFIX, sizeof(c.prefix) - 1);
  c.port = DEF_PORT;
  c.baud = DEF_BAUD;
  /* devid 由调用方在 WiFi 就绪后派生 */
}

/* ==================== 读 / 写 ==================== */

void cfgLoad() {
  EEPROM.begin(EEPROM_TOTAL);

  Config a, b;
  bool oka = readSlot(0, a);
  bool okb = readSlot(1, b);

  if (DBG_CFG) {
    Serial.print(F("[CFG] load: slot0=")); Serial.print(oka ? 1 : 0);
    Serial.print(F(" slot1=")); Serial.print(okb ? 1 : 0);
    Serial.print(F(" base=0x")); Serial.println(eepromBase(), HEX);
  }

  if (oka && okb)      cfg = (a.seq >= b.seq) ? a : b;
  else if (oka)        cfg = a;
  else if (okb)        cfg = b;
  else {
    cfgDefaults(cfg);
    cfg.seq = 1;
    writeSlot(0, cfg);
  }

  /* 防越界/脏数据 */
  cfg.ssid[sizeof(cfg.ssid) - 1]     = 0;
  cfg.pass[sizeof(cfg.pass) - 1]     = 0;
  cfg.host[sizeof(cfg.host) - 1]     = 0;
  cfg.user[sizeof(cfg.user) - 1]     = 0;
  cfg.mpass[sizeof(cfg.mpass) - 1]   = 0;
  cfg.devid[sizeof(cfg.devid) - 1]   = 0;
  cfg.prefix[sizeof(cfg.prefix) - 1] = 0;

  if (!cfgValidPrefix(cfg.prefix)) {
    memset(cfg.prefix, 0, sizeof(cfg.prefix));
    strncpy(cfg.prefix, DEF_PREFIX, sizeof(cfg.prefix) - 1);
  }
  if (!cfgValidBaud(cfg.baud)) cfg.baud = DEF_BAUD;
}

bool cfgSave() {
  Config a, b;
  bool oka = readSlot(0, a);
  bool okb = readSlot(1, b);

  int target = 0;
  if (oka && okb)    target = (a.seq >= b.seq) ? 1 : 0;   /* 写较旧那个槽 */
  else if (oka)      target = 1;
  else if (okb)      target = 0;

  cfg.seq++;
  if (writeSlot(target, cfg)) return true;
  return writeSlot(target == 0 ? 1 : 0, cfg);            /* 目标槽坏就写另一个 */
}

/* ==================== 校验 ==================== */

static bool validToken(const char* s, size_t maxLen) {
  size_t n = strlen(s);
  if (n == 0 || n > maxLen) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') continue;
    return false;
  }
  return true;
}

bool cfgValidPrefix(const char* s) { return validToken(s, 16); }
bool cfgValidDevid(const char* s)  { return validToken(s, 24); }
bool cfgValidToken(const char* s)  { return validToken(s, 32); }

bool cfgValidBaud(uint32_t b) {
  switch (b) {
    case 9600: case 19200: case 38400: case 57600:
    case 115200: case 230400: return true;
    default: return false;
  }
}

/* ==================== WiFi 书（多组 WiFi + token） ==================== */
/* 布局：EEPROM 前 1024 字节留给 Config 双槽，从 1024 起是 NetBook 双槽。
   结构 ~930 字节，两块局部变量放栈上太多，这里用 static 缓冲。 */

NetBook nb;

static const uint32_t NB_BASE = 1024;
struct NbSlot {
  NetBook  b;
  uint32_t crc;
};
#define NB_SLOT_SIZE ((int)sizeof(NbSlot))

static bool nbPhysRead(int idx, NbSlot& out) {
  if (sizeof(NbSlot) % 4) return false;
  static uint32_t words[sizeof(NbSlot) / 4];
  if (!ESP.flashRead(NB_BASE + idx * NB_SLOT_SIZE, words, sizeof(words))) return false;
  memcpy(&out, words, sizeof(NbSlot));
  return true;
}

static bool nbReadSlot(int idx, NetBook& out) {
  static NbSlot s;
  EEPROM.get(NB_BASE + idx * NB_SLOT_SIZE, s);
  if (s.b.magic != NB_MAGIC || s.b.ver != NB_VER) return false;
  uint32_t crc = crc32Of((const uint8_t*)&s.b, sizeof(NetBook));
  if (crc != s.crc) return false;
  out = s.b;
  return true;
}

static bool nbWriteSlot(int idx, const NetBook& in) {
  static NbSlot s;
  static NbSlot v;
  static NbSlot p;
  memset(&s, 0, sizeof(s));
  s.b   = in;
  s.crc = crc32Of((const uint8_t*)&s.b, sizeof(NetBook));
  EEPROM.put(NB_BASE + idx * NB_SLOT_SIZE, s);
  if (!EEPROM.commit()) return false;
  EEPROM.get(NB_BASE + idx * NB_SLOT_SIZE, v);
  bool ramOk = (v.crc == s.crc) && (memcmp(&v.b, &s.b, sizeof(NetBook)) == 0);
  bool physOk = nbPhysRead(idx, p) &&
                (p.crc == s.crc) && (memcmp(&p.b, &s.b, sizeof(NetBook)) == 0);
  if (DBG_CFG) {
    Serial.print(F("[CFG] nbWriteSlot idx=")); Serial.print(idx);
    Serial.print(F(" ram=")); Serial.print(ramOk ? 1 : 0);
    Serial.print(F(" phys=")); Serial.print(physOk ? 1 : 0);
    Serial.print(F(" seq=")); Serial.println((unsigned long)p.b.seq);
  }
  return physOk;
}

void nbLoad() {
  static NetBook a, b;
  bool oka = nbReadSlot(0, a);
  bool okb = nbReadSlot(1, b);

  if (oka && okb)      nb = (a.seq >= b.seq) ? a : b;
  else if (oka)        nb = a;
  else if (okb)        nb = b;
  else {
    memset(&nb, 0, sizeof(nb));
    nb.magic = NB_MAGIC;
    nb.ver   = NB_VER;
    nb.seq   = 1;
    nbWriteSlot(0, nb);
  }

  /* 截断，防脏数据越界 */
  nb.token[sizeof(nb.token) - 1]       = 0;
  nb.prevSsid[sizeof(nb.prevSsid) - 1] = 0;
  nb.prevPass[sizeof(nb.prevPass) - 1] = 0;
  if (nb.cnt > WIFI_MAX) nb.cnt = WIFI_MAX;
  for (int i = 0; i < nb.cnt; i++) {
    nb.items[i].ssid[sizeof(nb.items[i].ssid) - 1] = 0;
    nb.items[i].pass[sizeof(nb.items[i].pass) - 1] = 0;
  }

  /* 从 v0.2.x 迁移：当时只有一组 cfg.ssid/cfg.pass，书是空的 */
  if (nb.cnt == 0 && cfg.ssid[0] && cfg.pass[0]) {
    nbUpsert(cfg.ssid, cfg.pass);
    nbSave();
  }
}

bool nbSave() {
  static NetBook a, b;
  bool oka = nbReadSlot(0, a);
  bool okb = nbReadSlot(1, b);
  int target = 0;
  if (oka && okb)    target = (a.seq >= b.seq) ? 1 : 0;
  else if (oka)      target = 1;
  else if (okb)      target = 0;

  nb.seq++;
  if (nbWriteSlot(target, nb)) return true;
  return nbWriteSlot(target == 0 ? 1 : 0, nb);
}

int nbFind(const char* ssid) {
  if (!ssid) return -1;
  for (int i = 0; i < nb.cnt; i++)
    if (strcmp(nb.items[i].ssid, ssid) == 0) return i;
  return -1;
}

bool nbUpsert(const char* ssid, const char* pass) {
  if (!ssid || !ssid[0]) return false;
  int i = nbFind(ssid);
  if (i < 0) {
    if (nb.cnt >= WIFI_MAX) return false;
    i = nb.cnt++;
    memset(nb.items[i].ssid, 0, sizeof(nb.items[i].ssid));
    strncpy(nb.items[i].ssid, ssid, sizeof(nb.items[i].ssid) - 1);
  }
  memset(nb.items[i].pass, 0, sizeof(nb.items[i].pass));
  strncpy(nb.items[i].pass, pass ? pass : "", sizeof(nb.items[i].pass) - 1);
  return true;
}

void nbClearWifi() {
  nb.cnt = 0;
  nb.rbPending = 0;
  memset(nb.token, 0, sizeof(nb.token));
  memset(nb.prevSsid, 0, sizeof(nb.prevSsid));
  memset(nb.prevPass, 0, sizeof(nb.prevPass));
}

/* ==================== 业务判断 ==================== */

void cfgClearSecrets() {
  memset(cfg.ssid,  0, sizeof(cfg.ssid));
  memset(cfg.pass,  0, sizeof(cfg.pass));
  memset(cfg.mpass, 0, sizeof(cfg.mpass));
  nbClearWifi();          /* 全部已记住的 WiFi + token + 回滚信息一起清 */
  nbSave();
}

bool cfgWifiEmpty() { return cfg.ssid[0] == 0 || cfg.pass[0] == 0; }
