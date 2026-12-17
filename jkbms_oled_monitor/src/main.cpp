// 极空（JK-BMS）蓝牙显示屏
// ESP32-C3 SuperMini + 0.96/1.3 寸 I2C OLED
//
// 按键（GPIO5 对地，内部上拉）：
//   轻按        -> 已连接时切屏；列表里选下一项；对话框里切换选项
//   按住 3 秒   -> 列表里确认选中；对话框里执行当前选项
//   按住 20 秒  -> 已连接时叫出"重置连接"确认框（默认停在 CANCEL）
#include <Arduino.h>
#include "jklog.h"
#include <esp_task_wdt.h>
#include <esp_system.h>

#include "config.h"
#include "jkbms.h"
#include "logbuf.h"
#include "settings.h"
#include "ui.h"

enum AppState : uint8_t { ST_SPLASH, ST_SCAN, ST_LIST, ST_CONNWAIT, ST_RUN, ST_RETRY };

static AppState st = ST_SPLASH;
static uint32_t stSince = 0;
static uint32_t g_connT0 = 0;  // 本次后台连接开始时间

static char g_mac[20] = {0};
static char g_name[28] = {0};
static uint8_t g_type = 0;
static bool g_hasTarget = false;
static bool g_lastWeak = false;  // 上次选中/连接时的信号是否偏弱

static int g_listSel = 0;
static int g_screen = 0;
static int g_cellScreens = 1;
static uint32_t g_pageAt = 0;  // 最后一次按键翻页的时刻（自动回首页用）

static bool g_dlgOpen = false;
static bool g_dlgConfirm = false;
static bool g_abortSent = false;  // 本轮连接是否已经请求过中止

static uint32_t g_retryDelay = RECONNECT_MIN_MS;
static uint32_t g_retryAt = 0;
static int g_attempt = 0;
// v0.12.9：BLE 配对。没配对成功之前不自动重复连接（等轻按）；配对成功过才走自动退避重连
static bool g_paired = false;
static bool g_retryPaused = false;  // 暂停自动重试中（屏上显示"按一下重试"）

// ---- 按键状态 ----
static bool btnStable = false;
static bool btnRawLast = false;
static uint32_t btnRawSince = 0;
static uint32_t btnDownAt = 0;
static bool btnIsDown = false;
static bool btnPressed = false;       // 一次按压过程进行中（抖动期间保持 true）
static uint32_t btnLastLow = 0;       // 最后一次见到低电平的时刻
static bool hold3Done = false;
static bool hold20Done = false;

static void setState(AppState s) {
  st = s;
  stSince = millis();
}

// ---- 密码输入状态（v0.12.0）----
// 流程：连上保护板 3 秒没收到 0x02 实时帧 → 弹密码页。
// 单键：短按=当前格数字 +1（0..9 循环），长按=确认这一位到下一格；
// 第 4 位、第 6 位长按时弹「提交密码?」确认框（短按切 提交/继续，长按定）：
//   提交 → 把 4 位或 6 位发给保护板（JkBms::sendPin）；
//   继续 → 第 4 位去第 5 格；第 6 位绕回第 1 格（原数字保留，可回头改）。
// 发出去后 3 秒内收到 0x02 帧 = 密码对（存 NVS，下次自动带密码）；超时 = 密码错，
// 显示 1.5 秒「密码错误」后清空重输。
static bool g_pinMode = false;          // 正在显示密码输入页
static int8_t g_pinDigit[6] = {-1, -1, -1, -1, -1, -1};  // -1=空，0..9=数字
static uint8_t g_pinCur = 0;            // 光标格 0..5
static bool g_pinDlg = false;           // "提交密码?"确认框开着
static bool g_pinDlgSubmit = true;      // true=高亮"提交"，false=高亮"继续"
static char g_pinSaved[8] = {0};        // NVS 里存的密码（""=没存过）
static bool g_pinAutoPending = false;   // 本次连接要不要先用存档密码自动试一次
static bool g_pinWait = false;          // 已发出密码，等结果
static uint32_t g_pinSentAt = 0;        // 发出密码的时刻
static uint32_t g_pinErrUntil = 0;      // "密码错误"提示显示到什么时候（0=不显示）
// v0.12.6：上面的密码页现在也承担 BLE 配对密码（SMP passkey，必须是 6 位数字）。
// g_pinPair=true 时这一页提交的是给协议栈的配对密码（只允许 6 位），而不是极空协议帧。
static bool g_pinPair = false;
static int g_pairLastSt = 0;            // 上次看到的配对状态（0/1/2/3/4）

static uint32_t holdTargetMs() {
  if (g_pinMode) return BTN_HOLD3_MS;   // 密码页不需要重置框的长按进度条
  if (g_dlgOpen) return BTN_HOLD3_MS;
  if (st == ST_LIST && JkBms::scanCount() > 0) return BTN_HOLD3_MS;
  if (st != ST_SPLASH) return BTN_HOLD_RESET_MS;
  return 0;
}

static uint32_t heldMs() { return btnIsDown ? (millis() - btnDownAt) : 0; }

// ---------------- 状态迁移 ----------------
static void startScan();
static void doConnect();

// 本次连接开始时的帧计数基线：frameCount() 是开机累计、跨连接不清零，
// 所以"连上之后一帧都没收到"要用 当前计数 == 基线 来判断（v0.12.0 修）。
static uint32_t g_framesBase = 0;
static bool noFramesYet() { return JkBms::frameCount() == g_framesBase; }

static void pinResetInput() {
  for (int i = 0; i < 6; i++) g_pinDigit[i] = -1;
  g_pinCur = 0;
  g_pinDlg = false;
  g_pinDlgSubmit = true;
}

static uint8_t pinLenEntered() {
  uint8_t n = 0;
  while (n < 6 && g_pinDigit[n] >= 0) n++;
  return n;
}

static void pinClearAll() {
  g_pinMode = false;
  g_pinWait = false;
  g_pinErrUntil = 0;
  g_pinAutoPending = false;
  g_pinPair = false;
  pinResetInput();
}

static void enterRun() {
  g_retryDelay = RECONNECT_MIN_MS;
  g_attempt = 0;
  g_dlgOpen = false;
  setState(ST_RUN);
  g_framesBase = JkBms::frameCount();   // 本次连接从这一帧数起
  pinClearAll();
  g_pinAutoPending = (g_pinSaved[0] != 0);  // 有存档密码就先自动试一次
  jkLogLine("[APP] connected -> RUN");
  Logbuf::printf("STATE RUN");
}

