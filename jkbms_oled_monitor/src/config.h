#pragma once

// ======== 版本 ========
#define FW_VERSION "0.2.1"

// ======== 引脚 ========
// 屏幕排针顺序 GND / VCC / SCL / SDA，按顺序接
#define PIN_I2C_SDA  3
#define PIN_I2C_SCL  4
// 按键：一端 GPIO5，一端 GND，内部上拉，按下为低
// 不要用 GPIO9（BOOT），上电瞬间按住会进下载模式
#define PIN_BUTTON   5

// ======== 屏幕 ========
// 1 = SH1106（JMD1.3D 1.3 寸默认），0 = SSD1306（0.96 寸）
#define OLED_SWITCH_SH1106 1
#define OLED_I2C_ADDR      0x3C

// ======== 按键时长 ========
#define BTN_DEBOUNCE_MS   25
#define BTN_SHORT_MAX_MS  800
#define BTN_HOLD3_MS      3000
#define BTN_HOLD20_MS     20000

// ======== 时序 ========
#define SCAN_SECONDS       12     // 首次扫描时长（广播间隔长的机型需要多等几秒）
#define RSSI_WEAK_DBM      (-85)  // 低于这个值判为信号弱，界面上提示靠近
#define UI_REFRESH_MS      200    // 屏幕刷新 5Hz
#define POLL_INTERVAL_MS   1000   // 每秒向保护板要一次实时数据
#define DEVINFO_INTERVAL_MS 60000 // 每分钟要一次设备信息
#define RECONNECT_MIN_MS   2000
#define RECONNECT_MAX_MS   30000
#define SPLASH_MS          1500

// ======== 协议 ========
#define FRAME_LEN 300   // 极空 JK02 回包固定 300 字节，最后一字节是累加和

// 串口打印原始帧（调试字段偏移时打开，稳定后可关）
#define DUMP_FRAMES 1
