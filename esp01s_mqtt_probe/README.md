# ESP-01S MQTT 跳闸探针

把电饭煲机械开关的通断状态变成 MQTT 消息，同时支持远程控制一个继电器。

当前版本 **v0.3**，验证状态：软件链路已通，220 V 光耦部分未接入。

---

## 一、它做什么

电饭煲的机械开关按下时，两个触点短路，两端没有电压；限温器跳开（饭熟了）时，开关断开，两端出现 220 V。

探针跨接在开关两端：

| 开关状态 | 两端电压 | 检测结果 | 上报 |
|---|---|---|---|
| 按下（煮饭中） | 0 V | 光耦截止，引脚高电平 | `state=normal` |
| 跳开（饭熟了） | 220 V | 光耦导通，引脚低电平 | `state=trip` |

同时设备订阅一条命令主题，收到 `ON` 就把继电器吸合，可做远程启动。

---

## 二、引脚定义

ESP-01S 只引出 8 个脚，本项目四个信号脚全部占满。

| 脚号 | 名称 | 本项目用途 | 方向 | 说明 |
|---|---|---|---|---|
| 1 | GND | 公共地 | — | 所有外设必须共地 |
| 2 | GPIO2 | 清配置输入 | 输入 | 短接 GND 触发；板载蓝灯挂在这 |
| 3 | GPIO0 | 继电器控制 | 输出 | 低电平吸合 |
| 4 | RXD / GPIO3 | 跳闸检测 | 输入 | 光耦输出接这里，低电平 = 跳闸 |
| 5 | TXD / GPIO1 | 日志输出 | 输出 | `SERIAL_TX_ONLY`，只发不收 |
| 6 | CH_PD / EN | 芯片使能 | — | 必须接 3.3 V，不能悬空 |
| 7 | RST | 复位 | — | 悬空即可，低电平复位 |
| 8 | VCC | 供电 | — | **3.3 V，禁止 5 V**，峰值需 300 mA |

### 两个 strapping 脚的限制

GPIO0 和 GPIO2 在**每次复位瞬间**都会被采样：

| GPIO0 | GPIO2 | 结果 |
|---|---|---|
| 高 | 高 | 正常启动 ✅ |
| 低 | 高 | 进串口下载模式，程序不跑 ❌ |
| 任意 | 低 | 起不来 ❌ |

所以：

- 跳闸检测只能用 GPIO3，不能用 GPIO0/GPIO2
- 清配置只允许**瞬时短接** GPIO2，不能接常闭按钮（按钮卡住就再也起不来）

### 模块没有引出的

ADC、GPIO15、GPIO16 都没引出。没有 GPIO16 就无法做深度睡眠定时唤醒。

---

## 三、MQTT 主题

设备 ID 默认取 MAC 去冒号。本机 MAC `48:3F:DA:00:0F:3C`，所以 ID 是 `483FDA000F3C`。

| 主题 | 方向 | payload | 属性 |
|---|---|---|---|
| `probe/<dev>/state` | 设备 → 订阅方 | `trip` / `normal` | retained, QoS 1 |
| `probe/<dev>/lwt` | 设备 → 订阅方 | `online` / `offline` | retained, QoS 1，`offline` 为遗嘱 |
| `probe/<dev>/relay/set` | 订阅方 → 设备 | `ON` / `OFF` | 设备订阅 |
| `probe/<dev>/relay/state` | 设备 → 订阅方 | `ON` / `OFF` | retained, QoS 1 |
| `probe/<dev>/hb` | 设备 → 订阅方 | `1` | 不 retain，5 分钟一次 |

### 订阅示例

```bash
# 全部
mosquitto_sub -h <broker> -t 'probe/#' -v

# 只看所有设备的状态
mosquitto_sub -h <broker> -t 'probe/+/state' -v

# 只看这一台
mosquitto_sub -h <broker> -t 'probe/483FDA000F3C/#' -v
```

### 控制继电器

```bash
mosquitto_pub -h <broker> -t 'probe/483FDA000F3C/relay/set' -m 'ON'
```

