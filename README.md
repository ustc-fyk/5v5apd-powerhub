# 5v5APD 电源板（powerhub）— 中兴 F50 专用电源 / 控制板

中文 | [English](README_EN.md)

给**中兴 F50（ZTE F50 5G 随身 Wi-Fi / CPE）**做的 5 V USB-C 电源分配与控制板：
一个 5 V USB-C 充电头从 J1 输入，CH224A 固定要 5 V；J3 以 Type-C 给 F50 供电（默认开启，对外声明 3 A），
板载树莓派 5 风扇接口给 F50 散热、NTC 测温口贴 F50 铜板测温度、INA219 监测整板总电流/功率，
另有两路扩展输出（USB-A、PH2.0），并带 ESP32-S3 Wi-Fi 控制网页、历史曲线和 HTTP OTA 升级。

ESP32-S3 连的是 F50 自己发出的 Wi-Fi 热点，所以 J3 必须保持供电：固件里 F50 上电默认开启，
OTA 重启前会锁住控制引脚不让 F50 掉电；只有整板过流保护（4.5 A 持续 1.5 s）时才会关断 F50。
固件优先连 F50 的热点（固定 IP），约 20 秒连不上会自动切到 `wifi_config.h` 里配置的备用 Wi-Fi（手机热点，DHCP 自动获取 IP），
并在备用网络上持续扫描 F50 热点，回来后自动切回。

![PCB 预览](hardware/preview-pcb.webp)

![原理图预览](hardware/preview-schematic.webp)

## 硬件

| 项 | 说明 |
| --- | --- |
| 主控 | ESP32-S3-WROOM-1-N4R2（4 MB Flash + 2 MB PSRAM，仅 2.4 GHz Wi-Fi） |
| 输入 | J1 USB-C，CH224A 电平模式固定请求 5 V；F1 6 A 保险丝 + AO4407A 开关 + TL431 过压保护（约 5.74 V） |
| 电流采样 | INA219AIDR + RS1 10 mΩ 分流电阻，测 4 路负载总电流与 5V_BUS 电压；固件过流保护 4.5 A 持续 1.5 s 关断 F50 |
| J3 | ZTE F50 Type-C 供电：IO8（EN2）经 AO3400A 驱动 AO4407A，默认开启；PTC 3 A；CC1/CC2 10 kΩ 上拉到 VOUT_C（声明 3 A）；CH224A PG → IO6 |
| J4 | 树莓派 5 风扇接口（SH1.0-4P）：IO9（EN3）控制 SY6280AAC 供电；IO11 经 SN74AHCT1G126 输出 25 kHz PWM；IO12 测速（PCNT） |
| J2 | USB-A 输出：IO7（EN1）控制 SY6280AAC（约 1 A），D+/D- 短接为 DCP，硬件默认关闭 |
| CN1 | PH2.0 5 V 输出：IO10（EN4）控制 SY6280AAC（约 1.9 A），硬件默认关闭 |
| J6 | NTC 测温接口（外接 10 kΩ B3950 探头）：3V3 – R29 10 kΩ – NTC – R30 1 kΩ – IO1（ADC1_CH0） |
| 调试 | H1 串口（UART0，3.3 V TTL）；SW1 复位（EN）、SW2 下载模式（BOOT） |

原理图、PCB 与制板文件在 [`hardware/`](hardware/)：

| 文件 | 内容 |
| --- | --- |
| `5v5apd-powerhub.epro2` | 嘉立创EDA专业版工程归档（原理图 + PCB + 面板），用嘉立创EDA专业版「导入 → 嘉立创EDA专业版工程」打开 |
| `schematic.svg` / `schematic.pdf` | 原理图（矢量 / 打印版） |
| `pcb.pdf` | PCB 分层 PDF |
| `gerber.zip` | Gerber + 钻孔文件（制板用） |
| `preview-pcb.webp` / `preview-schematic.webp` | 预览图 |

## 结构件

外壳与整机装配的 3D 模型在 [`mechanical/`](mechanical/)，全部为 **STEP AP214**（单位 mm，带颜色），可直接导入 SolidWorks / Fusion 360 / FreeCAD 等：

| 文件 | 内容 |
| --- | --- |
| `F50装配体.step` | 整机装配：底盖 + 上盖（斜槽圆角款）+ 主板固定 + 风扇 + PCB（96 个器件），各件保持装配位置 |
| `3D_PCB1.step` | 单独的板级 3D，与整机中所用为同一版本 |
| `F50底盖ourwork.step` | 加厚底盖：容纳 PCB 与 30×30×7.5 风扇，含四路对外开窗、侧壁通风槽、风扇弹性定位柱、进风密封框 |
| `F50上盖斜槽圆角ourwork.step` | 上盖（斜槽圆角款） |
| `F50主板固定ourwork.step` | F50 主板固定板 |
| `风扇LD3007MS.step` | 风扇（SHCHV LD3007MS，30×30×7.5 mm，DC5V 0.20 A），按厂家图纸建模 |

说明：

- 装配体中另有两个磁吸上盖变体，在该配置下被抑制，未包含在 STEP 中。
- 风扇模型的外形、厚度与安装孔严格按厂家图纸；图纸未标注的部分（风道直径、轮毂、叶形、角部圆角）按照片估算。
- 原生 SolidWorks 源文件（`.SLDPRT` / `.SLDASM`）与历史版本未纳入仓库。

