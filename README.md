# Low-Budget DIY MQTT Home Alarm System with Zephyr RTOS for M5StickC Plus and Telegram Alerts

**Hardware**: M5StickC Plus (ESP32-PICO-D4) with PIR Hat (AS312)  
**Zephyr Version**: 4.2.99 (v4.2.0-1758-g6639d78355f3)  
**Status**: ⚠️ **HOBBYIST PROOF-OF-CONCEPT**  
**License**: MIT License  


---

## M5StickC Plus Photos

| | | |
|:---:|:---:|:---:|
| ![Screenshot 1](M5fotos/seite.png) | ![Screenshot 2](M5fotos/mute.png) | ![Screenshot 3](M5fotos/init.png) |
| ![Screenshot 4](M5fotos/start.png) | ![Screenshot 5](M5fotos/active.png) | ![Screenshot 6](M5fotos/alarm.png) |

---

## ⚠️ Disclaimer: Proof-of-Concept Project

**This is a hobbyist proof-of-concept project, NOT production-grade security hardware.**

For production deployment, the following security and operational improvements are **essential**:

### Security Requirements

1. **WiFi Credentials Encryption**
   - **Current**: WiFi password stored obfuscated in NVS (basic measure only)
   - **Required**: Encrypt WiFi credentials on device using hardware security features (ESP32 flash encryption, secure boot)

2. **MQTT Secure Communication**
   - **Current**: Public MQTT broker (`broker.hivemq.com`) with no encryption (unencrypted TCP port 1883)
   - **Required**:
     - Private MQTT broker with authentication (username/password)
     - MQTT over TLS (port 8883) for encrypted communication
     - Client certificates for mutual TLS authentication

3. **Cloud Service Continuity**
   - **Current**: Railway.app free tier (limited hours/month)
   - **Required**: Paid plan for 24/7 operation
     - Railway.app Hobby Plan (~$5/month) or similar service
     - Actual usage typically < $0.5/month for this project measured


### Current PoC Limitations

⚠️ **Public MQTT Channel**: All messages visible to anyone monitoring `broker.hivemq.com`

⚠️ **No Authentication**: Anyone can publish to device topics if they know the client ID

⚠️ **Service Interruptions**: Railway.app free tier limits may cause Telegram bot downtime

**Use this project for learning, experimentation, and non-critical applications only.**

---

## Table of Contents

