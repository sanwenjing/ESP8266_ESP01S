#pragma once
#include <Arduino.h>

#define MAX_CELLS 32
#define MAX_SCAN_ITEMS 20

// 从 0x02 / 0x03 实时帧解析出来的数据
struct BmsData {
  bool valid = false;
  uint8_t infoType = 0;
  uint8_t cellCount = 0;
  uint16_t cellMv[MAX_CELLS] = {0};
  float packVoltage = 0;      // 单体求和，最可靠
  float rawTotalVoltage = 0;  // 帧里的总压，仅用于串口核对
  float currentA = 0;         // 正=充电 负=放电
  float powerW = 0;           // 功率（正数）= |总压 × 电流|（v0.11.5 首页功率柱用）
  uint8_t soc = 0;
  float capRemainAh = 0;
  float capNominalAh = 0;
  uint32_t cycles = 0;
  float cycleCapAh = 0;
  float t1 = 0, t2 = 0, tMos = 0;
  float balCurrentA = 0;
  bool balActive = false;
  bool mosCharge = false;
  bool mosDischarge = false;
  uint16_t warn = 0;
  uint16_t avgMv = 0;
  uint16_t deltaMv = 0;
  uint8_t maxCellNo = 0;
  uint8_t minCellNo = 0;
};

// 0x03 设备信息帧
struct BmsDeviceInfo {
  bool valid = false;
  char vendor[17] = {0};
  char hw[9] = {0};
  char sw[9] = {0};
  uint32_t uptimeS = 0;
  char mfg[9] = {0};
};

struct ScanItem {
  char name[24] = {0};
  char mac[20] = {0};
  int8_t rssi = 0;
  uint8_t type = 0;
  bool isJk = false;      // 判定为极空（名字 JK* / 厂家数据 4A4B / 广播 FFE0 / MAC 前缀 / 序列号名）
  uint8_t reason = 0;     // 命中的是哪一条，1..5，串口里打出来方便核对
  uint8_t advLen = 0;     // 原始广播长度，诊断用
  uint8_t adv[31] = {0};  // 原始广播字节，诊断用
};

namespace JkBms {

void begin();
void loop();

bool connectTo(const char *mac, uint8_t addrType);  // 阻塞版（会卡界面，保留给脚本/调试）
void connectStart(const char *mac, uint8_t addrType);  // 后台连接，不阻塞界面
int connectPoll();  // 0=仍在连 1=成功 -1=失败（读到结果后自动清零）
void connectAbort();  // 强制结束卡住的连接任务（Bluedroid 有些调用没有超时，会永久阻塞）
void disconnect();
bool isConnected();
int8_t rssi();

void scanBegin(int seconds);  // 非阻塞启动扫描
void scanEndNow();            // 立即结束本轮扫描（下一次 scanPoll 就收尾出结果）
bool scanPoll();              // 每轮 loop 调一次；到时返回 true（已停扫、排序、打印结果）
void scanClear();
int scanCount();              // 扫到的设备总数（不只是极空）
int scanJkCount();            // 其中判定为极空的台数
uint32_t scanAdvCount();      // 本轮收到的广播包个数（含重复）
const ScanItem *scanItem(int idx);

BmsData snapshot();
BmsDeviceInfo deviceInfo();
uint32_t frameCount();
uint32_t frameErrorCount();
uint32_t lastFrameAgeMs();

// 连接后探测到的服务/特征数量（诊断用）
int serviceCount();
int charCount();
int dataCharReady();  // 1=已找到可读写通知的特征
const char *probeLine();  // 最近一次数据通道探测的简要结果（屏上一行 ASCII）
void dumpRaw();           // 把最近一帧 300 字节以 hex 打到日志（命令 H）
int lastConnectError();  // 最近一次连接失败的错误码（ESP_GATT 状态，0 表示没失败过）

// 保护板蓝牙密码（v0.12.0）：把 4~6 位数字密码发给保护板
bool sendPin(const char *pin, uint8_t len);
const char *lastSmallHex();  // 最近收到的小包（<=16 字节）hex，定位密码回包用

// ---- BLE 配对密码（v0.12.6）----
// 新版极空保护板连上后要求 BLE 配对（SMP Passkey Entry，6 位数字）。
// C3 宣告 KeyboardOnly，连上后协议栈自动发起配对；对端要密码时下面这套接口让屏幕弹页输入。
bool pairPinWanted();                 // 协议栈正在等用户输入 6 位配对密码
int  pairState();                     // 0=没配对 1=等输入 2=已提交 3=成功 4=失败/超时
const char *pairPinText();            // 最近一次输入的 6 位密码（""=无）
bool pairPinSubmit(const char *pin6); // 屏幕提交 6 位密码给协议栈
void presetPasskey(const char *pin6); // 连之前预置静态 passkey（有存档时免再输）

}  // namespace JkBms