static void enterRetry() {
  JkBms::disconnect();
  pinClearAll();
  g_attempt++;
  setState(ST_RETRY);
  // v0.12.9：还没配对成功过 → 不自动重试，停在屏上等轻按（别反复去连保护板）
  if (!g_paired) {
    g_retryPaused = true;
    g_retryAt = 0;
    jkLogLine("[APP] 尚未配对，停止自动重连（轻按重试）");
    Logbuf::printf("RETRY 未配对等轻按");
    return;
  }
  g_retryPaused = false;
  g_retryAt = millis() + g_retryDelay;
  jkLogf("[APP] retry #%d in %lums\n", g_attempt, (unsigned long)g_retryDelay);
  if (g_retryDelay < RECONNECT_MAX_MS) {
    g_retryDelay *= 2;
    if (g_retryDelay > RECONNECT_MAX_MS) g_retryDelay = RECONNECT_MAX_MS;
  }
}

static void afterScan() {
  g_listSel = 0;
  g_retryAt = millis() + 5000;
  setState(ST_LIST);
  jkLogf("[APP] 扫描结束：设备 %d 台，极空 %d 台\n", JkBms::scanCount(),
                JkBms::scanJkCount());
  // 扫到什么就列什么：列表里是所有扫到的设备（极空排前面带竖条），最后加一行“重新搜索”。
  // 一台都没扫到才走提示页 + 2 秒自动重搜（v0.12.4 改回）。
  if (JkBms::scanCount() == 0) {
    Ui::noDevice(JkBms::scanCount(), JkBms::scanJkCount());
  } else {
    Ui::list(JkBms::scanItem(0), JkBms::scanCount(), JkBms::scanJkCount(), 0);
  }
}

static void startScan() {
  JkBms::disconnect();
  g_listSel = 0;
  g_hasTarget = false;
  g_mac[0] = 0;
  g_name[0] = 0;
  Logbuf::printf("STATE SCAN 开始");
  JkBms::scanBegin(SCAN_SECONDS);
  setState(ST_SCAN);
  Ui::scanning(SCAN_SECONDS, 0);
}

static void doConnect() {
  if (!g_mac[0]) {
    startScan();
    return;
  }
  Ui::connecting(g_mac, g_attempt + 1);
  g_abortSent = false;  // 新一轮连接，中止标志清零
  g_retryPaused = false;
  // v0.12.6：有 4~6 位存档密码就先设成静态 passkey，配对时协议栈直接拿来用，不用再按键输
  if (strlen(g_pinSaved) >= 4) JkBms::presetPasskey(g_pinSaved);
  // 连接放到后台任务里做：Bluedroid 一次连接最长要等 30 秒，
  // 在主循环里同步等会把屏幕和按键全卡住。
  JkBms::connectStart(g_mac, g_type);
  g_connT0 = millis();
  setState(ST_CONNWAIT);
}

static void applyResetConfirm() {
  jkLogLine("[APP] reset saved link");
  JkBms::connectAbort();
  Settings::clear();
  g_hasTarget = false;
  g_mac[0] = 0;
  g_name[0] = 0;
  g_dlgOpen = false;
  g_dlgConfirm = false;
  g_retryDelay = RECONNECT_MIN_MS;
  g_attempt = 0;
  g_paired = false;
  Settings::savePaired(false);
  g_lastWeak = false;
  Ui::message("已清除连接", "正在重新搜索");
  delay(600);
  startScan();
}

// ---------------- 按键 ----------------
static void render();
static void clearMsg();

// 边缘自检页（喊话 "# EDGE" 触发）：把框线和角块直接画在最外一列/一行，
// 人眼一看就知道屏的可视区是不是比 128×64 小，或者控制器有没有 2px 列偏移。
// 这种事只能靠肉眼看——截屏读的是显存，偏移发生在显存到面板之间，图上看不出来。
bool g_edgeTest = false;

// ---- 密码页：提交 / 长按 / 每轮轮询 ----
static void pinSubmit() {
  char s[8];
  uint8_t n = pinLenEntered();
  for (uint8_t i = 0; i < n; i++) s[i] = (char)('0' + g_pinDigit[i]);
  s[n] = 0;
  g_pinDlg = false;
  // v0.12.6：BLE 配对密码（4 位如 1234，或 6 位；4 位在协议栈里按 001234 用），交给协议栈（不发协议帧）
  if (g_pinPair) {
    if (n != 4 && n != 6) {
      pinResetInput();
      return;
    }
    jkLogf("[PAIR] 屏幕提交配对密码 %s\n", s);
    Logbuf::printf("PAIR submit");
    JkBms::pairPinSubmit(s);
    g_pinMode = false;
    g_pinPair = false;
    g_pinWait = false;
    pinResetInput();
    render();
    return;
  }
  if (n != 4 && n != 6) {   // 理论上弹框只会在 4 位/6 位时出现；保险起见
    pinResetInput();
    return;
  }
  jkLogf("[PIN] 提交密码 %s（%u 位）\n", s, (unsigned)n);
  Logbuf::printf("PIN submit %s", s);
  JkBms::sendPin(s, n);
  g_pinWait = true;
  g_pinSentAt = millis();
  g_pinErrUntil = 0;
}

static void pinLongPress() {
  if (g_pinWait) return;   // 等结果时按键无效
  if (g_pinDlg) {
    if (g_pinDlgSubmit) {
      pinSubmit();
      render();
      return;
    }
    // 继续：第 4 位 → 第 5 格；第 6 位 → 绕回第 1 格（原数字保留，可回头改）
    g_pinDlg = false;
    g_pinDlgSubmit = true;
    g_pinCur = (g_pinCur >= 5) ? 0 : (uint8_t)(g_pinCur + 1);
    jkLogf("[PIN] 继续输入 → 第 %u 格\n", (unsigned)(g_pinCur + 1));
    render();
    return;
  }
  if (g_pinDigit[g_pinCur] < 0) return;   // 空格子上长按没意义，先短按出数字
  // 第 4 位或第 6 位：弹「提交密码?」（配对密码也能输 4 位，1234 → 协议栈按 001234 用）
  if (g_pinCur == 3 || g_pinCur == 5) {
    g_pinDlg = true;
    g_pinDlgSubmit = true;                // 默认高亮"提交"
    render();
    return;
  }
  g_pinCur++;
  render();
}

