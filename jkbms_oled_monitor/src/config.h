#pragma once

// ======== 版本 ========
// 改功能/修 bug 就要动这一行——提交前先看它变没变（见 iot-skill references/delivery.md）。
// 0.10.0：补上 0.9.1 之后积压的一批改动（外框内缩、#EDGE、SSD1306 驱动修正、
// 弹窗 15 秒倒计时、截屏两段式、重试间隔 15 秒、截屏冻结超时兜底）。
// 0.11.0：命令改成 dev 前缀的统一命令（dev status/shot/log/say/page/bt/set...），
// 旧单字母保留为别名。
// 0.11.1：运行页被按键翻走后，3 秒无操作自动回首页（误按了不用管它）。
// 0.11.2：电流改读 offset 158（i16，0.01A，负=放电），修掉 220 那个冻结假值。
// 0.11.3：连上蓝牙后不再盖“数据已就绪”提示页，直接显示首页总览。
// 0.11.4：额定容量只认 0x01 配置帧 off50（改按 u32 读、范围放宽到 1~3000Ah），
//         删掉写死的 15.0Ah 兜底——没读到就显示“--”。
// 0.11.5：首页改版(H2)：竖电池+大功率数字(logisoso24)+电流/电压+当前/额定安时+右侧
//         自动量程功率柱；顶行状态按电流正负自动切 放电/充电/静置。
// 0.11.6：首页小改(H3)：竖电池换矮闪电；左上角加 4 格蓝牙信号条；功率柱只画实格。
// 0.11.7：首页安时比后面加回 SOC 百分比（13.1/15.0Ah 87%），功率柱右移 3px 腾位置。
// 0.11.8：没读到额定容量时只显示 "--/--Ah"，百分号也不显示。
// 0.11.9：按用户要求电流/功率小数点左移一位显示（curScale 0.01→0.001，数值 ÷10）。
// 0.12.0：保护板升级后连蓝牙要密码——新增密码输入页（单键：短按改数、长按下一位，
//         第4/6位弹确认框「提交/继续」，继续绕回第1格原数字保留）；密码存 NVS 下次自动带；
//         发密码帧 JkBms::sendPin（0x05 指令，初稿格式待实测校正）；dev pin 可写/清密码。
// 0.12.1：没扫到蓝牙的提示页停 2 秒后自动重新搜索（不再卡在提示页等按键），循环扫描。
#define FW_VERSION "0.12.1"

// ======== 引脚 ========
// 屏幕排针顺序 GND / VCC / SCL / SDA，按顺序接
#define PIN_I2C_SDA  3
#define PIN_I2C_SCL  4
// 按键：一端 GPIO5，一端 GND，内部上拉，按下为低
// 不要用 GPIO9（BOOT），上电瞬间按住会进下载模式
#define PIN_BUTTON   5
#define PIN_BUTTON2  9      // 板载 BOOT 键（C3 SuperMini 上那颗按键）

// ======== 屏幕 ========
// 0 = SSD1306（本项目用的是 0.96 寸 128×64，SSD1306）
// 1 = SH1106（1.3 寸 JMD1.3D）
// 配错的典型现象：整个画面往右偏 2px、右边被切——因为 SH1106 显存 132 列、
// 起始列从 2 开始，跑到 128 列的 SSD1306 屏上就整体右移了。
#define OLED_SWITCH_SH1106 0
#define OLED_I2C_ADDR      0x3C

// ======== 按键时长 ========
#define BTN_DEBOUNCE_MS   25
#define BTN_SHORT_MAX_MS  1200    // 抖
#define BTN_HOLD3_MS      2000   // 确认/选设备的长按阈值
#define BTN_HOLD_RESET_MS 10000   // 按住多久叫出"是否重置"