1. [Overview](#overview)
2. [System Architecture](#system-architecture)
3. [State Machine](#state-machine)
4. [Key Features](#key-features)
5. [Hardware Components](#hardware-components)
6. [Configuration via Kconfig](#configuration-via-kconfig)
7. [MQTT Reliability](#mqtt-reliability)
8. [NTP Time Synchronization with DST](#ntp-time-synchronization-with-dst)
9. [Building and Flashing](#building-and-flashing)
10. [Usage](#usage)
11. [Cloud Integration & Telegram Bot](#cloud-integration--telegram-bot)
12. [Possible Improvements](#possible-improvements)
13. [Troubleshooting](#troubleshooting)

---

## Overview

This project implements an intelligent motion detection alarm system with MQTT connectivity, running on the M5StickC Plus with Zephyr RTOS. The device operates in a finite state machine with automatic time-based transitions, WiFi auto-reconnection, MQTT QoS 1 reliable delivery, and POSIX timezone support for automatic DST handling.

### Key Highlights

- **6-State FSM**: MUTE, PASSIVE, INIT, COUNTDOWN, ACTIVE, ALARM
- **Dual Motion Detection**: PIR sensor + IMU tamper detection (>1.0g)
- **Reliable MQTT**: QoS 1 with PUBACK verification, message queue, exponential backoff retries
- **Automatic DST**: POSIX timezone strings (Berlin time: CET/CEST)
- **Configurable**: Full Kconfig integration - no hardcoded values
- **Production-Ready**: Structured logging, error handling, thread-safe state machine

---

## System Architecture

The complete system flow from hardware to user notifications:

![System Architecture](system_architecture.jpg)

### Data Flow

1. **M5StickC Plus** detects motion/tamper → Publishes to MQTT (QoS 1)
2. **HiveMQ Broker** receives message → Forwards to subscribers
3. **Railway.app Backend** subscribes to MQTT topics → Parses messages
4. **Telegram Bot** sends instant notifications to user mobile devices

### Components

- **M5StickC Plus**: ESP32-PICO-D4 with sensors (MPU6050, PIR, RTC)
- **WiFi**: Auto-connect, NVS credential storage, auto-reconnect
- **MQTT Broker**: HiveMQ public broker (broker.hivemq.com:1883)
- **NTP Server**: pool.ntp.org for time synchronization
- **Cloud Backend**: Python service on Railway.app
- **Telegram Bot**: User notifications

---

## State Machine

The complete finite state machine with all transitions:

![State Machine Flow](state_machine_flow.jpg)

### States

| State | Description | WiFi | MQTT | PIR | IMU |
|-------|-------------|------|------|-----|-----|
| **MUTE** | System deactivated | OFF | OFF | OFF | OFF |
| **PASSIVE** | Outside working hours | OFF | OFF | OFF | OFF |
| **INIT** | WiFi/MQTT connection setup | Connecting | Connecting | OFF | OFF |
| **COUNTDOWN** | 20-second arming countdown | ON | ON | OFF | OFF |
| **ACTIVE** | Armed and monitoring | ON | ON | ON | ON |
| **ALARM** | Motion/tamper triggered | ON | ON | OFF | OFF |

### State Transitions

**Automatic Transitions:**
- PASSIVE → INIT: Work hours start (9 AM) OR holiday flag set
- INIT → COUNTDOWN: WiFi + MQTT connected
- COUNTDOWN → ACTIVE: 20-second timeout completes
- ACTIVE → PASSIVE: Work hours end (3 PM) AND no holiday flag
- ACTIVE → ALARM: PIR motion OR IMU movement (>1.0g)
- ALARM → COUNTDOWN: 20-second countdown to re-arm

**Button-Triggered Transitions:**
- MUTE → PASSIVE: Button press (one-way)
- ACTIVE → MUTE: Button press (deactivate)
- ALARM → MUTE: Button press (reset)

**Connection Loss Recovery:**
- COUNTDOWN/ACTIVE/ALARM → INIT: WiFi or MQTT connection lost

### Holiday Mode

Double-press button in PASSIVE state sets holiday flag:
- Allows PASSIVE → INIT transition **outside work hours**
- Prevents ACTIVE → PASSIVE transition when work hours end
- Enables 24/7 monitoring on-demand

---

## Key Features

### Core Functionality

- ✅ **6-State FSM**: Clean state machine with mutex-protected transitions
- ✅ **Dual Motion Detection**: PIR sensor + IMU tamper detection
- ✅ **Reliable MQTT**: QoS 1 with PUBACK verification and retry logic
- ✅ **Message Queue**: 8-slot queue with exponential backoff (5s → 10s → 20s)
- ✅ **MQTT Last Will**: Automatic "device offline" notification on shutdown/connectivity loss
- ✅ **Automatic DST**: POSIX timezone strings for year-round accuracy
- ✅ **Kconfig Integration**: All parameters configurable without code changes
- ✅ **WiFi Auto-Reconnect**: Robust recovery from network outages
- ✅ **NTP Time Sync**: RTC synchronized to Berlin time (CET/CEST)
- ✅ **Telegram Notifications**: Cloud-based alerting via Railway.app
- ✅ **Structured Logging**: LOG_*() macros with runtime level control

### Advanced Features

- ✅ **20-Second Countdown**: Grace period before arming (COUNTDOWN state) to leave the area
- ✅ **ALARM Re-Arming**: 20-second countdown after alarm to return to ACTIVE
- ✅ **Thread-Safe**: All state variables protected with mutexes
- ✅ **Connection Monitoring**: Auto-reconnect with 5-second grace period
- ✅ **Memory Optimized**: 91.74% DRAM usage with 16 KB free
- ✅ **Display Updates**: Automatic clock update every minute
- ✅ **Shell Commands**: WiFi configuration and diagnostics via UART

---

## Hardware Components

**Board**: M5StickC Plus (ESP32-PICO-D4):
- **Sensors**:
  - MPU6050 IMU (accelerometer/gyroscope) - Tamper detection
  - PCF8563 RTC (real-time clock) - Berlin time with DST
  - Motion Sensor PIR Hat (AS312) - Motion detection
- **Display**: ST7789 80x160 TFT Color LCD
- **Connectivity**: WiFi 802.11 b/g/n (2.4 GHz only)
- **Memory**: 192 KB DRAM (no PSRAM on this variant)
- **Storage**: NVS (Non-Volatile Storage) for WiFi credentials

---

## Configuration via RTOS Kconfig

All system parameters are configurable via Kconfig - **no hardcoded values!**

### Interactive Configuration

```bash
west build -t menuconfig
# Navigate to: MQTT Alarm Application
```

### Configuration Sections

#### 1. MQTT Configuration
- `CONFIG_MQTT_BROKER_HOSTNAME` - Broker address (default: broker.hivemq.com)
- `CONFIG_MQTT_CLIENT_ID` - Unique client identifier
- `CONFIG_MQTT_TOPIC_PREFIX` - Base topic path (devices/IoT_device_365)
- `CONFIG_MQTT_QOS_LEVEL` - Quality of Service (0-2, default: 1)
- `CONFIG_MQTT_KEEPALIVE_SEC` - Keep-alive interval (default: 20s)
- `CONFIG_MQTT_TX_QUEUE_SIZE` - Message queue size (default: 8 slots)
- `CONFIG_MQTT_MAX_RETRIES` - Maximum retries (default: 3)
- `CONFIG_MQTT_RETRY_DELAY_MS` - Initial retry delay (default: 5000ms)
- `CONFIG_MQTT_PUBACK_TIMEOUT_MS` - PUBACK timeout (default: 5000ms)

#### 2. Alarm System Configuration
- `CONFIG_WORK_START_HOUR` - Auto-activation hour (default: 9 AM)
- `CONFIG_WORK_END_HOUR` - Auto-deactivation hour (default: 3 PM)
- `CONFIG_ALARM_COUNTDOWN_SEC` - Arming countdown (default: 20s)
- `CONFIG_ALARM_CONFIRMATION_TIMEOUT_MS` - Confirmation window (default: 15000ms)
- `CONFIG_PIR_PULSE_DURATION_MS` - PIR pulse filter (default: 8000ms)
- `CONFIG_MQTT_HEARTBEAT_INTERVAL_SEC` - Heartbeat frequency (default: 120s)
- `CONFIG_IMU_MOVEMENT_THRESHOLD_G` - Movement threshold (default: 1000 milli-g)

#### 3. System Timing
- `CONFIG_FSM_POLL_INTERVAL_SEC` - State machine poll rate (default: 2s)
- `CONFIG_MQTT_POLL_INTERVAL_SEC` - MQTT keep-alive poll (default: 5s)
- `CONFIG_DISPLAY_UPDATE_INTERVAL_SEC` - Display refresh (default: 1s)
- `CONFIG_IMU_CHECK_INTERVAL_SEC` - IMU check frequency (default: 1s)

#### 4. NTP Time Synchronization
- `CONFIG_NTP_SERVER` - NTP server hostname (default: pool.ntp.org)
- `CONFIG_NTP_TIMEOUT_MS` - Query timeout (default: 5000ms)
- `CONFIG_TIMEZONE_POSIX` - POSIX timezone string (default: CET-1CEST,M3.5.0,M10.5.0/3)

### Board-Specific Overrides

Edit `boards/m5stickc_plus_esp32_procpu.conf` for production deployment:

```conf
# Production MQTT Broker
CONFIG_MQTT_BROKER_HOSTNAME="mqtt.mycompany.com"
CONFIG_MQTT_CLIENT_ID="warehouse_sensor_01"
CONFIG_MQTT_TOPIC_PREFIX="sensors/warehouse_01"

# Extended working hours
CONFIG_WORK_START_HOUR=7
CONFIG_WORK_END_HOUR=19

# More sensitive motion detection
CONFIG_IMU_MOVEMENT_THRESHOLD_G=500  # 0.5g instead of 1.0g
```

---

## MQTT Reliability

### QoS 1 with PUBACK Verification

The system implements **reliable message delivery** with:

1. **Message Queue**: 8-slot queue holds messages until PUBACK received
2. **PUBACK Tracking**: Each message gets unique ID, waits for broker acknowledgment
3. **Timeout Detection**: Messages marked lost if no PUBACK within 5 seconds
4. **Exponential Backoff**: Retry delays double each attempt (5s → 10s → 20s)
5. **Max Retries**: 3 attempts before giving up (configurable)

### How It Works

```
Device                    Broker
  |                         |
  |--- PUBLISH (msg_id=42)->|
  |                         |
  |  (wait up to 5s)        |
  |                         |
  |<------ PUBACK (42) -----|
  |                         |
  | ✓ Remove from queue     |
```

**If PUBACK not received:**
```
T+0s:   Publish message (retry 0)
T+5s:   Timeout detected → Schedule retry
T+5s:   Retry #1 (delay: 5s)
T+10s:  Timeout → Schedule retry
T+15s:  Retry #2 (delay: 10s, doubled)
T+25s:  Timeout → Schedule retry
T+30s:  Retry #3 (delay: 20s, doubled)
T+50s:  Max retries → Drop message, log error
```

### Configuration

Tune for your network conditions:

```conf
# Faster recovery, more aggressive
CONFIG_MQTT_MAX_RETRIES=5
CONFIG_MQTT_RETRY_DELAY_MS=3000
CONFIG_MQTT_PUBACK_TIMEOUT_MS=3000

# More resilient, larger queue
CONFIG_MQTT_TX_QUEUE_SIZE=16
```

### Last Will and Testament (LWT)

The system configures **MQTT Last Will** on connection to notify users of unexpected disconnections:

**LWT Message Configuration:**
- **Topic**: `devices/IoT_device_365/status`
- **Message**: `"device offline"`
- **QoS**: 1 (guaranteed delivery)
- **Retain**: Yes (persists on broker)

**Use Cases:**
1. **Power Failure**: Device loses power → Broker publishes LWT after keep-alive timeout
2. **Network Outage**: WiFi connection lost → Broker detects timeout and triggers LWT
3. **Active State Monitoring**: Critical for security - if device goes offline during ACTIVE state, user immediately receives Telegram alert
4. **Clean Disconnect**: On graceful shutdown, device publishes "device offline" before disconnect

**How It Works:**
```
Device Connect:
  |--- CONNECT (will_topic="devices/.../status", will_msg="device offline") -->| Broker
  |                                                                              | (stores LWT)
  |<---------------------- CONNACK --------------------------------------------|

Device Normal Operation:
  |<----- Keep-alive (every 20s) ----------------------------------------->| Broker
  |                                                                           | (LWT not sent)

Device Unexpected Disconnect (power loss, crash, network fail):
  X  Connection lost
     (no more keep-alive)
                                                                              | Broker detects timeout
                                                                              | → Publishes LWT to status topic
                                                                              | Railway.app receives "device offline"
                                                                              | → Telegram alert sent
```

**Practical Benefits:**
- ✅ **Outage Detection**: User immediately notified if alarm system goes offline
- ✅ **Security Assurance**: No false sense of security if device is down
- ✅ **Automatic Recovery**: When device reconnects, publishes "device online" update
- ✅ **Zero Code Overhead**: MQTT broker handles LWT logic automatically

---

## NTP Time Synchronization with DST

### POSIX Timezone Strings

The system uses **POSIX TZ strings** for automatic DST transitions:

```
Format: STD offset DST [offset],start[/time],end[/time]
Example: "CET-1CEST,M3.5.0,M10.5.0/3"
```

**Berlin Time (Default)**:
- `CET-1`: Standard time is UTC+1 (sign reversed in POSIX)
- `CEST`: Daylight Saving Time name
- `M3.5.0`: DST starts last (5th) Sunday (0) of March (3) at 02:00
- `M10.5.0/3`: DST ends last Sunday of October at 03:00

### Other Timezone Examples

```conf
# US Eastern Time
CONFIG_TIMEZONE_POSIX="EST5EDT,M3.2.0,M11.1.0"

# US Pacific Time
CONFIG_TIMEZONE_POSIX="PST8PDT,M3.2.0,M11.1.0"

# UK Time
CONFIG_TIMEZONE_POSIX="GMT0BST,M3.5.0/1,M10.5.0"

# UTC (no DST)
CONFIG_TIMEZONE_POSIX="UTC0"
```

### How It Works

1. **NTP Query**: Fetch UTC timestamp from pool.ntp.org
2. **setenv("TZ", ...)**: Set POSIX timezone environment variable
3. **tzset()**: Apply timezone rules to C library
4. **localtime()**: Automatically converts UTC → Local time with DST
5. **RTC Update**: Set RTC with local time (tm_isdst set correctly)

**No more manual DST bugs!** The system automatically:
- ✅ Switches CET → CEST on last Sunday of March at 02:00
- ✅ Switches CEST → CET on last Sunday of October at 03:00
- ✅ Handles leap years and edge cases
- ✅ Works for any timezone worldwide

---

## Building and Flashing

### Prerequisites

- Zephyr RTOS development environment
- West build tool
- USB udev rules for M5StickC Plus

### Build Commands

```bash
# depends on your folder - take care
source .venv/bin/activate

# Clean build
west build -p always -b m5stickc_plus/esp32/procpu \
  -s mqtt_alarm_fsm

# Flash to device
west flash

# Monitor serial output
west espressif monitor
```

### Memory Usage

```
Memory region         Used Size  Region Size  %age Used
           FLASH:      743720 B    4194048 B     17.73%
     dram0_0_seg:      180376 B       192 KB     91.74%  ← 11.2 KB free
     irom0_0_seg:      481576 B     11456 KB      4.11%
     drom0_0_seg:        128 KB         4 MB      3.12%
```

---

## Usage

### First Boot Setup

1. **Connect serial console** (115200 baud):
   ```bash
   west espressif monitor
   # or
   screen /dev/ttyUSB0 115200
   ```

2. **Configure WiFi**:
   ```
   uart:~$ wifi scan
   # Wait for scan results in logs

   uart:~$ wifi connect "YourSSID" "YourPassword"
   # Credentials saved to NVS automatically
   ```

3. **System initializes automatically**:
   - WiFi connects
   - MQTT connects to broker
   - NTP synchronizes RTC to Berlin time
   - State machine starts (PASSIVE or INIT based on time)

### Normal Operation

**During Working Hours (9 AM - 3 PM)**:
1. System enters INIT state
2. WiFi + MQTT connect
3. 20-second COUNTDOWN displayed
4. Transitions to ACTIVE state
5. PIR and IMU monitoring enabled
6. MQTT heartbeat every 120 seconds
7. Motion detected → ALARM state → Publish alert
8. ALARM → 20-second countdown → ACTIVE (re-arm)

**Outside Working Hours**:
1. System enters PASSIVE state
2. WiFi disconnected
3. MQTT cleanly disconnected (publishes "offline")
4. PIR and IMU disabled
5. Low power consumption
6. Display shows time (updates every minute)

**Button Press in PASSIVE**:
1. Immediately enter INIT state
2. WiFi + MQTT connect
3. 20-second COUNTDOWN
4. Enter ACTIVE state

**Holiday Mode**:
1. Double-press button in PASSIVE
2. Holiday flag set
3. System can activate outside work hours
4. ACTIVE state persists beyond 3 PM

### Shell Commands

```bash
# WiFi management
wifi scan                        # Scan for networks
wifi connect <ssid> <password>   # Connect and save
wifi status                      # Show connection status
wifi disconnect                  # Disconnect
wifi forget                      # Clear saved credentials

# System diagnostics
device list                      # List all devices
kernel uptime                    # Show uptime
log status                       # Show logging status
```

---

## Cloud Integration & Telegram Bot

### Architecture

```
M5StickC Plus → WiFi → MQTT → Railway.app Worker → Telegram Bot → User
```

### Setup

1. **Create Telegram Bot**:
   - Open Telegram, search for @BotFather
   - Send `/newbot` and follow prompts
   - Save bot token: `1234567890:ABCdef...`

2. **Get Chat ID**:
   - Start chat with your bot
   - Send any message
   - Visit: `https://api.telegram.org/bot<TOKEN>/getUpdates`
   - Find `"chat":{"id":123456789}`

3. **Deploy to Railway.app**:
   - Push Python worker code `./git_repo_for_railway` to a GitHub repo
   - Connect Railway.app to repository
   - Set environment variables:
     ```
     TELEGRAM_BOT_TOKEN=1234567890:ABCdef...
     TELEGRAM_CHAT_ID=123456789
     MQTT_BROKER=broker.hivemq.com
     MQTT_PORT=1883
     ```

### Notification Types

| Event | Telegram Message |
|-------|------------------|
| Device Online | 🟢 Device Online |
| Device Offline (LWT) | 🔴 Device Offline (Connection Lost) |
| Motion Detected | 🚨 Motion Detected! |
| Device Moved | ⚠️ Tamper Alert - Device Moved! |
| Alarm Confirmed | 🚨 Motion Detection Alarm! |

### Local Testing of Telegram Bot

```bash
cd /path/to/mqtt_worker
python3 mqtt_lwt_telegram_bot.py

# Dependencies (Fedora)
sudo dnf install python3-paho-mqtt python3-requests
```

### Monitoring MQTT Traffic with Mosquitto

Test your device's MQTT messages using the `mosquitto_sub` client:

```bash
# Install mosquitto clients
# Fedora:
sudo dnf install mosquitto

# Ubuntu/Debian:
sudo apt install mosquitto-clients

# macOS:
brew install mosquitto

# Subscribe to all topics for your device
mosquitto_sub -h broker.hivemq.com -t "devices/IoT_device_365/#" -v

# Subscribe to specific topics
mosquitto_sub -h broker.hivemq.com -t "devices/IoT_device_365/status" -v
mosquitto_sub -h broker.hivemq.com -t "devices/IoT_device_365/alarm" -v
mosquitto_sub -h broker.hivemq.com -t "devices/IoT_device_365/heartbeat" -v


```

**Example Output:**
```
devices/IoT_device_365/status device online
devices/IoT_device_365/heartbeat active
devices/IoT_device_365/alarm motion detected
devices/IoT_device_365/status device offline
```

---
## Possible Improvements

This section outlines potential enhancements for future development:

### 1. Enable Battery-Powered Operation

**Current Limitation**: Device requires constant USB power due to WiFi and active ESP32 mode consumption.

**Challenge**:  
- ESP32 active mode consumes ~80 mA (CPU) + WiFi power
- M5StickC Plus has 120 mAh battery → only 20-30 minutes of WiFi operation
- Constant MQTT keep-alive (every 20s) prevents deep sleep

**Possible Solutions**:

1. **WiFi Sleep Mode with Wake-on-Demand**
   - Use ESP32 light sleep mode between MQTT messages
   - Wake on RTC alarm or GPIO interrupt (PIR motion)
   - Reduce MQTT keep-alive interval to 5 minutes
   - **Estimated Runtime**: 3-4 hours with 120 mAh battery


2. **LoRa/BLE Mesh for Low Power**
   - Replace WiFi with LoRa for long-range, low-power communication
   - Or use BLE mesh for local gateway architecture
   - Gateway device handles WiFi/MQTT (powered)
   - **Estimated Runtime**: Days to weeks with 120 mAh battery
   - **Trade-off**: Requires additional hardware (LoRa module or BLE gateway)

### 2. Security Enhancements

- **ESP32 Flash Encryption**: Enable hardware flash encryption for WiFi credentials
- **MQTT over TLS**: Migrate to secure broker with port 8883
- **Client Certificates**: Implement mutual TLS authentication
- **Secure Boot**: Enable ESP32 secure boot to prevent firmware tampering

### 3. Hardware Upgrades

- **External PIR Sensor**: Use higher-quality PIR with adjustable sensitivity
- **Sound/Siren Output**: Add buzzer or speaker for local alarm indication
- **External Antenna**: Improve WiFi range with external antenna connector
- **5GHz WiFi**: modern routers support mostly 5GHz, so current hardware will not work out-of-the box with any WiFi network

### 4. Software Features

- **Sensor Check as part of initialisation**: user gets the instruction to check movement and gets feedback on screen (same with IMU)
- **Multiple Alarm Zones**: Support multiple PIR sensors on different GPIOs
- **Geofencing**: Auto-disable alarm when phone is nearby (via Bluetooth proximity)
- **RTOS Profiling**: Measure the runtime of workers to verify the system load at different states and transitions

---

## Troubleshooting

### WiFi Issues

**WiFi not connecting**:
1. Check SSID and password: `wifi status`
2. Clear credentials: `wifi forget` → `wifi connect`
3. Verify router is 2.4 GHz (ESP32 doesn't support 5 GHz)

**WiFi reconnection fails**:
1. Check logs for "WiFi connection lost, force closing MQTT socket"
2. System auto-retries every 10 seconds
3. 5-second grace period enforced between attempts

### MQTT Issues

**MQTT connection timeout**:
1. Verify WiFi connected: `wifi status`
2. Check DNS resolution in logs
3. Test broker from PC: `mosquitto_sub -h broker.hivemq.com -t test`

**Messages not delivered**:
1. Check MQTT queue status in logs
2. Verify QoS level (should be 1)
3. Monitor for PUBACK received messages
4. Check retry attempts and exponential backoff

### State Machine Issues

**Device stuck in PASSIVE**:
- Press button to enter ACTIVE mode
- Check work hours configuration (default: 9 AM - 3 PM)
- Verify holiday flag not blocking transition (press reset button on the side for 6 seconds for restart)

**PIR not detecting motion**:
1. Wait some seconds for PIR warm-up
2. Verify state is ACTIVE (not PASSIVE/COUNTDOWN/ALARM)
3. Check GPIO connections to PIR HAT

**Alarm not triggered**:
1. Check PIR enabled in ACTIVE state
2. Verify IMU threshold (default: 1.0g)
3. Monitor logs for motion detection events

### Time/DST Issues

**Wrong time displayed**:
1. Check NTP sync in logs: "RTC synchronized"
2. Verify timezone string in Kconfig
3. Check DST status in logs: "DST active: Yes/No"

**DST not switching**:
1. Verify POSIX timezone string format
2. Check `CONFIG_POSIX_API=y` in prj.conf
3. Check `CONFIG_NEWLIB_LIBC=y` enabled

---

## Project Status

**Last Updated**: 2025-12-05
**Status**: ⚠️ **HOBBYIST PROOF-OF-CONCEPT** (See disclaimer at top for production requirements)

### Verified Features

- ✅ 6-state FSM with correct transitions
- ✅ MQTT QoS 1 with PUBACK verification
- ✅ Message queue with exponential backoff retries
- ✅ MQTT Last Will (LWT) for offline detection
- ✅ POSIX timezone with automatic DST handling
- ✅ Full Kconfig integration (no hardcoded values)
- ✅ WiFi auto-connect and auto-reconnect
- ✅ NVS credential persistence
- ✅ PIR motion detection
- ✅ IMU tamper detection (>1.0g)
- ✅ 20-second countdown before arming
- ✅ ALARM re-arming with countdown
- ✅ Holiday mode support
- ✅ Display updates every second
- ✅ Telegram notifications
- ✅ Structured logging (LOG_*() macros)
- ✅ Thread-safe state machine
- ✅ Memory optimized (91.74% DRAM)

### Recent Updates (2025-12-05)

1. **POSIX Timezone Implementation**: Automatic DST handling for Berlin time
2. **MQTT Reliability**: QoS 1 with message queue and retries
3. **Kconfig Migration**: All configuration moved to Kconfig
4. **Logging Standardization**: All printk() replaced with LOG_*()
5. **Documentation**: System architecture and state machine diagrams

---




## References

- **Zephyr Project**: https://docs.zephyrproject.org/
- **HiveMQ Public Broker**: https://www.hivemq.com/mqtt/public-mqtt-broker/
- **M5StickC Plus**: https://docs.m5stack.com/en/core/m5stickc_plus
- **POSIX TZ Variable**: https://www.gnu.org/software/libc/manual/html_node/TZ-Variable.html
