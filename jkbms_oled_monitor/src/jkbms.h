#pragma once
#include <Arduino.h>

#define MAX_CELLS 32
#define MAX_SCAN_ITEMS 12

// 从 0x02 / 0x03 实时帧解析出来的数据
struct BmsData {
  bool valid = false;
  uint8_t infoType = 0;
  uint8_t cellCount = 0;
  uint16_t cellMv[MAX_CELLS] = {0};
  float packVoltage = 0;      // 单体求和，最可靠
  float rawTotalVoltage = 0;  // 帧里的总压，仅用于串口核对
  float currentA = 0;         // 正=充电 负=放电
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
};

namespace JkBms {

void begin();
void loop();

bool connectTo(const char *mac, uint8_t addrType);
void disconnect();
bool isConnected();
int8_t rssi();

void scanStart(int seconds);  // 阻塞 seconds 秒
void scanClear();
int scanCount();
const ScanItem *scanItem(int idx);

BmsData snapshot();
BmsDeviceInfo deviceInfo();
uint32_t frameCount();
uint32_t frameErrorCount();
uint32_t lastFrameAgeMs();

}  // namespace JkBms