设备执行后会回报 `relay/state = ON`。

**注意：`relay/set` 不要设 retained。** 一旦发了 retained 的 `ON`，设备每次重连都会立刻吸合一次。

### 状态判定要两条一起看

| state | lwt | 含义 |
|---|---|---|
| `trip` | `online` | 真的跳闸，饭好了 |
| `normal` | `online` | 正在煮，或开关未按下 |
| 任意 | `offline` | 设备失联，状态不可信 |

只看 `state` 不看 `lwt` 会被 retained 消息骗：设备断电后 `state` 永远停在最后那个值。

---

## 四、编译与烧录

本机已具备完整工具链，不需要额外安装。

### 环境

| 组件 | 位置 |
|---|---|
| PlatformIO | 6.2.0（pip 全局） |
| ESP8266 平台 | `~/.platformio/platforms/espressif8266` |
| Arduino 框架 | `~/.platformio/packages/framework-arduinoespressif8266` |
| xtensa 编译器 | `~/.platformio/packages/toolchain-xtensa` |
| esptool | Python 包 5.7.0（系统里还有一份源码在 `esptool/`） |

### 编译

```bash
cd ESP8266_ESP01S/esp01s_mqtt_probe
pio run
```

工程结构：

```
esp01s_mqtt_probe/
├── platformio.ini
├── esp01s_mqtt_probe.ino      ← 源文件（Arduino IDE 也能直接打开）
├── src/
│   └── esp01s_mqtt_probe.ino  ← 编译时用的副本，改完要同步
├── ap_test/
│   └── ap_test.ino            ← 最小 AP 测试，排障用
└── README.md
```

**改代码后记得把根目录的 `.ino` 复制到 `src/`**，否则编译的是旧版本。

### 烧录

PlatformIO 自带的 esptool 3.0 握手容易超时，改用 Python 的 esptool 5.7：

```bash
python -m esptool --port COM46 --baud 115200 write-flash \
  --flash-mode dout --flash-freq 40m --flash-size 1MB \
  0x0 .pio/build/esp01_1m/firmware.bin
```

串口号按实际改（设备管理器里看 CH340 那个）。

### 烧录接线

```
USB-TTL          ESP-01S
3.3V  ─────────── VCC
GND   ─────────── GND
TXD   ─────────── RXD     交叉
RXD   ─────────── TXD     交叉
GND   ─────────── GPIO0   烧录时必须拉低
3.3V  ─────────── CH_PD   转接板一般已处理
```

### 资源占用

| 项目 | 用量 | 上限 |
|---|---|---|
| Flash | 319 KB | 761 KB（41.9%） |
| RAM | 30.8 KB | 81.9 KB（37.7%） |

1 MB Flash 还有一半余量，但装不下 OTA 双分区。

---

## 五、首次配网

没有配置时，上电**立即**开热点（不需要等超时）。

1. 手机连 `ESP01S-XXXX`（XXXX 是芯片 ID 后三位十六进制，开放网络）
2. 浏览器打开 `192.168.4.1`，通常会自动弹出
3. 选 WiFi、填密码
4. 填 MQTT 服务器地址和端口
5. 设备 ID 已预填为 MAC，可改成好记的名字
6. 保存并重启

页面里密码框留空表示不修改原密码。

### 连不上时的行为

- 有配置但 10 秒连不上 WiFi → 自动开热点
- AP 模式下每 60 秒后台重试一次，路由器恢复会自动切回在线

---

## 六、清配置

不用重烧、不用联网，两种方式。

### 方式一：短接 GPIO2 到 GND

**先上电，等约 3 秒启动完成，再短接。** 上电瞬间就短接会导致启动失败。

按住期间只计时，**松手那一刻才执行**：

| 按住时长 | 松手后 |
|---|---|
| < 8 秒 | 不动作 |
| 8–30 秒 | 只清 WiFi（ssid / pass），broker 配置保留 |
| ≥ 30 秒 | 恢复出厂（全部回默认） |

清完自动重启并开热点。