static void pollPin() {
  uint32_t now = millis();

  // v0.12.6：协议栈在等 BLE 配对密码（ON 任务里 onPassKeyRequest 阻塞着）→ 弹密码页
  if (JkBms::pairPinWanted() && !(g_pinMode && g_pinPair)) {
    g_pinMode = true;
    g_pinPair = true;
    g_pinWait = false;
    g_pinErrUntil = 0;
    pinResetInput();
    jkLogLine("[PAIR] 保护板要求 BLE 配对密码，弹出输入页（6 位）");
    Logbuf::printf("PAIR page");
    render();
  }
  if (g_pinMode && g_pinPair) return;   // 配对密码页走单独流程，不套协议帧密码那些判断

  // 收到新帧 = 密码对（或者板子本来就不要密码）
  if (g_pinMode || g_pinWait) {
    if (!noFramesYet()) {
      if (g_pinWait) {
        char s[8];
        uint8_t n = pinLenEntered();
        for (uint8_t i = 0; i < n; i++) s[i] = (char)('0' + g_pinDigit[i]);
        s[n] = 0;
        if (n == 4 || n == 6) {
          strncpy(g_pinSaved, s, sizeof(g_pinSaved) - 1);
          Settings::savePin(g_pinSaved);
          jkLogf("[PIN] 密码正确，已存 NVS：%s（%u 位）\n", g_pinSaved, (unsigned)n);
          Logbuf::printf("PIN ok %s", g_pinSaved);
        }
        g_pinWait = false;
      }
      g_pinMode = false;
      g_pinDlg = false;
      g_pinErrUntil = 0;
      return;
    }
  }
  if (st != ST_RUN) return;

  // 有存档密码：连上后先自动试一次
  if (g_pinAutoPending && now - stSince > PIN_AUTO_DELAY_MS) {
    g_pinAutoPending = false;
    if (g_pinSaved[0]) {
      jkLogf("[PIN] 自动尝试存档密码 %s\n", g_pinSaved);
      JkBms::sendPin(g_pinSaved, (uint8_t)strlen(g_pinSaved));
      g_pinWait = true;
      g_pinSentAt = now;
    }
  }

  // 发出后等结果：超时没帧 = 密码错
  if (g_pinWait && now - g_pinSentAt > PIN_RESULT_TIMEOUT_MS) {
    g_pinWait = false;
    jkLogf("[PIN] 发出 %lums 没收到实时帧 → 判为密码错误（最近小包=%s）\n",
           (unsigned long)PIN_RESULT_TIMEOUT_MS, JkBms::lastSmallHex());
    Logbuf::printf("PIN fail");
    if (g_pinMode) g_pinErrUntil = now + PIN_ERR_SHOW_MS;   // 界面上闪「密码错误」
    pinResetInput();                                        // 清空重输
  }

  // 连上 3 秒还没有任何实时帧 → 弹密码页
  if (!g_pinMode && !g_pinWait && noFramesYet() && now - stSince > PIN_PROMPT_DELAY_MS) {
    g_pinMode = true;
    pinResetInput();
    jkLogLine("[PIN] 连上但没收到实时帧，进入密码输入页");
    Logbuf::printf("PIN ask");
  }
}

static void onShortPress() {
  // 屏上正盖着远程喊话或边缘自检页：按一下就是关掉它，不翻页
  if (msgLine1()[0] || g_edgeTest) {
    g_edgeTest = false;
    clearMsg();
    render();
    return;
  }
  jkLogf("[BTN] 轻按 st=%d dlg=%d confirm=%d\n", (int)st, (int)g_dlgOpen, (int)g_dlgConfirm);
  Logbuf::printf("短按 st%d dlg%d c%d", (int)st, (int)g_dlgOpen, (int)g_dlgConfirm);
  if (g_dlgOpen) {
    g_dlgConfirm = !g_dlgConfirm;
    render();  // 立刻重画，别等 200ms 的定时刷新
    return;
  }
  if (g_pinMode) {
    if (g_pinWait) return;   // 等结果时按键无效
    if (g_pinDlg) {
      g_pinDlgSubmit = !g_pinDlgSubmit;   // 提交 ⇄ 继续
      render();
      return;
    }
    int8_t &dg = g_pinDigit[g_pinCur];
    dg = (dg < 0) ? 0 : (int8_t)((dg + 1) % 10);
    render();
    return;
  }
  switch (st) {
    case ST_SCAN:
      // 扫描页轻按 = 不等剩下的秒数，立刻收尾出结果（v0.12.2）
      JkBms::scanEndNow();
      break;
    case ST_LIST:
      if (JkBms::scanCount() == 0) {
        startScan();
      } else {
        // 最后一行是“重新搜索”（sel == scanCount()）
        g_listSel = (g_listSel + 1) % (JkBms::scanCount() + 1);
        Ui::list(JkBms::scanItem(0), JkBms::scanCount(), JkBms::scanJkCount(), g_listSel);
      }
      break;
    case ST_RETRY:
      // v0.12.9：未配对暂停中，轻按一下才去连一次
      if (g_retryPaused) {
        jkLogLine("[APP] 轻按重试");
        g_attempt = 0;
        g_retryDelay = RECONNECT_MIN_MS;
        doConnect();
      }
      break;
    case ST_RUN:
      g_screen = (g_screen + 1) % (g_cellScreens + 4);
      g_pageAt = millis();
      break;
    default:
      break;
  }
}

static void onHold3() {
  if (g_dlgOpen) {
    if (g_dlgConfirm) {
      applyResetConfirm();
    } else {
      g_dlgOpen = false;
      g_dlgConfirm = false;
    }
    return;
  }
  if (g_pinMode) {
    pinLongPress();
    return;
  }
  if (st == ST_LIST && JkBms::scanCount() > 0) {
    if (g_listSel >= JkBms::scanCount()) {
      // 选中了最后一行“重新搜索”（v0.12.3）
      jkLogLine("[APP] 选择：重新搜索");
      startScan();
      return;
    }
    const ScanItem *it = JkBms::scanItem(g_listSel);
    if (!it) return;
    // 识别不出型号也允许连：连上后会把对端的服务/特征全列到串口，
    // 这就是“到底该按什么条件认设备”的依据。
    if (!it->isJk) {
      jkLogf("[APP] %s 未判定为极空，仍按用户选择尝试连接\n", it->mac);
    }
    strncpy(g_mac, it->mac, sizeof(g_mac) - 1);
    strncpy(g_name, it->name, sizeof(g_name) - 1);
    g_type = it->type;
    g_lastWeak = (it->rssi <= RSSI_WEAK_DBM);
    Settings::save(g_mac, g_name, g_type);
    g_hasTarget = true;
    g_attempt = 0;
    g_retryDelay = RECONNECT_MIN_MS;
    jkLogf("[APP] select %s (%s) type=%u\n", g_name, g_mac, g_type);
    doConnect();
  }
}

