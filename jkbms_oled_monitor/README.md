# jkbms_oled_monitor

极空（JK-BMS）蓝牙保护板的掌上显示器：ESP32-C3 SuperMini + I2C OLED，通电自动连上你选定的那块保护板，
实时显示电压、电流、功率、电量、单体电压、温度、MOS 状态。只用一根四针排线加一个按键，不碰保护板任何设置。

## 硬件

| OLED 排针 | ESP32-C3 SuperMini | 说明 |
| --- | --- | --- |
| GND | GND | |
| VCC | 3.3V | 屏约 15~20mA |
| SCL | GPIO4 | |
| SDA | GPIO3 | |

按键：一端接 **GPIO5**，一端接 GND，内部上拉，按下为低。不需要外接电阻。

> 别用 GPIO9（板载 BOOT 键）：上电瞬间按住会进下载模式，程序不跑。
> 供电自己解决（USB 或降压到 5V/3.3V），本工程只管 3.3V 之后的逻辑。

屏幕：0.96 寸 SSD1306 或 1.3 寸 SH1106（JMD1.3D）都行，I2C 128×64，地址 0x3C。
驱动在 `src/config.h` 里一行切换：

```c
#define OLED_SWITCH_SH1106 1   // 1=SH1106(1.3寸)，0=SSD1306(0.96寸)
```

如果画面整体向右偏 2 像素、右边缺一条，就是驱动选错了，改这个宏重编。

## 按键

| 场景 | 轻按 | 按住 3 秒 | 按住 20 秒 |
| --- | --- | --- | --- |
| 已连接（看数据） | 切下一屏 | 无动作 | 弹出"重置连接？" |
| 设备列表 | 选下一个设备（到底回卷） | 确认选中并保存 | 无动作 |
| 重置对话框 | 在 CANCEL / OK 之间切换 | 执行当前选中项 | 无动作 |

- 20 秒长按只负责"叫出确认框"，框里默认停在 **CANCEL**，要切到 **OK** 再按 3 秒才会真的清掉连接。误按不丢配置。
- 按住时屏幕底部有进度条（3 秒 / 20 秒两种目标），松手回零。
- 首次上电（NVS 里没存设备）会自动扫描 12 秒，列出附近所有极空设备（按信号强弱排序），
  每行显示 **MAC 地址** 和 **dBm**。极空的广播经常不带名字（名字给的是空），所以不用名字标识。
  轻按选中、按住 3 秒确认，之后每次通电都直连这台。

## 屏幕（全中文）

| 页 | 表头 | 内容 |
| --- | --- | --- |
| 总览 | `已连接 -62` … `实时` | 总压、电流、电量、功率 |
| 单体 | `单体 1-6` … `均3.312V` | 每页 6 节，串数多就多几页（16 串 = 3 页） |
| 温度 | `温度与开关` | T1/T2、MOS 温度、均衡电流、压差、充电/放电 MOS 开关 |
| 信息 | `设备` … 型号 | 硬件/软件版本、运行时长、串数、循环次数 |
| 诊断 | `诊断` | 扫到几台蓝牙、其中几台极空、收到多少广播包、帧数与坏帧数 |

诊断页专门用来查“搜不到”：不依赖连接成功，扫到什么就显示什么。

**扫描实现上的两个坑（都已修）**：

- NimBLE-Arduino 2.x 的 `start()` 是**非阻塞**的，返回后要自己 `stop()`。按 1.x 的“阻塞到结束”写法用，会 start 完立刻 stop，一个包都收不到（串口显示 0 个广播包）。
- 极空的厂家数据里 `4A4B`（JK）**不一定在最前面**，前面还有公司 ID 和型号字节。只在 `md[0]/md[1]` 判断会把它判成“其它设备”，表现为“明明扫到了却列不出来”。

超过 4 秒没收到数据，状态栏的「实时」变「延时」，数值保留最后一帧，方便区分"断线"和"真没电"。

中文是点阵字模，不是字体文件也不是图片：`src/cnfont.h` / `cnfont.cpp` 由脚本生成，
只打包界面里实际用到的字（现在 107 个汉字，约 3.1KB）。

**改了界面文字必须重新生成字模**，否则新字显示不出来：

```powershell
python tools\gen_cnfont.py     # 扫 src/ui.cpp、src/main.cpp 里的汉字，重新出点阵
```

字高 15px，一行最多 8 个汉字；数值用 U8g2 的 6x13 / 7x13B ASCII 字库，两者按基线对齐。

## 烧录

```powershell
cd C:\仓库\原桌面\obj\git\ESP8266_ESP01S\jkbms_oled_monitor
pio run                 # 编译
pio run -t upload       # 烧录（自动找 COM 口；多口时加 --upload-port COMx）
pio device monitor      # 串口日志 115200
```