板载蓝灯挂在 GPIO2 上，短接时会被点亮，但电流只有 0.2 mA，只是很暗的微亮，不能当指示灯用。

### 方式二：AP 页面按钮

配网页底部有两个按钮：**只清 WiFi 配置**、**恢复出厂设置**，效果和短接完全一致。

### 实测验证记录（v0.3.1）

| 用例 | 预期 | 实测 | 结论 |
|---|---|---|---|
| 上电后静置 45 秒，不碰 GPIO2 | 不触发，配置完好 | 串口无 `clear pin DOWN`，无重置 | 通过 |
| 启动时打印 GPIO2 空闲电平 | 1 | `GPIO2 idle level = 1` | 通过 |
| 短接 GPIO2 约 10 秒后松手 | 只清 WiFi，host/port/user 保留 | `clear pin UP after 10s` → `CLEAR WIFI` | 通过 |
| 短接不足 8 秒后松手 | 忽略，不做任何清空 | `too short, ignored` | 通过 |
| 短接到 30 秒以上 | 恢复出厂 | `FACTORY RESET` | 通过 |

**v0.3 踩过的坑（已修复）**：GPIO2 原先用 `pinMode(INPUT)`，板上只有一颗 LED 经 2k2 接 VCC，高阻输入时电平漂浮、被读成低电平。程序因此认为"有人一直按住"，从开机 3 秒后就在暗中计时，超过 30 秒后任意一次电平跳变都会被判为"松手且时长足够"，直接恢复出厂。所以现象是"明明只按了 10 秒，配置却全没了"。修复方式是改成 `INPUT_PULLUP` 并加入 60 ms 去抖。

### 怎么确认板上跑的是哪一版阈值

上电时串口会打印当前生效的阈值：

```
[boot] clear pin: >= 8s clear wifi, >= 30s factory reset
[boot] GPIO2 idle level = 1
```

`GPIO2 idle level` 必须是 **1**。如果是 0，说明引脚没被上拉住，设备会在你没碰它的时候就开始计时，超过 30 秒后任意一次电平跳变都会触发恢复出厂。

如果阈值打印的是别的数字，说明板子上还是旧固件。

清网和出厂执行时也会分别打印：

```
[cfg] CLEAR WIFI -> ssid/pass only, host/port/user kept
[cfg] FACTORY RESET -> all fields back to default
```

看到第二行，说明按超了 30 秒。

### 恢复出厂之后

- WiFi、broker、端口、账号密码全部回到默认
- 设备 ID 变回自己的 MAC，不会和其他设备撞

---

## 七、验证流程

### 1. 上电

```bash
mosquitto_sub -h <broker> -t 'probe/#' -v
```

应依次看到：

```
probe/483FDA000F3C/lwt          online
probe/483FDA000F3C/state        normal
probe/483FDA000F3C/relay/state  OFF
```

### 2. 跳闸模拟

**拔掉 USB-TTL 的 TXD 线**，保留 VCC / GND。用镊子把 `RXD` 短到 GND：

| 动作 | 期望 |
|---|---|
| 悬空 | `state normal` |
| 短接 RXD → GND | `state trip` |
| 松开 | `state normal` |

**不要用镊子横跨两排**，中间隔着 GPIO0 和 GPIO2，容易把 3.3 V 和 GND 短在一起。稳妥做法是从 GND 引一根杜邦线出来，镊子一头碰线一头点 RXD。

### 3. 继电器

```bash
mosquitto_pub -h <broker> -t 'probe/483FDA000F3C/relay/set' -m 'ON'
```

应看到 `relay/state ON`，GPIO0 变低，板载蓝灯亮。

### 4. 掉线

拔掉供电，30–45 秒后：

```
probe/483FDA000F3C/lwt          offline
```

### 5. 串口日志

`GPIO1 (TX)` 接 USB-TTL 的 `RXD`，115200 波特率：

```
[boot] ESP-01S probe v0.3
[boot] MAC=48:3F:DA:00:0F:3C  dev=483FDA000F3C
[cfg] dev=483FDA000F3C
[cfg] host=192.168.1.10:1883
[cfg] no wifi, going to AP
[ap] ssid: ESP01S-F3C
```