static void onHold20() {
  if (st == ST_SPLASH) return;   // 开机动画期间不算
  if (g_dlgOpen) return;         // 框已经开着，别重复开
  g_dlgOpen = true;
  g_dlgConfirm = false;          // 默认停在"取消"，再按 3 秒才真执行
  jkLogLine("[APP] open reset dialog");
  Logbuf::printf("BTN 长按开重置框");
}

// ---------------- 按键：硬件中断 + 电平诊断 ----------------
// 轮询按键最大的问题是主循环一旦被蓝牙/I2C 拖住就"看起来没反应"。
// 这里用 CHANGE 中断把边沿抓下来，主循环再慢也不会漏掉按下动作。
static volatile uint32_t s_btnEdgeCount = 0;  // 累计边沿数
static volatile uint32_t s_btnEdgeMs = 0;     // 最近一次边沿时刻
static volatile int s_btnIsrLevel = 1;        // 最近一次电平（1=松开 0=按下）
static uint32_t s_btnLastSeenEdges = 0;
static uint32_t s_btnLogMs = 0;
static uint32_t s_btnHbMs = 0;

static volatile int s_btnLvl1 = 1;  // GPIO5 电平
static volatile int s_btnLvl2 = 1;  // GPIO9（板载 BOOT 键）电平

static void IRAM_ATTR btnISR() {
  s_btnLvl1 = digitalRead(PIN_BUTTON);
  s_btnLvl2 = digitalRead(PIN_BUTTON2);
  s_btnIsrLevel = (s_btnLvl1 == 0 || s_btnLvl2 == 0) ? 0 : 1;
  s_btnEdgeMs = millis();
  s_btnEdgeCount++;
}

static void btnSetup() {
  pinMode(PIN_BUTTON, INPUT_PULLUP);   // 外接按键（对地）
  pinMode(PIN_BUTTON2, INPUT_PULLUP);  // 板载 BOOT 键
  delay(10);
  s_btnLvl1 = digitalRead(PIN_BUTTON);
  s_btnLvl2 = digitalRead(PIN_BUTTON2);
  s_btnIsrLevel = (s_btnLvl1 == 0 || s_btnLvl2 == 0) ? 0 : 1;
  attachInterrupt(digitalPinToInterrupt(PIN_BUTTON), btnISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_BUTTON2), btnISR, CHANGE);
  jkLogf("[BTN] GPIO%d=%d GPIO%d=%d（1=松开 0=按下）\n", PIN_BUTTON, s_btnLvl1, PIN_BUTTON2,
                s_btnLvl2);
  Logbuf::printf("BTN g%d=%d g%d=%d", PIN_BUTTON, (int)s_btnLvl1, PIN_BUTTON2, (int)s_btnLvl2);
}

static void pollButton() {
  uint32_t now = millis();

  // 任何边沿都记一条（80ms 内合并，避免抖动刷屏）：
  // 按下没记录 = 线没接对或引脚不对，不是软件判定问题。
  if (s_btnEdgeCount != s_btnLastSeenEdges) {
    s_btnLastSeenEdges = s_btnEdgeCount;
    if (now - s_btnLogMs > 80) {
      s_btnLogMs = now;
      jkLogf("[BTN] 边沿 #%lu 电平=%d\n", (unsigned long)s_btnEdgeCount, s_btnIsrLevel);
      Logbuf::printf("BTN edge%lu lvl%d", (unsigned long)s_btnEdgeCount, s_btnIsrLevel);
    }
  }
  // 按键电平心跳原来每 10 秒打一条，纯调试用，功能已验证过，撤掉免得刷屏。

  // 这颗按键接触抖动极严重（实测 2 秒内 30+ 次边沿），任何"等电平稳定"的思路都会被抖动吞掉。
  // 改看"最后一次见到低电平之后过了多久"：抖动期间低电平不断刷新时间戳，
  // 只要连续 RELEASE_MS 没有低电平，就判定真的松手了。
  const uint32_t RELEASE_MS = 150;
  bool raw = (digitalRead(PIN_BUTTON) == LOW) || (digitalRead(PIN_BUTTON2) == LOW);

  if (raw) {
    btnLastLow = now;
    if (!btnPressed) {  // 新的一次按下
      btnPressed = true;
      btnDownAt = now;
      btnIsDown = true;
      hold3Done = false;
      hold20Done = false;
      jkLogLine("[BTN] 按下");
    }
  } else if (btnPressed && now - btnLastLow > RELEASE_MS) {
    // 真松手：按压时长算到"最后一个低电平"，抖动不会把时长拉长
    btnPressed = false;
    btnIsDown = false;
    uint32_t d = btnLastLow - btnDownAt;
    jkLogf("[BTN] 松开 时长%ums hold3=%d\n", d, (int)hold3Done);
    if (!hold3Done && d <= BTN_SHORT_MAX_MS) onShortPress();
  }

  // 长按：只要还按着就一直算，抖动不影响
  if (btnPressed) {
    uint32_t d = now - btnDownAt;
    if (!hold3Done && d >= BTN_HOLD3_MS) {
      hold3Done = true;
      onHold3();
    }
    if (!hold20Done && !g_dlgOpen && d >= BTN_HOLD_RESET_MS) {
      hold20Done = true;
      onHold20();
    }
  }
  return;
}

// ---------------- 渲染 ----------------
static void computeScreens() {
  BmsData d = JkBms::snapshot();
  int cs = (d.cellCount + 5) / 6;
  if (cs < 1) cs = 1;
  if (cs > 4) cs = 4;
  g_cellScreens = cs;
  int total = g_cellScreens + 4;  // 总览 + 单体屏 + 温度屏 + 信息屏 + 诊断屏
  if (g_screen >= total) g_screen = 0;
}