生成的固件在 `C:\pio_build\jkbms_oled\esp32c3\`（本机 build_dir 在仓库外，原因见文末）。

`firmware\` 里放了一份编好并上机烧过的 v0.4.0：

| 文件 | 用途 | 烧录地址 |
| --- | --- | --- |
| `jkbms_oled_monitor_v0.4.0_factory.bin` | 含 bootloader + 分区表 + app 的整片镜像，推荐用它 | `0x0` |
| `jkbms_oled_monitor_v0.4.0.bin` | 只有 app，配已有的 bootloader/分区表 | `0x10000` |

接线图、使用流程、常见问题在 **`docs\接线与使用说明.md`**（图：`docs\接线图.png`）。

SuperMini 刷法（按住 BOOT 再插 USB 进下载模式）：

```powershell
pio run -e esp32c3 -t upload --upload-port COM5   # 一条命令搞定编译+烧录
# 或者不装 PlatformIO，用 esptool：
python -m esptool --chip esp32c3 -p COM5 -b 460800 write_flash 0x0 firmware\jkbms_oled_monitor_v0.4.0_factory.bin
```

首次编译会下载 RISC-V 工具链（673MB）和 RISC-V gdb（45MB），之后是增量编译。

## 协议要点（极空 JK02 BLE）

- 服务 `0000ffe0-…`，特征 `0000ffe1-…`（读/写/通知都在这一条上）。
- 连上后写 20 字节请求帧：`AA 55 90 EB <cmd> 00 ×13 <sum>`，`cmd=0x96` 要实时数据（同时当心跳，每秒一次），
  `cmd=0x97` 要设备信息（连上时 + 每分钟一次）。
- 保护板通过通知回 300 字节定长帧：`55 AA EB 90 <type> …`，第 299 字节是前 299 字节的累加和（取低 8 位）。
  `type=0x01` 设置帧、`0x02` 实时数据（24 单体槽位）、`0x03` 设备信息（若第 6 字节起是 ASCII）或 32 串实时帧。
- 24 槽布局下关键偏移（`src/jkbms.cpp` 的 `makeLayout()`）：

| 字段 | 偏移 | 单位 |
| --- | --- | --- |
| 单体电压 ×24 | 6 | mV，u16 |
| 单体平均 / 压差 | 58 / 60 | mV |
| 最高 / 最低单体号 | 62 / 63 | u8 |
| 总压 | 118 | 0.001V，u16 |
| 电流 | 126 | mA，i32，正充负放 |
| T1 / T2 / MOS | 130 / 132 / 134 | 0.1℃ |
| 告警位 | 136 | u16 |
| 均衡电流 | 138 | 0.001A |
| SOC | 141 | u8，% |
| 剩余 / 额定容量 | 142 / 146 | mAh，u32 |
| 循环次数 / 循环容量 | 150 / 154 | 次 / mAh |
| 充电 / 放电 MOS | 166 / 167 | u8 |

32 串机型整体后移 16 字节，代码里已按 `type=0x03` 自动切换。

**总压用单体求和算**（帧里的总压只做串口核对），因为不同固件这一格是 0.001V 还是 0.01V 不一致，求和永远对。

## 调试

串口 115200 每秒打印解析结果，前 3 帧和之后每 20 帧打印完整 300 字节 hex：

```
[JK] ---- frame #1 type=0x02 ----
55 AA EB 90 02 ...
[JK] 16soc=78% U=48.62V(raw 48.60) I=+12.30A cells=16 d=8mV T=25.0/24.9/28.1
```

如果串口报 `soc` 超出 0..100 或数值明显离谱，说明你这块板子的固件字段位置和上表不同：
把打印出来的 hex 发我，或自己按 `0x55AAEB90` 之后的字节数一下，改 `makeLayout()` 里的数字即可。

`src/config.h` 里 `DUMP_FRAMES` 置 0 可关掉原始帧打印。

## 不做的事

- 不控制 MOS、不写任何设置、不输密码（纯只读，不会把电池锁死）
- 不做 WiFi / Web / MQTT / OTA / 记录文件

## 编译状态与本机环境备注

2026-12-12：两个目标都编过，C3 固件已烧进真机（COM49）。

| 环境 | 板子 | 结果 | RAM | Flash |
| --- | --- | --- | --- | --- |
| `esp32c3` | ESP32-C3 SuperMini（真机目标） | SUCCESS，`firmware.bin` 588KB，合并镜像 652KB | 8.1%（26.6KB/320KB） | 45.9%（602KB/1.25MB） |
| `esp32check` | ESP32 Dev Module（仅排版自检） | SUCCESS | 11.8%（38.6KB/320KB） | 43.4%（569KB/1.25MB） |

`esp32check` 只是排版自检用的目标板，**不要**把它的 bin 刷进 C3。

**v0.5.0 起改用 ESP32 core 自带的 Bluedroid，不再用 NimBLE-Arduino。**

原因是实测出来的硬结论：这套平台（pioarduino 55.03.39 / arduino core 3.3.9 / IDF 5.5）上的
NimBLE-Arduino 2.3.x 在这块 C3 上**能扫不能连**——`connect()` 一律在 13~14ms 内返回 `status=13`，
即使刚开机、从没扫描过也一样；把协议栈 `deinit/init` 重建、换地址类型、关 MTU 交换全试过都无效。
用同样的板子写一个只用 Bluedroid 的最小程序做对照，连接请求能正常发到空中（目标不在范围时
老实等 30 秒超时）。所以问题在 NimBLE 这条链，不在硬件、不在业务代码。

切换后的代价与注意点：

- Bluedroid 的 `BLEClient::connect()` 会**阻塞到链路超时（约 30 秒）**，传进去的 `timeoutMS`
  在这版 core 里不生效。所以连接放在独立任务里跑（`JkBms::connectStart/connectPoll`），
  主循环只轮询结果，屏幕和按键不会卡住。
- **一次连接只试一种地址类型**。实测超时失败后紧接着再连另一种类型会永久挂死（再也收不到 GAP 事件）。
  换类型重试交给主循环下一轮退避后再做。
- `BLEDevice::createClient()` 每次都会 new 一个对象、且没有 `deleteClient()`，所以 client 只创建一次、反复复用。

历史上踩过的 NimBLE 版本坑（留档，换回 NimBLE 时有用）：1.4.x 只适配 arduino-esp32 2.x（IDF4），
在这套 core 3.3.9 上上电即 `Guru Meditation / Instruction access fault`；2.3.x 能跑但连接不可用，见上。

C3 目标编译命令：

```powershell
cd C:\仓库\原桌面\obj\git\ESP8266_ESP01S\jkbms_oled_monitor
pio run -e esp32c3          # build_dir 由 platformio_local.ini 指到 C:\pio_build\jkbms_oled
```

产物在 `C:\pio_build\jkbms_oled\esp32c3\`（构建目录故意放在中文路径外）：
`firmware.factory.bin` 可以直接按 0x0 整片刷，`firmware.bin` 是带分区表的常规用法（0x10000）。
编好的版本会另存一份到 `firmware\`。

用 NimBLE 1.4.3 编时日志里会有上千条 `CONFIG_BT_NIMBLE_*` 重复定义告警（和上面那次崩溃同源）；
换到 2.3.x 后这类告警消失，剩下的都是库内部的无害提示。

三个环境坑（和代码无关，都是本机 PlatformIO 安装问题）：

1. **路径含中文会导致链接失败**。本仓库路径里有「仓库/原桌面」，GNU ld 建不出 `firmware.map`，
   报 `cannot open map file ... No such file or directory`。用上面的 `PLATFORMIO_BUILD_DIR` 指到纯英文目录即可，
   源码和配置不用动。
2. 本机 PlatformIO 的 `framework-arduinoespressif32-libs` 是用第三方 lib-builder 装的（版本号 5.5.4+sha…），
   平台期望官方 3.3.9 的包，于是每次都会去 GitHub 重下。我把该包 `.piopm` 里的 `spec.uri` 改成了平台期望的地址
   （原文件备份在 `.piopm.bak`），pio 就不再重下、直接用现成的库。
3. **C3 目标原先卡在“下载依赖”，不是编译**。这个平台（pioarduino 55.03.39）每个 env 都要校验并重下
   RISC-V 工具链（673MB）和 `tool-riscv32-esp-elf-gdb`（45MB），两者都在 GitHub 上，本机直连被拒，
   pio 就无声地停在下载阶段（`verbose` 也只打出两行表头）。解法三步，都是本机一次性设置：
   - 工具链手动下好放在 `C:\pio_build\tc-riscv32`，把
     `%USERPROFILE%\.platformio\platforms\espressif32\platform.json` 里 `toolchain-riscv32-esp` 的
     `version`（原值是 pioarduino registry 的 zip 地址）改成 `symlink://C:/pio_build/tc-riscv32`。
     该文件的原始备份是 `platform.json.bak`，删掉改动即可还原成“联网自动下载”。
   - 下好的 gdb 包（sha256 `f9e56a0d…575d3f`）放成
     `%USERPROFILE%\.platformio\dist\riscv32-esp-elf-gdb-17.1_20260402-x86_64-w64-mingw32.zip`，pio 会命中本地缓存不再联网。
   - 手装工具链的 `package.json` 里 `name` 必须是 `toolchain-riscv32-esp`（官方包内写的是 `riscv32-esp-elf`），
     否则 pio 建 `LoadPioPlatform` 时抛 `KeyError: 'riscv32-esp-elf'`。

   换台能正常上 GitHub 的机器，这三步都不用做，`pio run -e esp32c3` 直接就能编。

