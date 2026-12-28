# 5v5APD Power Board (powerhub) — Dedicated Power & Control Board for the ZTE F50

English | [中文](README.md)

A 5 V USB-C power distribution and control board for the **ZTE F50 (ZTE F50 5G portable Wi-Fi / CPE)**:
a 5 V USB-C charger feeds J1 and a CH224A requests a fixed 5 V; J3 supplies the F50 over Type-C (on by default, advertises 3 A);
an onboard Raspberry Pi 5 fan header cools the F50, an NTC header attaches to the F50's copper plate to measure its temperature,
and an INA219 monitors total board current/power. Two extra outputs (USB-A, PH2.0) are available,
and an ESP32-S3 provides a Wi-Fi control web page, history charts and HTTP OTA firmware updates.

The ESP32-S3 connects to the Wi-Fi hotspot broadcast by the F50 itself, so J3 must stay powered: the firmware keeps the F50
output on at boot and holds the control pin across an OTA restart; only board-level overcurrent protection (4.5 A for 1.5 s)
turns the F50 off. The firmware tries the F50 hotspot first (static IP); if it cannot connect within about 20 s it
automatically falls back to a secondary Wi-Fi network configured in `wifi_config.h` (e.g. a phone hotspot, DHCP) and
keeps scanning for the F50 hotspot, switching back as soon as it reappears.

![PCB preview](hardware/preview-pcb.webp)

![Schematic preview](hardware/preview-schematic.webp)

## Hardware

| Item | Description |
| --- | --- |
| MCU | ESP32-S3-WROOM-1-N4R2 (4 MB Flash + 2 MB PSRAM, 2.4 GHz Wi-Fi only) |
| Input | J1 USB-C, CH224A level mode requests a fixed 5 V; F1 6 A fuse + AO4407A switch + TL431 overvoltage protection (~5.74 V) |
| Current sensing | INA219AIDR + RS1 10 mΩ shunt, measures total current of all 4 loads and the 5V_BUS voltage; firmware OCP turns the F50 off at 4.5 A for 1.5 s |
| J3 | ZTE F50 Type-C supply: IO8 (EN2) drives an AO4407A via an AO3400A, on by default; PTC 3 A; CC1/CC2 10 kΩ pull-up to VOUT_C (advertises 3 A); CH224A PG → IO6 |
| J4 | Raspberry Pi 5 fan header (SH1.0-4P): IO9 (EN3) controls SY6280AAC power; IO11 outputs 25 kHz PWM through an SN74AHCT1G126; IO12 tach input (PCNT) |
| J2 | USB-A output: IO7 (EN1) controls SY6280AAC (~1 A), D+/D- shorted as DCP, off by default |
| CN1 | PH2.0 5 V output: IO10 (EN4) controls SY6280AAC (~1.9 A), off by default |
| J6 | NTC temperature header (external 10 kΩ B3950 probe): 3V3 – R29 10 kΩ – NTC – R30 1 kΩ – IO1 (ADC1_CH0) |
| Debug | H1 serial header (UART0, 3.3 V TTL); SW1 reset (EN), SW2 download mode (BOOT) |

Schematic, PCB and fabrication files live in [`hardware/`](hardware/):

| File | Contents |
| --- | --- |
| `5v5apd-powerhub.epro2` | EasyEDA Pro project archive (schematic + PCB + panel); open it in EasyEDA Pro via Import → EasyEDA Pro Project |
| `schematic.svg` / `schematic.pdf` | Schematic (vector / print version) |
| `pcb.pdf` | PCB layer PDF |
| `gerber.zip` | Gerber + drill files (for fabrication) |
| `preview-pcb.webp` / `preview-schematic.webp` | Preview images |

## Mechanical

Enclosure and full-assembly 3D models live in [`mechanical/`](mechanical/), all as **STEP AP214** (millimetres, with colours); import directly into SolidWorks / Fusion 360 / FreeCAD:

| File | Contents |
| --- | --- |
| `F50装配体.step` | Full assembly: bottom cover + top cover (slotted rounded variant) + mainboard bracket + fan + PCB (96 components), each in its assembled position |
| `3D_PCB1.step` | Board-level 3D on its own; same revision as the one inside the assembly |
| `F50底盖ourwork.step` | Thickened bottom cover: houses the PCB and a 30×30×7.5 fan, with four connector windows, side-wall vent slots, flexible fan locating posts and an intake sealing frame |
| `F50上盖斜槽圆角ourwork.step` | Top cover (slotted rounded variant) |
| `F50主板固定ourwork.step` | F50 mainboard bracket |
| `风扇LD3007MS.step` | Fan (SHCHV LD3007MS, 30×30×7.5 mm, DC5V 0.20 A), modelled from the vendor drawing |

Notes:

- Two magnetic top-cover variants exist in the assembly but are suppressed in this configuration, so they are not included in the STEP.
- The fan's outline, thickness and mounting holes follow the vendor drawing exactly; features the drawing does not dimension (airway diameter, hub, blade shape, corner radii) are estimated from product photos.
- Native SolidWorks sources (`.SLDPRT` / `.SLDASM`) and older revisions are not tracked in this repository.