关键两条分支：

- `[cfg] no wifi, going to AP` → 无配置，立即开热点
- `[wifi] connecting...` → 有配置，连不上会在 10 秒后开热点

---

## 八、配置为什么不会丢

EEPROM 里存两份，各带 CRC32 和写入序号：

```
槽 A：magic | ver | seq | 数据 | crc
槽 B：magic | ver | seq | 数据 | crc
```

- 每次保存写**较旧**的那一槽，另一槽保持上一次的有效版本
- 读取时两槽都校验 CRC，取序号大的有效槽
- 写完立刻读回比对，确认落盘

即使清配置时正好停电，把其中一槽写坏，另一槽还能把配置救回来。

除短接清配置和页面操作外，**代码任何地方都不写 Flash**，所以掉电、看门狗复位、网络异常都不会影响配置。

---

## 九、故障排查

| 现象 | 排查方向 |
|---|---|
| 搜不到热点 | ① 有配置要等 10 秒；② 电源不足（USB-TTL 的 3.3 V 只有 100 mA，起 AP 要 300 mA）；③ 手机离远或切到 5 G |
| 上电完全没反应 | CH_PD 没接高；GPIO0 或 GPIO2 被拉低；供电不足 |
| 串口反复打印 `[boot]` | 电源不够，brownout 复位 |
| 能连热点但页面打不开 | 手动输 `192.168.4.1`，别用 https |
| 连上 WiFi 但 broker 连不上 | 地址/端口/账号填错；broker 没开匿名访问 |
| 烧录超时 `Failed to connect` | GPIO0 未拉低；换 esptool 5.7 并加大 `--connect-attempts` |
| 设备一直"在线"但收不到状态 | 只看 `state` 没看 `lwt`，被 retained 的旧值骗了 |

### 最小 AP 测试

怀疑代码有问题时，烧 `ap_test/ap_test.ino`，它只开热点并打印状态，不读 EEPROM、不连 MQTT：

```bash
pio run -e esp01_1m -t upload   # 需先把 ap_test 放进 src 或用 Arduino IDE 烧
```

| 串口现象 | 结论 |
|---|---|
| 无任何输出 | 启动失败或供电不足 |
| `softAP result: OK` | 热点正常，问题在手机侧或天线 |
| `softAP result: FAIL` | 内存不足或模式切换失败 |

---

## 十、硬件检测电路

### 检测原理

探针**并接**在电饭煲机械开关两端（不是串联，串联电饭煲就不工作了）：

| 开关状态 | 两端压差 | 光耦 | GPIO3 |
|---|---|---|---|
| 按下（加热中） | 0 V | 截止 | 高 |
| 跳开（饭熟） | 220 V | 导通 | 低 |

### 光耦选型

两条路都能用：

**方案 A：交流输入光耦**（PC814 / EL814 / LTV-814）

内部两只 LED 反向并联，正负半周都导通，输出连续，不需要额外保护二极管。

**方案 B：普通光耦 + 反向保护**（PC817 + 1N4007）

PC817 内部只有一只 LED，反向耐压仅 6 V，220 V 负半周会直接击穿。必须在 LED 两端反并联一只 1N4007（1000 V / 1 A）给负半周提供通路：

```
220V L ──[ R ]──┬──|>|──┐
                │ PC817 │
                └──|<|──┘
                  1N4007
                     │
                   220V N
```

- 1N4007 的色环端（阴极）接 PC817 的 1 脚（阳极）
- **绝对不能用 1N4148**，反向耐压只有 75 V，同样会被击穿
- 1N4007 外观：黑色圆柱、一端银色色环、两根轴向引脚；1N4148 是橙红透明玻璃封装，一眼可辨

PC817 的 CTR（最小 50%）比 PC814（最小 20%）高一倍多，同样电流下驱动能力反而更好。

### 限流电阻

\[
R = \frac{311 - 1.2}{I_F}
\]