// ======== 时序 ========
#define SCAN_SECONDS       12     // 首次扫描时长（广播间隔长的机型需要多等几秒）
#define NO_DEVICE_DWELL_MS 2000   // 一台都没扫到时，提示页停多久后自动重新搜索（v0.12.1）
#define RSSI_WEAK_DBM      (-85)  // 低于这个值判为信号弱，界面上提示靠近
#define UI_REFRESH_MS      200    // 屏幕刷新 5Hz
#define POLL_INTERVAL_MS   1000   // 每秒向保护板要一次实时数据
#define DEVINFO_INTERVAL_MS 60000 // 每分钟要一次设备信息
#define RECONNECT_MIN_MS   6000
// 重试间隔上限。原来 30 秒，但单次连接尝试本身就要卡 30 秒（Bluedroid 的
// 链路超时掐不动，CONNECT_TIMEOUT_S 那个 12 秒在 GAP 握手阶段不生效），
// 两段叠起来一轮 60 秒，屏上看着像"半天不动"。压到 15 秒后一轮约 45 秒。
#define RECONNECT_MAX_MS   15000
#define CONNECT_TIMEOUT_S  12     // 单次连接超时（弱信号握手慢，别设太短）
#define CONNECT_ABORT_MS   15000  // 连接任务卡住多少毫秒就强制结束（实测连上只要 0.5 秒）
#define SPLASH_MS          1500

// ======== 极空识别 ========
// 部分极空型号（疾风 App 这类）广播名是 15 位序列号，比如 50930AM62136333，
// 既不是 JK 开头，也不带 FFE0。按实测到的蓝牙地址前缀认最可靠：
//   28:D4:1E:1D:21:A9  ->  前缀 "28:d4:1e"
// 换一台保护板就改这里；留空表示不按 MAC 判。
#define JK_MAC_PREFIX  "28:d4:1e"
// 名字像序列号（≥14 位、以数字开头、全大写字母数字）也当作极空候选
#define JK_NAME_AS_SERIAL 1

// ======== 协议 ========
#define FRAME_LEN 300   // 极空 JK02 回包固定 300 字节，最后一字节是累加和

// 串口打印原始帧（调试字段偏移时打开，稳定后可关）
#define DUMP_FRAMES 0

// 帧诊断总开关：diffDiag / snapVals / scanCaps / dumpFrame 全归它管。
// 字段偏移已经在这台机器上定死（见 docs/极空BMS-BLE帧字段表.md），
// 正常使用时必须是 0，否则日志每几秒刷几行，串口桥那条链路会被噪声占满。
// 换板子要重新定位偏移时改回 1。
#define DIAG_FRAME 0

// ======== 喊话弹窗 ========
// 自动关闭兜底 15 秒。原来必须按键才关，可人在车边戴着手套、或者按键位置别扭，
// 按不到就一直盖着数据页——比"消息消失太快"更烦。按键仍然随时能关，两条路并存。
// 屏上第三行会显示剩余秒数，不然用户不知道它会不会突然走。
#define MSG_AUTO_CLOSE_MS  15000

// ======== 蓝牙密码（v0.12.0）========
// 保护板升级后连上要密码（官方默认 1234）：连上后 PIN_PROMPT_DELAY_MS 内没收到
// 0x02 实时帧就弹密码输入页；有存档密码时先用存档的自动试一次（PIN_AUTO_DELAY_MS 后）。
// 发出去后 PIN_RESULT_TIMEOUT_MS 内收到帧 = 正确；超时 = 错误，闪 PIN_ERR_SHOW_MS「密码错误」。
#define PIN_AUTO_DELAY_MS    1500
#define PIN_PROMPT_DELAY_MS  3000
#define PIN_RESULT_TIMEOUT_MS 3000
#define PIN_ERR_SHOW_MS      1500

// ======== 运行页翻页 ========
// 轻按翻到单体/温度/信息/诊断页后，多久没再按就自动回首页（0 = 不自动回）。
// 误按了一下不用等它，3 秒后自己回总览；连按仍可继续往后翻（每按一次重新计时）。
#define PAGE_AUTO_RETURN_MS 3000

// ======== 串口桥（ESP-01 / MQTT） ========
// UART0 与 USB 日志双路并行：USB 用于现场烧录，UART0 接 ESP-01 透明桥。
// C3 的 UART0 默认脚 = GPIO21(TX) / GPIO20(RX)，与 USB-JTAG(18/19) 不冲突。
#define UART_BRIDGE_BAUD     115200
#define PIN_UART_TX          21
#define PIN_UART_RX          20
#define UART_BRIDGE_WAIT_MS  150    // UART0 缓冲满时最多等这么久，超时按行丢弃并计数
                                    // 原来是 50ms：截图时 9 片连着发，桥还在把上一片
                                    // 发到 MQTT，50ms 等不出来就直接丢，表现为"图缺一块"。
                                    // 150ms 足够让它排空，代价只是主循环最坏卡一下。