## Firmware

ESP-IDF v5.5.7 project (FreeRTOS). Main modules:

| File | Purpose |
| --- | --- |
| `main/wifi_ota.c` | Dual-network Wi-Fi: connects to the primary network first (static IP), falls back to the secondary network (DHCP) when unavailable and periodically scans for the primary; HTTP server (port 8080) and `POST /update` OTA (pulls firmware from a PC and writes it to the inactive partition) |
| `main/fan.c` | Fan driver: power (IO9) and PWM (IO11, 25 kHz) + tach (IO12 PCNT) |
| `main/fan_ctrl.c` | Automatic fan control from the NTC probe: >42 °C → 50%, >50 °C → full speed; <45 °C → back to 50%, <40 °C → off; probe fault → full speed |
| `main/f50.c` | F50 Type-C output switch (IO8, on by default) + PD handshake status (IO6); holds the pin across an OTA restart so the F50 stays powered |
| `main/power_mon.c` | INA219 sampling (I2C IO4/IO5); once every 5 s normally, every 250 ms with smoothing while a page is open; overcurrent protection |
| `main/ch224.c` | CH224A read-only I2C probe (this board uses level mode for a fixed 5 V, I2C is unused, no ACK is expected) |
| `main/ntc.c` | NTC temperature conversion (B equation; reading is invalid when the probe is unplugged); drives the automatic fan control |
| `main/sysinfo.c` | `/status`: firmware version, uptime, RSSI, reset reason, memory, chip temperature, etc. |
| `main/history.c` | History ring buffers: one sample every 60 s for 24 h normally, one every 5 s for 1 h while a page is open (RAM only, cleared on reboot) |
| `main/viewers.c` | Page access gate: at most 2 viewer pages at a time; a 3rd page evicts the oldest one |
| `main/fan.html` | Control web page (embedded in the firmware): power readouts, PD status, F50 switch, automatic fan status, system info, history charts |
| `main/main.c` | Initialization + the RTOS lesson 1 producer/consumer example tasks |

### HTTP interface

| Path | Description |
| --- | --- |
| `GET /` | Control web page |
| `GET /fan` | Fan status (automatic NTC control, read-only) |
| `GET /f50`, `POST /f50?on=0/1` | F50 output status / switch |
| `GET /status` | System status JSON |
| `GET /history?span=300..86400[&since=T]` | History samples |
| `POST /update` | Request body is the firmware URL; triggers an OTA update |

Page polling requests carry an `X-Viewer: 1` header; an evicted page receives `503 {"err":"evicted","max":2}` and stops polling — reload the page to rejoin.

## Building

Requires ESP-IDF v5.5.7.

```bash
# 1. Configure Wi-Fi (wifi_config.h is not tracked by git)
cp main/wifi_config.example.h main/wifi_config.h
# Edit main/wifi_config.h and fill in the primary Wi-Fi (static IP) and fallback Wi-Fi (DHCP) SSIDs / passwords

# 2. Build
idf.py set-target esp32s3
idf.py build
```

### Flashing

The board has no native USB; the first flash goes through the H1 serial header (UART0, 3.3 V USB-TTL):

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

If the USB-TTL bridge is unstable when sending large blocks, use `tools/chunk_flash.py` (an esptool wrapper that writes in 1 KB chunks).

### OTA updates

Once the board is online (`http://<board-ip>:8080/`), run on your PC:

```bash
python3 tools/ota_push.py <board-ip>
```

The script starts a temporary HTTP server on port 8000 serving `build/powerhub.bin`, then sends an update request to `/update`;
the board verifies the firmware (SHA-256 comparison), downloads it into the inactive partition and reboots. A mismatch or download failure returns `NOCHANGE` / `FAIL` with details.

Note: `/fan`, `/f50` and `/update` require no authentication — LAN use only.

## Repository layout

```
├── main/            Firmware sources (ESP-IDF, with embedded fan.html control page)
├── hardware/        Schematic, PCB, Gerber, EasyEDA Pro project export
├── mechanical/      Enclosure and full-assembly 3D models (STEP AP214)
├── docs/            上电前检查.html (pre-power-on checklist wizard for hand-soldered boards, open offline; Chinese UI)
├── tools/           ota_push.py (push OTA), chunk_flash.py (chunked serial flash)
├── partitions.csv   Partition table (dual OTA slots + rollback)
└── sdkconfig.defaults
```

## License

This project (firmware sources, hardware design files and documentation) is released under the [PolyForm Noncommercial License 1.0.0](LICENSE):

- **Free for noncommercial use**: personal study, research, hobby projects, and use by nonprofit organizations, educational institutions, government institutions, etc. — you may use, modify and distribute it (keep the license notice).
- **Commercial use prohibited**: you may not use this project or a modified version for sales, paid products or any for-profit purpose. For commercial licensing, contact the author.