- \(I_F\) 取 2–3 mA，得 R ≈ 100–150 kΩ（100 kΩ 时约 2.2 mA）
- 功率 \(P = 220^2 / R\)：100 kΩ 时为 0.48 W，选 **2 W**
- **耐压由电阻的工作电压决定，不是功率**：220 V 峰值 311 V，1/4 W 色环只有 250 V 耐压，会击穿。必须用 1 W 以上金属氧化膜（350 V+）
- 阻值不够时可用多颗串联，功耗和耐压都能分摊

### 输出侧

- 集电极（PC817 的 4 脚）接 GPIO3
- 发射极（PC817 的 3 脚）接 GND
- GPIO3 用 10 kΩ 上拉到 3.3 V

### 滤波电容（关键，不加必抖）

**PC817 单向导通，输出是 100 Hz 脉冲**：正半周 5 ms 导通、负半周 5 ms 截止。不滤波时 GPIO3 在 0 V 和 3.3 V 之间来回跳，固件 20 ms 采样随机命中，表现就是"状态抖动、不稳定"。

必须在 GPIO3 到 GND 之间并一颗电容，容量按截止 5 ms 内电压不超过 0.8 V（低电平判定门槛）计算：

\[
10\text{k}\Omega \times C > 18\ \text{ms} \quad \Rightarrow \quad C > 1.8\ \mu\text{F}
\]

| 容量 | RC | 5 ms 后电压 | 结果 |
|---|---|---|---|
| 1 nF | 10 µs | 3.3 V | 无效 |
| 100 nF | 1 ms | 3.28 V | 无效 |
| 4.7 µF | 47 ms | 0.33 V | 可用 |
| 10 µF | 100 ms | 0.16 V | 推荐 |
| 47 µF | 470 ms | 0.035 V | 可用，偏大 |
| 1000 µF | 10 s | — | 有害，见下 |

**容量不是越大越好。** 铝电解漏电流约 \(0.01CV\)，1000 µF / 16 V 就有 160 µA，而 10 kΩ 上拉只供 330 µA，高电平被拖到 1.7 V，低于 ESP8266 的 2.475 V 判定门槛，反而误判。另外 RC 到 10 s 时上电要 30 s 才稳定，超过固件 3 s 静默期，会产生假 trip。

电容在 3.3 V 侧，耐压 16 V 足够，不必用高压电容。电解注意正极接 GPIO3、负极接 GND。

### 保险丝

**必须串 100 mA 保险丝。** 限流电阻或光耦一旦击穿短路，等于把开关永久短接，电饭煲会一直加热不复位。这是整个方案唯一真正危险的地方。

### 实测

PC817 + 1N4007 + 47 µF / 10 kΩ 上拉，装好后 GPIO3 跳闸时稳定在 0.1 V 以下、恢复正常后稳定在 3.0 V 以上，状态不再抖动。

---

## 十一、尚未完成

- **继电器实物接线**：代码已驱动 GPIO0，未接模块验证实际吸合
- **保温片、单/双极开关的实际差异**：需按具体机型确认
- **OTA**：1 MB Flash 装不下双分区，改逻辑仍需拆机

---

## 十二、版本记录

| 版本 | 变更 |
|---|---|
| v0.1 | 基础 MQTT 上报、LWT、retained、GPIO3 检测、GPIO0 继电器 |
| v0.2 | 增加 AP 热点配网、EEPROM 存配置、页面配置表单 |
| v0.3 | 设备 ID 改为 MAC；双槽 EEPROM + CRC32；GPIO2 分级清配置；日志移到 GPIO1；WiFi 超时 25s → 10s；清配置阈值 5/10s → 8/30s |
| v0.3.1 | 修复 GPIO2 悬空被误读为低电平：`INPUT` 改 `INPUT_PULLUP`，清配置脚加 60 ms 去抖，启动打印空闲电平 |

硬件侧（固件未改动）：PC817 + 1N4007 + 47 µF 检测电路已装到电饭煲上实测通过，跳闸状态稳定不抖。选型与计算见第十节。

---

## 许可

内部项目，未授权勿外传。