## 固件

ESP-IDF v5.5.7 工程（FreeRTOS）。主要模块：

| 文件 | 功能 |
| --- | --- |
| `main/wifi_ota.c` | Wi-Fi 双网络：优先连主 Wi-Fi（固定 IP），连不上自动切备用 Wi-Fi（DHCP）并定时扫回主 Wi-Fi；HTTP 服务（端口 8080）与 `POST /update` OTA（从电脑拉取固件写入备用分区） |
| `main/fan.c` | 风扇驱动：供电（IO9）与 PWM（IO11，25 kHz）+ 测速（IO12 PCNT） |
| `main/fan_ctrl.c` | 风扇自动温控（NTC 探头）：>36 ℃ 开 50%，>45 ℃ 全速；<40 ℃ 降回 50%，<30 ℃ 关闭；探头异常全速保护 |
| `main/f50.c` | F50 Type-C 输出开关（IO8，上电默认开）+ PD 握手状态（IO6）；OTA 重启前锁定引脚保持 F50 不断电 |
| `main/power_mon.c` | INA219 采样（I2C IO4/IO5）；平时 5 s 一次，有人看网页时 250 ms 一次并平滑；过流保护 |
| `main/ch224.c` | CH224A I2C 只读探测（本板为电平模式固定 5 V，I2C 未启用，预期无应答） |
| `main/ntc.c` | NTC 温度换算（B 方程，探头未接时读出无效），驱动风扇自动温控 |
| `main/sysinfo.c` | `/status`：固件版本、运行时间、RSSI、复位原因、内存、片内温度等 |
| `main/history.c` | 历史曲线环形缓冲：平时 60 s 一条存 24 h，网页打开时 5 s 一条另存 1 h（仅 RAM，重启清空） |
| `main/viewers.c` | 页面访问限制：最多同时 2 个页面，第 3 个打开时挤掉最早打开的页面 |
| `main/fan.html` | 控制网页（内嵌进固件）：电源读数、PD 状态、F50 开关、风扇自动温控状态、系统信息、历史曲线 |
| `main/main.c` | 初始化 + RTOS 第 1 课的生产者/消费者示例任务 |

### HTTP 接口

| 路径 | 说明 |
| --- | --- |
| `GET /` | 控制网页 |
| `GET /fan` | 风扇状态（NTC 自动温控，只读） |
| `GET /f50`、`POST /f50?on=0/1` | F50 输出状态 / 开关 |
| `GET /status` | 系统状态 JSON |
| `GET /history?span=300..86400[&since=T]` | 历史采样点 |
| `POST /update` | 请求体为固件 URL，触发 OTA 升级 |

页面轮询请求会带 `X-Viewer: 1` 头；被挤掉的页面会收到 `503 {"err":"evicted","max":2}` 并暂停轮询，刷新页面即可重新接入。

## 构建

需要 ESP-IDF v5.5.7。

```bash
# 1. 配置 Wi-Fi（wifi_config.h 不入库）
cp main/wifi_config.example.h main/wifi_config.h
# 编辑 main/wifi_config.h，填入主 Wi-Fi（固定 IP）和备用 Wi-Fi（DHCP）的 SSID / 密码

# 2. 构建
idf.py set-target esp32s3
idf.py build
```

### 烧录

板子没有原生 USB，首次烧录走 H1 串口（UART0，3.3 V USB-TTL）：

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

如遇 USB-TTL 桥发送大块数据不稳定，可用 `tools/chunk_flash.py`（1 KB 分块写入的 esptool 包装）。

### OTA 升级

板子上线后（`http://<板子IP>:8080/`），在电脑上运行：

```bash
python3 tools/ota_push.py <板子IP>
```

脚本会在电脑上临时起一个 8000 端口的 HTTP 服务提供 `build/powerhub.bin`，然后向板子的 `/update` 发送更新请求；
板子校验固件（SHA-256 比对）、下载写入备用分区并重启。固件不匹配或下载失败会返回 `NOCHANGE` / `FAIL` 说明。

注意：`/fan`、`/f50`、`/update` 均无鉴权，只适合在局域网内使用。

## 目录结构

```
├── main/            固件源码（ESP-IDF，含内嵌的 fan.html 控制页）
├── hardware/        原理图、PCB、Gerber、嘉立创EDA工程导出
├── mechanical/      外壳与整机装配 3D 模型（STEP AP214）
├── docs/            上电前检查.html（手工焊接后的上电前检查向导，离线打开）
├── tools/           ota_push.py（推送 OTA）、chunk_flash.py（串口分块烧录）
├── partitions.csv   分区表（双 OTA 分区 + 回滚）
└── sdkconfig.defaults
```

## 许可

本项目（固件源码、硬件设计文件与文档）采用 [PolyForm Noncommercial License 1.0.0](LICENSE)：

- **非商业用途免费**：个人学习、研究实验、业余项目，以及非营利组织、教育机构、政府机构等使用，可自由使用、修改、分发（需保留许可声明）。
- **禁止商业用途**：不得将本项目或其修改版用于销售、收费产品或任何以营利为目的的场合；商业授权请联系作者。