// 提示类消息自动退场的时刻（0 = 不自动消失）。喊话也走倒计时——按不到按钮时靠它兜底。
static uint32_t s_msgHideAt = 0;

// 密码页/密码状态页（v0.12.0；v0.12.6 起也用于 BLE 配对密码，连接中页面上同样要盖得出来）
static void renderPinPage() {
  if (g_pinErrUntil && (int32_t)(millis() - g_pinErrUntil) < 0) {
    Ui::pinMessage("密码错误", "请重新输入");
  } else if (g_pinWait) {
    Ui::pinMessage("正在验证", "请稍等");
  } else {
    PinView pv;
    for (int i = 0; i < 6; i++) pv.digit[i] = g_pinDigit[i];
    pv.cur = g_pinCur;
    pv.dlg = g_pinDlg;
    pv.submitSel = g_pinDlgSubmit;
    Ui::pinEntry(pv);
  }
}

static void render() {
  // 正在截屏：画面必须定住，否则 9 片来自不同帧，拼出来的图会缺块。
  extern bool g_dumping;
  if (g_dumping) return;
  UiCtx ctx;
  ctx.connected = JkBms::isConnected();
  ctx.rssi = JkBms::rssi();
  ctx.attempt = g_attempt;
  int32_t left = (int32_t)(g_retryAt - millis());
  ctx.retryInS = g_retryPaused ? -1 : (left > 0 ? (int)(left / 1000) + 1 : 0);
  ctx.dlgOpen = g_dlgOpen;
  ctx.dlgConfirm = g_dlgConfirm;
  ctx.heldMs = heldMs();
  ctx.holdTargetMs = holdTargetMs();

  // 提示类/喊话到点自己退场，别一直盖着屏幕。
  if (s_msgHideAt && (int32_t)(millis() - s_msgHideAt) >= 0) {
    jkLogLine("[MSG] 倒计时到，自动关闭");
    clearMsg();
  }

  // 远程喊话优先级最高：扫描、连接中、重试、运行页，一律先让位给它。
  // 之前这段只写在 Ui::main() 里，蓝牙连不上时喊话永远画不出来，
  // 而"连不上"恰恰是最需要它的时候。
  if (Ui::msgOverlay()) return;

  // 重置框优先级次之：不管当前停在扫描、连接中还是运行页，都要盖出来。
  // 之前只在运行页画，所以卡在"连接中"时按出框也看不见。
  if (ctx.dlgOpen) {
    Ui::resetDialog(ctx.dlgConfirm);
    return;
  }

  switch (st) {
    case ST_SPLASH:
      break;  // 开机图已经画过
    case ST_SCAN: {
      int el = (int)((millis() - stSince) / 1000);
      int secLeft = SCAN_SECONDS - el;
      if (secLeft < 0) secLeft = 0;
      Ui::scanning(secLeft, JkBms::scanCount());
      break;
    }
    case ST_LIST:
      if (JkBms::scanCount() == 0) {
        Ui::noDevice(JkBms::scanCount(), JkBms::scanJkCount());
      } else {
        Ui::list(JkBms::scanItem(0), JkBms::scanCount(), JkBms::scanJkCount(), g_listSel);
      }
      break;
    case ST_CONNWAIT:
      if (g_pinMode) {         // v0.12.6：连接中要求 BLE 配对密码，密码页盖在连接页上
        renderPinPage();
      } else {
        Ui::connecting(g_mac, g_attempt + 1);
      }
      break;
    case ST_RETRY:
      Ui::retry(g_mac, g_attempt, ctx.retryInS, g_lastWeak);
      break;
    case ST_RUN:
      // 密码页/密码状态页盖在运行页上面（v0.12.0）
      if (g_pinMode) {
        renderPinPage();
      } else {
        Ui::main(g_screen, g_cellScreens, ctx);
      }
      break;
    default:
      break;
  }
}

// ---------------- 生命周期 ----------------
// ---------------- 串口桥命令 ----------------
// ESP-01 桥把 MQTT 下行消息原样写进 UART0，这里解析成动作。
// 约定：单字符 + 换行。只认下面几条，其余字节一律忽略并打印一行——
// 桥上万一有人乱发东西，绝不能让板子重启或改状态。
// 128 字节够放 42 个汉字。原来是 48：一条 30 字的喊话要 90 字节，直接溢出被整行丢掉，
// 屏上什么都不显示，很容易误判成"命令没发出去"。
static char s_cmdBuf[128];
static uint8_t s_cmdLen = 0;
static bool s_cmdOverflow = false;

static uint32_t s_uartRxDbg = 0;   // 诊断用：UART0 到底收到过多少字节
static uint32_t s_uartRawDbg = 0;

// 网络心跳：电脑端每 5 秒往 <prefix>/<devid>/cmd 发一条 "#NET"，
// 桥会原样写进串口。收到就证明 "桥→MQTT→远端" 这一路是通的。
// 屏上据此显示 网OK / 网断，省得用户下去一趟才发现根本没在收数。
static volatile uint32_t s_netLastMs = 0;
static volatile bool s_netEver = false;

// 45 秒：心跳本来 5 秒一条，留 8 次余量。原来写 20 秒太紧，
// 电脑端脚本一卡顿或桥重连一次就翻"网断"，人还没下楼就先被吓一跳。
bool netLinkOk() { return s_netEver && (millis() - s_netLastMs < 45000UL); }
// 开机到现在一次心跳都没收到过（多半是电脑端脚本没起），
// 这和"收到过但断了"是两回事，屏上要分开显示，否则误导。
bool netEverSeen() { return s_netEver; }

// 远程喊话：电脑端往 cmd 发 "#OK" / "#WAIT" 之类，屏上直接盖一屏字。
// 人站在车边看不到聊天窗口，只能靠这块屏跟我联络，所以这个通道必须能反向说话。
static char g_msg1[96] = {0};
static char g_msg2[96] = {0};
static uint32_t g_msgMs = 0;

const char *msgLine1() { return g_msg1; }
const char *msgLine2() { return g_msg2; }
uint32_t msgAgeMs() { return g_msgMs ? (millis() - g_msgMs) : 0; }

