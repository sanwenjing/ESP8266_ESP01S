#pragma once
#include <Arduino.h>

/* ==================== 版本与常量 ==================== */

#define FW_VERSION      "0.3.5"
#define CFG_MAGIC       0xB71D
#define CFG_VER         1
#define EEPROM_TOTAL    4096        /* 扩到一个完整扇区：配置双槽 + WiFi 书双槽 */

/* 远程配置口 <prefix>/<devid>/cfg 的 token 软锁：
   存在 nb.token 里，空 = 开放态（谁都能写，调试用）；非空 = 私有态（写操作必须带 token=）。
   用法见 README §6.1。 */

/* 出厂默认，Broker 只留占位，实际值由配网页填 */
#define DEF_HOST        "192.168.1.10"
#define DEF_PORT        1883
#define DEF_PREFIX      "uart_bridge"
#define DEF_BAUD        115200

/* 串口 ←→ MQTT */
#define RING_SIZE       3072        /* 环形缓冲字节数 */
#define MSG_MAX         512         /* 单条消息上限 */
#define IDLE_FLUSH_MS   30          /* 无换行时静默多久发一条 */
#define IDLE_MIN_BYTES  20          /* 静默发送的最小长度 */
#define RATE_PER_SEC    20          /* 每秒最多发布条数 */
#define DROP_REPORT_MS  10000       /* 丢弃统计上报间隔 */
#define HB_MS           60000       /* 心跳间隔 */

/* 重置键（GPIO2 → GND） */
#define PIN_KEY         2
#define KEY_QUIET_MS    3000        /* 上电静默，不采样 */
#define KEY_SETTLE_MS   60          /* 去抖：电平稳定多久才认 */
#define KEY_CLEAR_MS    10000       /* 清凭据阈值，到点即生效 */
#define KEY_FACTORY_MS  30000       /* 恢复出厂阈值 */
#define KEY_IGNORE_MS   30000       /* 触发后忽略该脚 */

/* 网络重试 */
#define STA_RETRY_MS    5000
#define AP_RETRY_MS     60000

/* 连续失败多少次就重启。看门狗只管"卡死"，管不了"活着但不干活"——
   WiFi 假连接、Broker 连不上、TCP 半开都属于后者，靠这里兜底。
   重启不清配置，只清运行期连接状态，等于把重试重新开一轮。 */
#define WIFI_FAIL_RESTART  20   /* 20 轮扫描试连都失败 → 重启 */
#define MQTT_FAIL_RESTART  12   /* 按退避算 ≈ 4 分钟连不上 Broker */

/* 多组 WiFi + token（v0.3.0 起） */
#define WIFI_MAX        8       /* 最多记住几组 WiFi */
#define WIFI_TRY_MS     15000   /* 单组连接超时，超时换下一组 */
#define WIFI_WAIT_MS    5000    /* 一轮失败后等多久再扫 */
#define WIFI_SCAN_MS    10000   /* 异步扫描最多等多久 */
#define ROLLBACK_MS     60000   /* 远程改 WiFi 后，多久连不上就回滚上一组 */
#define NB_MAGIC        0xB71E
#define NB_VER          1

/* 通用 GPIO 控制通道（v0.3.5）：外部只认通道号，不认脚号，换板子只改映射表。
   运行时状态，不存盘，重启一律回 in（输入上拉）。 */
#define GPIO_CH_MAX     2

/* ==================== 配置结构 ==================== */

struct Config {
  uint16_t magic;
  uint8_t  ver;
  uint8_t  rsv;
  uint32_t seq;             /* 写入序号，越大越新 */
  char     ssid[33];
  char     pass[65];
  char     host[64];
  uint16_t port;
  char     user[33];
  char     mpass[33];
  char     devid[33];
  char     prefix[17];
  uint32_t baud;
};

extern Config cfg;

/* ---------- WiFi 书：记住多组 WiFi，外加一把 token 软锁 ----------
   单独一个结构、单独双槽，不动 Config（CFG_VER 还是 1，旧配置原样兼容）。
   首次加载时若书是空的、而 Config 里有 ssid/pass，自动迁进来。 */

struct WifiEntry {
  char ssid[33];
  char pass[65];            /* 允许存；查询回执/网页都不回显明文 */
};

struct NetBook {
  uint16_t magic;
  uint8_t  ver;
  uint8_t  rsv;
  uint32_t seq;
  uint8_t  cnt;             /* 有效条目数 0..WIFI_MAX */
  uint8_t  rbPending;       /* 1 = 远程刚改过 WiFi，还没验证连得上 */
  uint8_t  rsv2[2];
  char     token[33];       /* 空 = 开放态；非空 = 私有态，写操作必须带 token= */
  char     prevSsid[33];    /* 回滚用：改之前的 WiFi */
  char     prevPass[65];
  WifiEntry items[WIFI_MAX];
};

extern NetBook nb;

void   cfgLoad();                 /* 读双槽，取较新有效者，必要时派生 devid */
bool   cfgSave();                 /* 写较旧槽 + 读回校验 */
void   cfgDefaults(Config& c);    /* 出厂默认（devid 由 MAC 派生） */
void   cfgDeriveDevid();          /* devid 为空时用完整 MAC 12 位小写填充 */
void   cfgClearSecrets();         /* 只清 ssid/pass/mpass + WiFi 书 + token */
bool   cfgWifiEmpty();            /* ssid 或 pass 为空 → 需要进 AP */
bool   cfgValidPrefix(const char* s);
bool   cfgValidDevid(const char* s);
bool   cfgValidBaud(uint32_t b);
bool   cfgValidToken(const char* s);   /* token：1-32 位 [a-z0-9_-] */

void   nbLoad();                  /* 读 WiFi 书双槽（在 cfgLoad 之后调） */
bool   nbSave();                  /* 写 WiFi 书双槽 */
int    nbFind(const char* ssid);  /* 找下标，-1 = 没有 */
bool   nbUpsert(const char* ssid, const char* pass);   /* 有则改密码，无则追加 */
void   nbClearWifi();             /* 清全部 WiFi 记录 + token + 回滚信息 */
