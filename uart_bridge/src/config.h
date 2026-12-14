#pragma once
#include <Arduino.h>

/* ==================== 版本与常量 ==================== */

#define FW_VERSION      "0.2.4"
#define CFG_MAGIC       0xB71D
#define CFG_VER         1
#define EEPROM_TOTAL    1024

/* 远程配置口 <prefix>/<devid>/cfg 的可选 token。
   留空 = 不校验（内网可用）；填了就要求 payload 里带 token=xxx。
   Broker 暴露在公网时建议填。 */
#define CFG_TOKEN       ""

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
#define WIFI_FAIL_RESTART  20   /* 20 × 5s  ≈ 100 秒连不上 WiFi */
#define MQTT_FAIL_RESTART  12   /* 按退避算 ≈ 4 分钟连不上 Broker */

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

void   cfgLoad();                 /* 读双槽，取较新有效者，必要时派生 devid */
bool   cfgSave();                 /* 写较旧槽 + 读回校验 */
void   cfgDefaults(Config& c);    /* 出厂默认（devid 由 MAC 派生） */
void   cfgDeriveDevid();          /* devid 为空时用完整 MAC 12 位小写填充 */
void   cfgClearSecrets();         /* 只清 ssid/pass/mpass */
bool   cfgWifiEmpty();            /* ssid 或 pass 为空 → 需要进 AP */
bool   cfgValidPrefix(const char* s);
bool   cfgValidDevid(const char* s);
bool   cfgValidBaud(uint32_t b);