// 按 UTF-8 字符边界拷贝：超长时退到最近的字符起点再截断。
// 原来直接用 strncpy(dst, src, 23)，第 23 字节正好落在一个汉字中间，
// 留下半个 UTF-8 序列，屏上就渲染成两个怪字符——不是缺字，是切断了字。
static void copyUtf8(char *dst, size_t dstSz, const char *src) {
  size_t n = strlen(src);
  if (n >= dstSz) {
    n = dstSz - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;  // 回退到字符起始字节
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

// 字库白名单：gen_cnfont.py 默认收 GB2312 一级全部 3755 字，这个常量其实已经
// 不起作用了，留着是为了 --slim 模式（只收源码字）下还能编译。
// 现在字基本不缺，"三""好"这类常用字以前就是漏在白名单外的。
__attribute__((used)) static const char *const kGlyphCharset =
    "桥通断了已开连接正在扫描数据超时等待测试完毕可以上来请拧转把保持秒松手看结果"
    "检查板子否断电清除按一下关闭第次重试信号弱靠近车身电压电流功率温度循环均"
    "衡压差单体最高低满充放保护告警正常异常重启版本固件时间准备开始记录中完成"
    "蓝牙搜索找到台设备选中信号强无敌测久点稍等马上";

static void setMsg(const char *a, const char *b) {
  copyUtf8(g_msg1, sizeof(g_msg1), a);
  copyUtf8(g_msg2, sizeof(g_msg2), b ? b : "");
  g_msgMs = millis();
  // 喊话也走倒计时：按不到按钮时靠它兜底。
  s_msgHideAt = millis() + MSG_AUTO_CLOSE_MS;
}

// 剩余秒数，给屏幕画"按一下关 15s"用；-1 表示不会自动关。
int msgRemainS() {
  if (!s_msgHideAt) return -1;
  int32_t d = (int32_t)(s_msgHideAt - millis());
  return d > 0 ? (int)((d + 999) / 1000) : 0;
}

static void setMsgFor(const char *a, const char *b, uint32_t ms) {
  setMsg(a, b);
  s_msgHideAt = millis() + ms;
}

static void clearMsg() {
  g_msg1[0] = 0;
  g_msg2[0] = 0;
  g_msgMs = 0;
  s_msgHideAt = 0;
}

static void handleHashCmd(const char *p) {
  // "# GO" 和 "#GO" 一视同仁：先吃掉前导空格再匹配关键字。
  // 之前空格被当成正文，导致 "# GO" 被判成"自定义文字 GO"，内置话术全部失效。
  while (*p == ' ') p++;
  if (!strncmp(p, "NET", 3)) return;              // 纯心跳，只刷网OK
  if (!strncmp(p, "OK", 2)) { setMsg("测试完毕", "可以上来了"); return; }
  if (!strncmp(p, "WAIT", 4)) { setMsg("正在抓数据", "请保持不动"); return; }
  if (!strncmp(p, "GO", 2)) { setMsg("请拧转把", "保持 15 秒"); return; }
  if (!strncmp(p, "STOP", 4)) { setMsg("可以松手", "等我看结果"); return; }
  if (!strncmp(p, "CHECK", 5)) { setMsg("请检查板子", "是否断电"); return; }
  if (!strncmp(p, "CLEAR", 5)) { g_edgeTest = false; clearMsg(); return; }
  if (!strncmp(p, "EDGE", 4)) { g_edgeTest = true; clearMsg(); return; }
  if (*p) { setMsg(p, ""); return; }              // # 任意文字
}

// ---------------- 统一命令：dev <组> <动作> [参数] ----------------
// 约定（iot-skill 远程调试）：全小写、单空格分词、一行一条、大小写不敏感；
// 参数永远在最后（say 之后整行原样当文字）；每条命令回一行回执：
//   成功   [CMD] OK dev shot
//   失败   [CMD] ERR ...
// 旧的单字母命令（P/D/?/R/S/H/X）和 "# 文字" 先留作别名，等脚本全换完再删。
// devWord: 匹配整词（不区分大小写），后面必须是行尾或空格；"statusx" 不算 status。
static bool devWord(const char *s, const char *w, const char **rest) {
  size_t i = 0;
  for (; w[i]; i++) {
    if (tolower((unsigned char)s[i]) != w[i]) return false;
  }
  if (s[i] != 0 && s[i] != ' ') return false;
  while (s[i] == ' ') i++;
  if (rest) *rest = s + i;
  return true;
}

static void handleDevCmd(const char *p) {
  while (*p == ' ') p++;
  const char *rest = nullptr;
  if (!*p) {
    jkLogLine("[CMD] ERR dev 缺少子命令，发 dev help");
    return;
  }
  if (devWord(p, "help", &rest)) {
    jkLogLine("[CMD] OK dev help");
    jkLogLine("[CMD]   dev status | dev shot | dev log | dev say 文字 | dev clear | dev reboot");
    jkLogLine("[CMD]   dev page edge|main | dev bt scan|reset|raw | dev pin 1234|clear");
    return;
  }
  if (devWord(p, "status", &rest)) {
    jkLogf("[CMD] OK dev status st=%d rssi=%d 帧=%lu 坏帧=%lu 丢=%lu\n", (int)st,
                  (int)JkBms::rssi(), (unsigned long)JkBms::frameCount(),
                  (unsigned long)JkBms::frameErrorCount(), (unsigned long)jkLogDropped());
    return;
  }
  if (devWord(p, "shot", &rest)) {
    jkLogLine("[CMD] OK dev shot 截屏导出显存");
    Ui::dumpScreenStart();
    return;
  }
  if (devWord(p, "log", &rest)) {
    jkLogLine("[CMD] OK dev log 导出日志");
    Logbuf::dumpSerial();
    return;
  }
  if (devWord(p, "say", &rest)) {
    if (!*rest) { jkLogLine("[CMD] ERR dev say 缺少文字"); return; }
    jkLogf("[CMD] OK dev say %s\n", rest);
    setMsg(rest, "");
    return;
  }
  if (devWord(p, "clear", &rest)) {
    g_edgeTest = false;
    clearMsg();
    jkLogLine("[CMD] OK dev clear");
    return;
  }
  if (devWord(p, "reboot", &rest)) {
    jkLogLine("[CMD] OK dev reboot");
    delay(120);
    ESP.restart();
    return;
  }
  if (devWord(p, "page", &rest)) {
    if (devWord(rest, "edge", &rest)) {
      g_edgeTest = true;
      clearMsg();
      jkLogLine("[CMD] OK dev page edge");
      return;
    }
    if (devWord(rest, "main", &rest)) {
      g_edgeTest = false;
      clearMsg();
      g_screen = 0;
      jkLogLine("[CMD] OK dev page main");
      return;
    }
    jkLogf("[CMD] ERR dev page 不认识的页 '%s'（edge|main）\n", rest);
    return;
  }
  if (devWord(p, "bt", &rest)) {
    if (devWord(rest, "scan", &rest)) {
      jkLogLine("[CMD] OK dev bt scan 重新扫描");
      startScan();
      return;
    }
    if (devWord(rest, "reset", &rest)) {
      jkLogLine("[CMD] OK dev bt reset 复位蓝牙连接");
      enterRetry();
      return;
    }
    if (devWord(rest, "raw", &rest)) {
      jkLogLine("[CMD] OK dev bt raw 导出最近一帧原始字节");
      JkBms::dumpRaw();
      return;
    }
    jkLogf("[CMD] ERR dev bt 不认识的子命令 '%s'（scan|reset|raw）\n", rest);
    return;
  }
  if (devWord(p, "pin", &rest)) {
    if (devWord(rest, "clear", &rest)) {
      Settings::clearPin();
      g_pinSaved[0] = 0;
      jkLogLine("[CMD] OK dev pin clear 已清除存档密码");
      return;
    }
    size_t n = strlen(rest);
    bool ok = (n == 4 || n == 6);
    for (size_t i = 0; i < n && ok; i++) {
      if (rest[i] < '0' || rest[i] > '9') ok = false;
    }
    if (!ok) {
      jkLogLine("[CMD] ERR dev pin 需要 4 或 6 位数字（dev pin 1234 | dev pin clear）");
      return;
    }
    Settings::savePin(rest);
    strncpy(g_pinSaved, rest, sizeof(g_pinSaved) - 1);
    jkLogf("[CMD] OK dev pin 已保存 %s\n", g_pinSaved);
    return;
  }
  if (devWord(p, "set", &rest)) {
    jkLogLine("[CMD] ERR dev set 是预留命令，现在没有可设项");
    return;
  }
  jkLogf("[CMD] ERR 未知命令 dev %s\n", p);
}

static void pollUartCmd() {
  while (Serial0.available() > 0) {
    int c = Serial0.read();
    if (c < 0) break;
    s_uartRxDbg++;   // 只计数，不再逐字节打日志（调试期用完就撤）

    if (c == '\n' || c == '\r') {
      if (s_cmdLen > 0 && !s_cmdOverflow) {
        s_cmdBuf[s_cmdLen] = 0;
        if (s_cmdBuf[0] == '#') {   // 网络心跳 / 远程喊话，不打印（5 秒一条会刷屏）
          s_netLastMs = millis();
          s_netEver = true;
          handleHashCmd(s_cmdBuf + 1);
          s_cmdLen = 0;
          s_cmdOverflow = false;
          continue;
        }
        // 统一命令：dev 开头（整词，大小写不敏感）走新的分派器。
        // 必须在单字母 switch 之前拦——否则 "dev ..." 会被旧的 'D'（导出日志）吃掉。
        if (devWord(s_cmdBuf, "dev", NULL)) {
          handleDevCmd(s_cmdBuf + 3);
          s_cmdLen = 0;
          s_cmdOverflow = false;
          continue;
        }
        char cc = (char)toupper((unsigned char)s_cmdBuf[0]);
        switch (cc) {
          case 'R':
            jkLogLine("[CMD] R ok 复位蓝牙连接");
            enterRetry();
            break;
          case 'S':
            jkLogLine("[CMD] S ok 重新扫描");
            startScan();
            break;
          case 'D':
            jkLogLine("[CMD] D ok 导出日志");
            Logbuf::dumpSerial();
            break;
          case 'X':
            jkLogLine("[CMD] X ok 重启");
            delay(120);
            ESP.restart();
            break;
          case 'H':
            jkLogLine("[CMD] H ok 导出最近一帧原始字节");
            JkBms::dumpRaw();
            break;
          case 'P':
            jkLogLine("[CMD] P ok 截屏导出显存");
            Ui::dumpScreenStart();
            break;
          case '?':
            jkLogf("[CMD] ? ok st=%d rssi=%d 帧=%lu 坏帧=%lu 丢=%lu\n", (int)st,
                          (int)JkBms::rssi(), (unsigned long)JkBms::frameCount(),
                          (unsigned long)JkBms::frameErrorCount(),
                          (unsigned long)jkLogDropped());
            break;
          default:
            jkLogf("[CMD] 忽略 '%s'\n", s_cmdBuf);
            break;
        }
      } else if (s_cmdOverflow) {
        jkLogLine("[CMD] 超长行已丢弃");
        // 静默丢弃是最难查的一种失败：屏上什么都不出现，发的人只会以为链路断了。
        setMsgFor("喊话太长", "请少于42个字", 6000);
      }
      s_cmdLen = 0;
      s_cmdOverflow = false;
    } else if (c < 0x20) {
      // 控制字符当噪声清空；但空格必须保留 —— "# 文字" 这个格式里，
      // 空格就是分隔符。之前把空格也过滤掉，" 桥通了" 变成 "#桥通了"，
      // 判 p[0]==' ' 永远不成立，喊话全军覆没。
      s_cmdLen = 0;
      s_cmdOverflow = false;
    } else if (s_cmdLen == 0 && c > 0x7E) {
        // 行首出现非 ASCII，基本就是 ESP-01 上电时 74880 的乱码，丢掉；
        // 但行内（s_cmdLen>0）必须放行，否则中文喊话的 UTF-8 字节会被当噪声清掉。
        s_cmdLen = 0;
        s_cmdOverflow = false;
      } else if (s_cmdLen < sizeof(s_cmdBuf) - 1) {
        s_cmdBuf[s_cmdLen++] = (char)c;
      } else {
        s_cmdOverflow = true;  // 超过 127 字节：丢到下一个换行为止
      }
  }
}

void setup() {
  Serial.begin(115200);
  jkLogInit();            // 第二路日志：UART0 -> ESP-01 串口桥
  delay(300);
  jkLogf("\n== JK-BMS OLED monitor v%s ==\n", FW_VERSION);

  // 看门狗：主循环一旦卡住超过 15 秒就自动重启，别让板子永远僵在那儿。
  {
    esp_task_wdt_config_t cfg = {};
    cfg.timeout_ms = 15000;
    cfg.idle_core_mask = 0;      // 只盯主循环，不盯 idle
    cfg.trigger_panic = true;
    esp_err_t e = esp_task_wdt_init(&cfg);
    if (e != ESP_OK) {
      // 已经初始化过了，直接改超时
      esp_task_wdt_reconfigure(&cfg);
    }
    esp_task_wdt_add(NULL);
  }

  btnSetup();
  Ui::begin();
  JkBms::begin();
  Logbuf::begin();
  // 记下这次是怎么启动起来的：1=上电 3=软件重启 4=崩溃 5/6/7=看门狗 9=掉电
  jkLogf("[BOOT] 复位原因=%d\n", (int)esp_reset_reason());
  Logbuf::printf("BOOT v%s rst=%d", FW_VERSION, (int)esp_reset_reason());

  g_hasTarget = Settings::load(g_mac, sizeof(g_mac), g_name, sizeof(g_name), &g_type);
  if (Settings::loadPin(g_pinSaved, sizeof(g_pinSaved))) {
    jkLogf("[PIN] 已载入存档密码 %s（%u 位）\n", g_pinSaved, (unsigned)strlen(g_pinSaved));
  }
  g_paired = Settings::loadPaired();
  jkLogf("[PAIR] 配对状态：%s\n", g_paired ? "已配对过" : "未配对");
  if (g_hasTarget) {
    jkLogf("[APP] saved target %s (%s) type=%u\n", g_name, g_mac, g_type);
  } else {
    jkLogLine("[APP] no saved target, will scan");
  }

  Ui::splash(g_hasTarget ? g_mac : nullptr);
  setState(ST_SPLASH);
}

void loop() {
  uint32_t tLoop = millis();
  esp_task_wdt_reset();  // 每圈喂狗：真卡住不喂，15 秒后自动重启
  pollButton();
  pollUartCmd();          // 串口桥下行命令（R/S/D/X/?）
  Logbuf::tick();
  JkBms::loop();

  // v0.12.6：BLE 配对密码页。连接中/运行中都要轮询（配对发生在连上那一刻，状态还是 CONNWAIT）
  pollPin();
  // 配对成功 → 把这次输的 6 位密码存 NVS，下次连之前预置成静态 passkey 免再输；并记“已配对”
  {
    int ps = JkBms::pairState();
    if (ps == 3 && g_pairLastSt != 3) {
      const char *pt = JkBms::pairPinText();
      if (pt && strlen(pt) >= 4) {
        strncpy(g_pinSaved, pt, sizeof(g_pinSaved) - 1);
        Settings::savePin(g_pinSaved);
        jkLogf("[PAIR] 配对成功，密码 %s 已存 NVS\n", g_pinSaved);
      }
      g_paired = true;
      Settings::savePaired(true);
    }
    g_pairLastSt = ps;
  }

  switch (st) {
    case ST_SPLASH:
      if (millis() - stSince > SPLASH_MS) {
        if (g_hasTarget) {
          doConnect();
        } else {
          startScan();
        }
      }
      break;

    case ST_SCAN:
      if (JkBms::scanPoll()) afterScan();
      break;

    case ST_CONNWAIT: {
      int r = JkBms::connectPoll();
      if (r == 1) {
        enterRun();
      } else if (r == -1) {
        enterRetry();
      } else if (millis() - g_connT0 > CONNECT_ABORT_MS && !g_abortSent) {
        // 只请求一次中止，然后等任务自己退出（connectPoll 会返回 -1）。
        // 千万别删任务：蓝牙栈会去 notify 已删除任务的信号量，直接 panic。
        jkLogf("[APP] 连接超时（%d 秒），请求中止\n", CONNECT_ABORT_MS / 1000);
        g_abortSent = true;
        JkBms::connectAbort();
      }
      break;
    }

    case ST_RUN:
      if (!JkBms::isConnected()) {
        enterRetry();
      } else if (noFramesYet() && !g_pinMode && millis() - stSince > 60000) {
        // 连上了却 60 秒一帧都没有：保护板接受了连接但不发数据。
        // 一直挂着更没戏，主动断开重连一次，有机会换到一个"愿意服务"的连接。
        // 密码页开着时不走这条：人正在输密码，断开就把输入冲掉了。
        jkLogLine("[APP] 连上 60 秒无数据，主动断开重连");
        Logbuf::printf("RUN 60s 无帧，重连");
        enterRetry();
      } else {
        // 密码页的轮询已提到 loop() 顶部统一做（v0.12.6：配对页在 CONNWAIT 也要能弹）
        computeScreens();
        // 轻按翻到别的页后，3 秒没再按就自动回首页（g_screen=0 是总览页）。
        // 只看"不是首页"还不行——刚上电 g_pageAt=0，millis() 可能小于 3000，
        // 用差值比较在溢出时也对；g_pageAt 为 0 时说明还没按过，本身 g_screen 就是 0。
        if (g_screen != 0 && g_pageAt != 0 &&
            (uint32_t)(millis() - g_pageAt) >= PAGE_AUTO_RETURN_MS) {
          g_screen = 0;
        }
      }
      break;

    case ST_RETRY:
      if (!g_retryPaused && (int32_t)(millis() - g_retryAt) >= 0) doConnect();
      break;

    case ST_LIST:
      // 一台都没扫到：提示页停 NO_DEVICE_DWELL_MS 后自动重新搜索，循环扫（v0.12.1）。
      // 扫到了设备就停着等用户选，不自动重扫（否则选到一半列表会被冲掉）。
      if (JkBms::scanCount() == 0 && millis() - stSince >= NO_DEVICE_DWELL_MS) {
        jkLogLine("[APP] 没扫到设备，自动重新搜索");
        startScan();
      }
      break;

    default:
      break;
  }

  static uint32_t lastRender = 0;
  if (millis() - lastRender >= UI_REFRESH_MS) {
    lastRender = millis();
    render();
  }

  // 截屏：每圈只发一片，发完就返回。间隔靠主循环本身——比原来在函数里 delay
  // 更像"慢速流水"，桥有时间把上一片发到 MQTT，主循环也一直在喂狗。
  Ui::dumpPoll();

  // 谁把主循环拖慢了就点名：超过 2 秒记一笔，看门狗是 5 秒，留出足够的提前量。
  uint32_t dtLoop = millis() - tLoop;
  if (dtLoop > 2000) {
    jkLogf("[PERF] 本轮 loop 耗时 %lums\n", (unsigned long)dtLoop);
  }
}
