.. zephyr:code-sample:: mqtt_alarm_fsm
   :name: MQTT Alarm System with FSM
   :relevant-api: mqtt_socket sntp rtc_interface

   Intelligent motion-detection alarm system with MQTT connectivity, 6-state FSM, and automatic DST handling.

Overview
********

This sample implements a sophisticated motion-detection alarm system running on the M5StickC Plus
(ESP32-PICO-D4) with Zephyr RTOS. The device operates as a security alarm with WiFi connectivity,
MQTT messaging, and Telegram notifications via cloud integration.

Features
========

* 6-state finite state machine with automatic transitions
* Dual motion detection: PIR sensor + IMU tamper detection (>1.0g)
* MQTT QoS 1 with PUBACK verification and exponential backoff retry
* POSIX timezone strings for automatic DST handling (no manual adjustments)
* NTP time synchronization with RTC (PCF8563)
* WiFi auto-reconnect with NVS credential persistence
* MQTT Last Will and Testament (LWT) for offline detection
* Telegram notifications via Railway.app cloud service
* Configurable via Kconfig (no hardcoded values)
* Thread-safe state machine with mutex protection
* Memory optimized: 91.74% DRAM usage on ESP32-PICO-D4

Hardware Requirements
*********************

* **Board**: M5StickC Plus with ESP32-PICO-D4 SoC
* **Sensors**:

  * MPU6050 IMU (accelerometer/gyroscope) for tamper detection
  * PCF8563 RTC for timekeeping
  * PIR motion sensor connected to GPIO4

* **Display**: ST7789 80x160 TFT LCD
* **Connectivity**: WiFi 802.11 b/g/n (2.4 GHz only)
* **Power**: USB-C (120 mAh battery not sufficient for continuous WiFi operation)

Wiring
======

The PIR motion sensor must be connected to GPIO4 on the M5StickC Plus. All other sensors
(IMU, RTC, Display) are built-in and connected via I2C.

Building and Flashing
**********************

This application requires the Zephyr SDK with ESP32 support.

.. zephyr-app-commands::
   :zephyr-app: samples/rosprojects/mqtt_alarm_fsm
   :board: m5stickc_plus/esp32/procpu
   :goals: build flash
   :compact:

Configuration
*************

Before flashing, configure WiFi credentials and MQTT broker settings via Kconfig:

.. code-block:: console

   west build -t menuconfig

Navigate to **MQTT Alarm Application** to configure:

* MQTT broker hostname (default: broker.hivemq.com)
* MQTT client ID and topic prefix
* Working hours (default: 9 AM - 3 PM)
* Alarm countdown duration (default: 20 seconds)
* NTP server and POSIX timezone string (default: Berlin CET/CEST)

WiFi Setup
==========

On first boot, configure WiFi via serial console (115200 baud):

.. code-block:: console

   uart:~$ wifi scan
   uart:~$ wifi connect "YourSSID" "YourPassword"

Credentials are saved to NVS and persist across reboots.

State Machine
*************

The alarm operates in 6 states:

* **MUTE**: System deactivated (button press to exit)
* **PASSIVE**: Outside working hours, WiFi/MQTT disabled
* **INIT**: WiFi and MQTT connection in progress
* **COUNTDOWN**: 20-second arming countdown (grace period to exit area)
* **ACTIVE**: Armed and monitoring (PIR + IMU active)
* **ALARM**: Motion detected, MQTT alert sent to Telegram

Transitions occur automatically based on time-of-day or manually via button press.
Holiday mode enables 24/7 monitoring (double-press button in PASSIVE state).

Sample Output
=============

.. code-block:: console

   [00:00:00.123,000] <inf> main: Starting MQTT Alarm FSM
   [00:00:02.456,000] <inf> wifi: WiFi connected: YourSSID
   [00:00:03.789,000] <inf> mqtt: Connected to broker.hivemq.com:1883
   [00:00:04.012,000] <inf> ntp_sync: Synchronizing RTC with NTP server: pool.ntp.org
   [00:00:04.345,000] <inf> ntp_sync: RTC synchronized: 2025-12-05 14:23:45 (Local, STD)
   [00:00:04.678,000] <inf> fsm: State transition: INIT → COUNTDOWN
   [00:00:24.910,000] <inf> fsm: State transition: COUNTDOWN → ACTIVE
   [00:00:45.234,000] <inf> pir: Motion detected on GPIO4
   [00:00:45.567,000] <inf> mqtt: Publishing to devices/IoT_device_365/alarm: motion_detected
   [00:00:45.890,000] <inf> fsm: State transition: ACTIVE → ALARM

Cloud Integration
*****************

This sample requires a cloud service (e.g., Railway.app) running a Python MQTT-to-Telegram
bridge for notifications. See the full README.md for deployment instructions.

Security Notice
***************

**This is a hobbyist proof-of-concept project.** For production deployment:

* Enable ESP32 flash encryption for WiFi credentials
* Use MQTT over TLS (port 8883) with private broker
* Implement client certificate authentication
* Use paid cloud service for 24/7 operation

See README.md for detailed security requirements and limitations.

References
**********

* Full documentation: See README.md in project directory
* System architecture and state machine diagrams: system_architecture.jpg, state_machine_flow.jpg
* Zephyr MQTT API: https://docs.zephyrproject.org/latest/connectivity/networking/api/mqtt.html
* SNTP API: https://docs.zephyrproject.org/latest/connectivity/networking/api/sntp.html
* M5StickC Plus: https://docs.m5stack.com/en/core/m5stickc_plus
