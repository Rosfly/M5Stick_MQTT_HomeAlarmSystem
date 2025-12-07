/*
 * MQTT Alarm System with Work Queue Implementation
 * instead of complex thread management or primitive k_sleep looping in main
 * Copyright (c) 2025
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/autoconf.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/sys/util.h>
#include <zephyr/input/input.h>
#include "wifi_mgr.h"
#include "mqtt_client.h"
#include "ntp_sync.h"
#include "display.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

LOG_MODULE_REGISTER(main);

/* Define timer duration in seconds - from Kconfig */
#define SLOWTIMER_SEC CONFIG_FSM_POLL_INTERVAL_SEC
#define TIME_COUNTDOWN_SEC CONFIG_ALARM_COUNTDOWN_SEC

#define TIME_STR_SIZE 32

/* Working hours constants - from Kconfig */
#define WORK_START_HOUR CONFIG_WORK_START_HOUR
#define WORK_END_HOUR   CONFIG_WORK_END_HOUR

/* variable tracking countdown */
int seconds_remaining = TIME_COUNTDOWN_SEC;

/* finite state machine */
enum fsm_state {
	STATE_PASSIVE,
	STATE_INIT,
	STATE_COUNTDOWN,
	STATE_ACTIVE,
	STATE_ALARM,
	STATE_MUTE
};

/* Current and previous state declared */
static enum fsm_state current_state = STATE_MUTE;
static enum fsm_state previous_state = STATE_MUTE;

/* State machine mutex for thread safety */
K_MUTEX_DEFINE(state_mutex);

/* Connectivity State tracking */
static bool wifi_initialized = false;
static bool wifi_stopped = false;  /* Track if WiFi was intentionally stopped (for PassiveMode) */
static bool mqtt_initialized = false;
static bool mqtt_connected = false;
static bool ntp_synced = false;

static bool holiday_flag = false;

/* Device tree specs */
const struct device *const rtc = DEVICE_DT_GET(DT_ALIAS(rtc));
const struct device *const imu_dev = DEVICE_DT_GET(DT_ALIAS(accel0));


/* PIR sensor GPIO spec (only on M5Stick with PIR HAT) */
#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
static const struct gpio_dt_spec pir_sensor = GPIO_DT_SPEC_GET(DT_ALIAS(pir0), gpios);
static struct gpio_callback pir_cb_data;
static bool pir_available = true;
#else
static bool pir_available = false;
#endif

/* Timer */
static struct k_timer slow_timer;

/* IMU baseline tracking (for device movement detection in ACTIVE mode) */
static double baseline_accel_x = 0.0;
static double baseline_accel_y = 0.0;
static double baseline_accel_z = 0.0;

/* Forward declarations */
static void button_event_handler(struct input_event *evt, void *user_data);
static int get_date_time(const struct device *rtc, char *time_str, size_t size,
                         int *hour, int *minute);
static bool is_working_hours(int hour);
static void slow_work_handler(struct k_work *work);
static void alarm_work_handler(struct k_work *work);
static void disconnect_work_handler(struct k_work *work);
static void imu_baseline_work_handler(struct k_work *work);


static char *helper_state_str(enum fsm_state state);

/* Work items - replaces thread + semaphore approach */
K_WORK_DEFINE(slow_work, slow_work_handler);
K_WORK_DEFINE(alarm_work, alarm_work_handler);
K_WORK_DEFINE(disconnect_work, disconnect_work_handler);
K_WORK_DEFINE(imu_baseline_work, imu_baseline_work_handler);

/* Countdown timeout work - transitions from COUNTDOWN to ACTIVE */
static void countdown_timeout_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(countdown_timeout_work, countdown_timeout_handler);

/* Unified connectivity work - handles both connection establishment and keep-alive */
static void mqtt_poll_work_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(mqtt_poll_work, mqtt_poll_work_handler);

/*Periodic worker to check imu state - cause no ISR on sensor level*/
static void imu_checker_work_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(imu_checker_work, imu_checker_work_handler);

/*Periodic worker to update display */
static void display_work_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(display_work, display_work_handler);

#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
static void pir_gpio_callback(const struct device *dev,
                              struct gpio_callback *cb,
                              uint32_t pins);
#endif
//==========================Helper============================
static char *helper_state_str(enum fsm_state state)
{
	switch (state) {
		case STATE_PASSIVE:
			return "System Passive State";
		case STATE_INIT:
			return "System Initialisation State";
		case STATE_COUNTDOWN:
			return "Countdown running";
		case STATE_ACTIVE:
			return "System in Active State";
		case STATE_ALARM:
			return "System in Alarm State";
		case STATE_MUTE:
			return "System is muted/deactivated";
	default:
		return "Unknown State";
	}
}
//==========================BUTTON=====================================
/**
 * @brief Button event handler (using input subsystem)
 */
static void button_event_handler(struct input_event *evt, void *user_data)
{
	enum fsm_state state0, state1;
	ARG_UNUSED(user_data);
	//printk("[BUTTON-DEBUG] Event received: code=%d, type=%d, value=%d\n",
	//       evt->code, evt->type, evt->value);
	/* Only process sw0 button press events */
	if (evt->code == INPUT_KEY_0 && evt->type == INPUT_EV_KEY && evt->value == 1) {
		/* Read state and set flag with mutex protection */

		k_mutex_lock(&state_mutex, K_FOREVER);
			state1 = current_state;
			state0 = previous_state;
		k_mutex_unlock(&state_mutex);

		if((state0 == STATE_ACTIVE) && (state1 == STATE_ACTIVE))		{
			k_mutex_lock(&state_mutex, K_FOREVER);
			current_state = STATE_MUTE;
			holiday_flag = false;
			k_mutex_unlock(&state_mutex);
		}

		if((state0 == STATE_ALARM) && (state1 == STATE_ALARM))		{
			k_mutex_lock(&state_mutex, K_FOREVER);
			current_state = STATE_MUTE;
			holiday_flag = false;
			k_mutex_unlock(&state_mutex);
		}

		if((state0 == STATE_MUTE) && (state1 == STATE_MUTE))		{
			k_mutex_lock(&state_mutex, K_FOREVER);
			current_state = STATE_PASSIVE;
			previous_state = STATE_PASSIVE;
			k_mutex_unlock(&state_mutex);
		}

		if((state0 == STATE_PASSIVE) && (state1 == STATE_PASSIVE))
			holiday_flag = true;		

		LOG_INF("BUTTON sw0 PRESSED in %s", helper_state_str(state1));
	}
}

/* Register input callback for button events */
INPUT_CALLBACK_DEFINE(NULL, button_event_handler, NULL);


//==========================================================================
/**
 * @brief Get current date/time from RTC
 */
static int get_date_time(const struct device *rtc, char *time_str, size_t size,
                         int *hour, int *minute)
{
	int ret = 0;
	struct rtc_time tm;

	ret = rtc_get_time(rtc, &tm);
	if (ret < 0) {
		LOG_ERR("Cannot read date time: %d", ret);
		return ret;
	}

	if (hour) *hour = tm.tm_hour;
	if (minute) *minute = tm.tm_min;

	/* Format time string for MQTT payload if buffer provided */
	/* Format: "YYYY-MM-DD HH:MM:SS" = 19 chars + null = 20 bytes minimum */
	if (time_str && size > 0) {
		/* Suppress false positive truncation warning - buffer size is validated by caller */
		#pragma GCC diagnostic push
		#pragma GCC diagnostic ignored "-Wformat-truncation"
		snprintf(time_str, size, "%04d-%02d-%02d %02d:%02d:%02d",
			 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
			 tm.tm_hour, tm.tm_min, tm.tm_sec);
		#pragma GCC diagnostic pop
	}
	return ret;
}

/**
 * @brief Check if current hour is within working hours (9 AM - 3 PM)
 */
static bool is_working_hours(int hour)
{
	return (hour >= WORK_START_HOUR && hour < WORK_END_HOUR);
}

/**
 * @brief Connect to WiFi and MQTT (called from connect_work_handler)
 */
static void connect_to_the_world(void)
{
	int ret;
	char time_str[TIME_STR_SIZE];
	LOG_INF("Connecting to WiFi and MQTT...");

	/* Initialize WiFi on first boot, or restart if stopped in PassiveMode */
	if (!wifi_initialized) {
		LOG_INF("WiFi initializing...");
		ret = wifi_mgr_init();
		if (ret) {
			LOG_ERR("WiFi init failed: %d", ret);
			return;
		}
		wifi_initialized = true;
		wifi_stopped = false;
		LOG_INF("WiFi initialized (background reconnection active)");
	} else if (wifi_stopped) {
		/* WiFi manager was intentionally stopped in PassiveMode, restart it */
		LOG_INF("Restarting WiFi manager after PassiveMode...");
		ret = wifi_mgr_restart();
		if (ret) {
			LOG_ERR("WiFi restart failed: %d", ret);
			return;
		}
		wifi_stopped = false;
		LOG_INF("WiFi manager restarted (background reconnection active)");
	} else {
		/* WiFi manager is running but connection was lost - just wait for auto-reconnect */
		LOG_INF("WiFi manager running, waiting for background reconnection...");
	}

	/* Note: WiFi manager has background monitoring task that automatically reconnects */
	/* Do NOT block waiting - let the background task handle connection */
	/* Just check current status and proceed accordingly */
	if (wifi_mgr_is_connected()) {
		LOG_INF("WiFi connected");

		/* Sync RTC with NTP if not already done */
		if (!ntp_synced) {
			LOG_INF("Syncing RTC to Berlin time...");
			ret = ntp_sync_rtc(rtc);
			if (ret == 0) {
				ntp_synced = true;
				LOG_INF("RTC synchronized to Berlin time");
				/* Read and log updated time */
				get_date_time(rtc, time_str, sizeof(time_str), NULL, NULL);
				LOG_INF("Current time: %s", time_str);
			} else {
				LOG_WRN("NTP sync failed: %d (using current RTC time)", ret);
				get_date_time(rtc, time_str, sizeof(time_str), NULL, NULL);
				LOG_WRN("Current RTC time: %s (may be UTC)", time_str);
			}
		}

		/* Initialize MQTT only once */
		if (!mqtt_initialized) {
			ret = mqtt_mgr_init();
			if (ret == 0) {
				mqtt_initialized = true;
				LOG_INF("MQTT initialized");
			} else {
				LOG_ERR("MQTT init failed: %d", ret);
				mqtt_initialized = false;
			}
		}

		/* Connect to MQTT broker (or reconnect if needed) */
		if (mqtt_initialized) {
			/* Check if already connected */
			if (mqtt_mgr_is_connected()) {
				LOG_INF("MQTT already connected to broker");
				mqtt_connected = true;
			} else {
				/* Connect */
				ret = mqtt_mgr_connect();
				if (ret == 0) {
					mqtt_connected = true;
					LOG_INF("MQTT connected to broker");

					/* Publish online status */
					get_date_time(rtc, time_str, sizeof(time_str), NULL, NULL);
					mqtt_publish_status("online", time_str);
				} else {
					LOG_ERR("MQTT connection failed: %d", ret);
					mqtt_connected = false;
				}
			}
		}
	} else {
		LOG_INF("WiFi not connected yet, WiFi manager retrying in background");
		LOG_INF("MQTT will connect automatically once WiFi is established");
		/* Ensure MQTT connection flag is cleared when WiFi is down */
		mqtt_connected = false;
	}
}



/**
 * @brief Unified connectivity work handler
 * - In STATE_INIT: Attempts to establish WiFi/MQTT connections
 * - In STATE_COUNTDOWN/ACTIVE: Maintains MQTT connection with keep-alive polling
 */
static void mqtt_poll_work_handler(struct k_work *work)
{
	/* If not in active states, polling stops automatically */
    enum fsm_state state;

    k_mutex_lock(&state_mutex, K_FOREVER);
    state = current_state;
    k_mutex_unlock(&state_mutex);

    /* Handle STATE_INIT: Attempt connection establishment */
    if (state == STATE_INIT) {
        LOG_DBG("Connectivity work: attempting WiFi/MQTT connection...");
        connect_to_the_world();

        /* Reschedule to retry in 2 seconds if still in INIT */
        k_mutex_lock(&state_mutex, K_FOREVER);
        state = current_state;
        k_mutex_unlock(&state_mutex);

        if (state == STATE_INIT) {
            k_work_schedule(&mqtt_poll_work, K_SECONDS(2));
        }
        return;
    }

    /* Handle COUNTDOWN/ACTIVE/ALARM: Maintain connection with polling */
    if ((state == STATE_COUNTDOWN) || (state == STATE_ACTIVE) || (state == STATE_ALARM)) {
        /* Check WiFi connectivity first */
        if (!wifi_mgr_is_connected()) {
            LOG_WRN("WiFi connection lost, force closing MQTT socket");
            if (mqtt_connected) {
                mqtt_mgr_disconnect();  /* Critical: close stale socket before reconnect */
            }
            mqtt_connected = false;
            mqtt_initialized = false;  /* Force re-initialization on reconnect */
            k_mutex_lock(&state_mutex, K_FOREVER);
            current_state = STATE_INIT;
            k_mutex_unlock(&state_mutex);
            /* Immediately start reconnection attempts */
            k_work_schedule(&mqtt_poll_work, K_NO_WAIT);
            return;
        }

        /* Poll MQTT to maintain connection */
        if (mqtt_connected) {
            int ret = mqtt_mgr_poll();
            if (ret < 0) {
                LOG_ERR("MQTT poll failed: %d, force closing socket", ret);
                mqtt_mgr_disconnect();  /* Force close socket */
                mqtt_connected = false;
                mqtt_initialized = false;  /* Force re-initialization */
                k_mutex_lock(&state_mutex, K_FOREVER);
                current_state = STATE_INIT;
                k_mutex_unlock(&state_mutex);
                /* Immediately start reconnection attempts */
                k_work_schedule(&mqtt_poll_work, K_NO_WAIT);
                return;
            }

            /* Reschedule for next poll (every 5 seconds) */
            k_work_schedule(&mqtt_poll_work, K_SECONDS(5));
        } else {
            /* MQTT not connected, force clean state and trigger reconnection */
            LOG_WRN("MQTT connection lost, forcing clean reconnect");
            mqtt_mgr_disconnect();  /* Ensure socket is closed */
            mqtt_connected = false;
            mqtt_initialized = false;  /* Force re-initialization */
            k_mutex_lock(&state_mutex, K_FOREVER);
            current_state = STATE_INIT;
            k_mutex_unlock(&state_mutex);
            /* Immediately start reconnection attempts */
            k_work_schedule(&mqtt_poll_work, K_NO_WAIT);
        }
    }
}

#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
/**
 * @brief PIR sensor GPIO interrupt callback
 */
static void pir_gpio_callback(const struct device *dev,
                              struct gpio_callback *cb,
                              uint32_t pins)
{
	enum fsm_state state;

	/* Read current state with mutex protection */
	k_mutex_lock(&state_mutex, K_FOREVER);
	state = current_state;
	k_mutex_unlock(&state_mutex);

	if(state==STATE_ACTIVE){
		k_mutex_lock(&state_mutex, K_FOREVER);
		current_state=STATE_ALARM;
		previous_state=STATE_ALARM;	
		k_mutex_unlock(&state_mutex);

		k_work_submit(&alarm_work);
		return;
	}	
}
#endif

//========================= WORK HANDLERS ===========================
static void countdown_timeout_handler(struct k_work *work)
{
	enum fsm_state state;

    k_mutex_lock(&state_mutex, K_FOREVER);
	state = current_state;
	k_mutex_unlock(&state_mutex);

    if ((state == STATE_COUNTDOWN) || (state == STATE_ALARM)) {
		k_mutex_lock(&state_mutex, K_FOREVER);
        current_state = STATE_ACTIVE;
		k_mutex_unlock(&state_mutex);
    }
    LOG_INF("FSM: Countdown completed - transitioning to ACTIVE state");
}

static void imu_baseline_work_handler(struct k_work *work)
{
	/* Capture IMU baseline for movement detection */
	if (device_is_ready(imu_dev)) {
		struct sensor_value accel[3];
		if (sensor_sample_fetch(imu_dev) == 0) {
			sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, accel);
			baseline_accel_x = sensor_value_to_double(&accel[0]);
			baseline_accel_y = sensor_value_to_double(&accel[1]);
			baseline_accel_z = sensor_value_to_double(&accel[2]);
			//imu_baseline_set = true;
			LOG_INF("IMU: Baseline captured: X=%.3f Y=%.3f Z=%.3f g",
			       baseline_accel_x, baseline_accel_y, baseline_accel_z);
			LOG_INF("IMU: Monitoring for >1.0g change on any axis");
			k_work_schedule(&imu_checker_work, K_SECONDS(1));
		} 
		else {
			LOG_INF("IMU: Failed to capture baseline");
		}
	} 
	else {
		LOG_INF("IMU: Device not ready, movement detection disabled");
	}
}

static void imu_checker_work_handler(struct k_work *work)
{
	enum fsm_state state;

	k_mutex_lock(&state_mutex, K_FOREVER);
	state = current_state;
	k_mutex_unlock(&state_mutex);

	/* IMU movement detection - check every second for >10% change */
	if ((device_is_ready(imu_dev)) && (state==STATE_ACTIVE)) {

		struct sensor_value accel[3];

		if (sensor_sample_fetch(imu_dev) == 0) {
			sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, accel);
			double current_x = sensor_value_to_double(&accel[0]);
			double current_y = sensor_value_to_double(&accel[1]);
			double current_z = sensor_value_to_double(&accel[2]);

			/* Calculate absolute change for each axis (in g) */
			double change_x = fabs(current_x - baseline_accel_x);
			double change_y = fabs(current_y - baseline_accel_y);
			double change_z = fabs(current_z - baseline_accel_z);

			/* Check if any axis changed by more than 1.0g (absolute threshold) */
			if (change_x > 1.0 || change_y > 1.0 || change_z > 1.0) {
				LOG_WRN("IMU: *** DEVICE MOVEMENT DETECTED ***");
				LOG_INF("IMU: Baseline: X=%.3f Y=%.3f Z=%.3f g",
						baseline_accel_x, baseline_accel_y, baseline_accel_z);
				LOG_INF("IMU: Current:  X=%.3f Y=%.3f Z=%.3f g",
						current_x, current_y, current_z);
				LOG_INF("IMU: Change:   X=%.3fg Y=%.3fg Z=%.3fg",
						change_x, change_y, change_z);

				k_mutex_lock(&state_mutex, K_FOREVER);
				current_state=STATE_ALARM;
				previous_state=STATE_ALARM;	
				k_mutex_unlock(&state_mutex);

				k_work_submit(&alarm_work);
				return;
			}	
		}
		k_work_reschedule(&imu_checker_work, K_SECONDS(1));
	}	
}

static void display_work_handler(struct k_work *work)
{
	enum fsm_state state;
	int hour, minute;

	get_date_time(rtc, NULL, 0, &hour, &minute);

	k_mutex_lock(&state_mutex, K_FOREVER);
	state = current_state;
	k_mutex_unlock(&state_mutex);

	/* Special handling for COUNTDOWN state - show countdown instead of mode */
	if (state == STATE_COUNTDOWN && seconds_remaining >= 0) {
		/* Update countdown display during countdown period */
		display_update_countdown(seconds_remaining, hour, minute, true);
		seconds_remaining--;
	} else {
		/* Map internal state to display state */
		enum app_state_display disp_state;
		switch (state) {
		case STATE_PASSIVE:
			disp_state = DISPLAY_STATE_PASSIVE;
			break;
		case STATE_COUNTDOWN:
			disp_state = DISPLAY_STATE_STARTING;
			break;
		case STATE_ACTIVE:
			disp_state = DISPLAY_STATE_ACTIVE;
			break;
		case STATE_ALARM:
			disp_state = DISPLAY_STATE_ALARM;
			break;
		case STATE_MUTE:
			disp_state = DISPLAY_STATE_MUTE;
			break;
		case STATE_INIT:
			disp_state = DISPLAY_STATE_INIT;
			break;
		default:
			disp_state = DISPLAY_STATE_PASSIVE;
			break;
		}
		/* Call display.c module function */
		display_update_mode(disp_state, hour, minute, true);
	}

	k_work_reschedule(&display_work, K_SECONDS(1));
}

static void alarm_work_handler(struct k_work *work)
{
	char time_str[TIME_STR_SIZE];
	/* Disable PIR interrupts IMMEDIATELY to prevent race condition */
	#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
		if (pir_available) {
			gpio_pin_interrupt_configure_dt(&pir_sensor, GPIO_INT_DISABLE);
			//pir_disable_time = k_uptime_get();
		}
	#endif

	LOG_WRN("ALARM: *** MOTION DETECTED ***");
	LOG_INF("Entering AlarmMode - Motion detected");

	if (mqtt_connected && wifi_mgr_is_connected()) {
		get_date_time(rtc, time_str, sizeof(time_str), NULL, NULL);
		mqtt_publish_status("Motion detection confirmed", time_str);
	}

	/* Schedule transition to ACTIVE after exactly 20 seconds */
    k_work_schedule(&countdown_timeout_work, K_SECONDS(TIME_COUNTDOWN_SEC));

	/* Start MQTT keep-alive polling to keep connection */
	LOG_INF("MQTT: Starting keep-alive polling (every 5 seconds)");
	k_work_schedule(&mqtt_poll_work, K_SECONDS(5));
}

static void disconnect_work_handler(struct k_work *work)
{
	char time_str[TIME_STR_SIZE];
	enum fsm_state state;

	/* Cancel any pending work items first */
	k_work_cancel_delayable(&mqtt_poll_work);
	k_work_cancel_delayable(&countdown_timeout_work);
	LOG_INF("Work: Cancelled pending MQTT poll and countdown work");

	/* Disable PIR interrupts */
	#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
		if (pir_available) {
			gpio_pin_interrupt_configure_dt(&pir_sensor, GPIO_INT_DISABLE);
			LOG_INF("PIR: Interrupts disabled");
		}
	#endif

	/* Clean MQTT shutdown - publish appropriate status before disconnect */
	if (mqtt_connected) {
		get_date_time(rtc, time_str, sizeof(time_str), NULL, NULL);
		/* Normal working hours end - publish offline status */
		mqtt_publish_status("offline", time_str);
		LOG_INF("MQTT: Published offline status (clean shutdown)");
	

		/* Give time for MQTT message to be sent and PUBACK to be received (QoS 1) */
		/* This is critical to prevent Last Will Testament from being triggered */
		k_msleep(1000);

		/* Now disconnect cleanly */
		mqtt_mgr_disconnect();
		mqtt_connected = false;
		mqtt_initialized = false;
		LOG_INF("MQTT: Disconnected cleanly and reset state");
	}

	/* Stop WiFi manager to prevent reconnection attempts in passive mode */
	if (wifi_initialized && !wifi_stopped) {
		wifi_mgr_stop();
		wifi_stopped = true;
		LOG_INF("WiFi manager stopped - no reconnection attempts");
	}

	k_mutex_lock(&state_mutex, K_FOREVER);
	state = current_state;
	k_mutex_unlock(&state_mutex);

	if(state == STATE_PASSIVE){
		k_mutex_lock(&state_mutex, K_FOREVER);
		previous_state = STATE_PASSIVE;
		k_mutex_unlock(&state_mutex);	
		
		LOG_INF("STATE: PassiveMode on - waiting for working hours or button press");
	}

	if(state == STATE_MUTE){
		k_mutex_lock(&state_mutex, K_FOREVER);
		previous_state = STATE_MUTE;
		k_mutex_unlock(&state_mutex);	
		
		LOG_INF("STATE: Mute Mode on - waiting for button press");
	}
}

/**===========================CRUCIAL WORKER============================
 * @brief Timer expiry handler - runs in ISR context
 * Submits work to system work queue instead of using semaphore
 */
void slow_timer_expired_handler(struct k_timer *timer)
{
	/* Submit work to system work queue (non-blocking) */
	k_work_submit(&slow_work);
}

/*
 * @brief Slow work handler - runs in system work queue thread context
 * This replaces the slow_worker_thread_entry function
 */
static void slow_work_handler(struct k_work *work)
{
	int current_hour = 0;
	int current_minute = 0;
	char time_str[TIME_STR_SIZE];
	enum fsm_state state0, state1;

	get_date_time(rtc, time_str, sizeof(time_str), &current_hour, &current_minute);

	k_mutex_lock(&state_mutex, K_FOREVER);
	state0 = previous_state;
	state1 = current_state;
	k_mutex_unlock(&state_mutex);

	LOG_INF("Current State and Time: %s  %s",
		helper_state_str(state1), time_str);

	// FSM Logic here >>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>
	if ((state0 == STATE_PASSIVE) && (state1 == STATE_PASSIVE) 
	&& ((is_working_hours(current_hour)) || (holiday_flag)))
	{
		k_mutex_lock(&state_mutex, K_FOREVER);
			current_state = STATE_INIT;
			//if(holiday_flag == true) holiday_flag = false;
		k_mutex_unlock(&state_mutex);

		LOG_INF("FSM: Transitioning to INIT state");
	}

	/* Handle any transition TO STATE_INIT - triggered by reconnection needs */
	if ((state0 != STATE_INIT) && (state1 == STATE_INIT))
	{
		k_mutex_lock(&state_mutex, K_FOREVER);
		previous_state = STATE_INIT;
		k_mutex_unlock(&state_mutex);

		LOG_INF("FSM: Transition to INIT from %s - starting connectivity work",
		       helper_state_str(state0));

		/* Start connectivity work immediately
		 * Note: When coming from COUNTDOWN/ACTIVE, this was already scheduled by error handler,
		 * but k_work_schedule() is idempotent - rescheduling same work just updates the timer */
		k_work_schedule(&mqtt_poll_work, K_NO_WAIT);
	} 

	/* Transition to COUNTDOWN when fully connected */
	if ((state0 == STATE_INIT) && (state1 == STATE_INIT) &&
	 mqtt_initialized && wifi_mgr_is_connected() && mqtt_connected)
	{
		k_mutex_lock(&state_mutex, K_FOREVER);
		current_state = STATE_COUNTDOWN;
		k_mutex_unlock(&state_mutex);

		LOG_INF("FSM: Starting countdown to ACTIVE state");
	}

	if ((state0 == STATE_INIT) && (state1 == STATE_COUNTDOWN))	{
		LOG_INF("FSM: Countdown to ACTIVE state");

		k_mutex_lock(&state_mutex, K_FOREVER);
		current_state = STATE_COUNTDOWN;
		previous_state = STATE_COUNTDOWN;
		k_mutex_unlock(&state_mutex);

    	/* Schedule transition to ACTIVE after exactly N seconds */
    	k_work_schedule(&countdown_timeout_work, K_SECONDS(TIME_COUNTDOWN_SEC));

		/* Start MQTT keep-alive polling */
		LOG_INF("MQTT: Starting keep-alive polling (every 5 seconds)");
		k_work_schedule(&mqtt_poll_work, K_SECONDS(5));

		/* Initialize countdown counter for display_work_handler */
		seconds_remaining = TIME_COUNTDOWN_SEC;
	}

	if ( ((state0 == STATE_COUNTDOWN)||(state0 == STATE_ALARM)) &&
	 (state1 == STATE_ACTIVE))	{
		k_mutex_lock(&state_mutex, K_FOREVER);
			previous_state = STATE_ACTIVE;
		k_mutex_unlock(&state_mutex);

		/* Enable PIR interrupts */
		#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
			if (pir_available) {
				gpio_pin_interrupt_configure_dt(&pir_sensor, GPIO_INT_EDGE_RISING);
				LOG_INF("PIR: Interrupts enabled, monitoring for motion");
			}
		#endif

		/* enable IMU baseline fetch - baseline values */
		k_work_submit(&imu_baseline_work);
	}

	if ((state0 == STATE_ACTIVE) && (state1 == STATE_ACTIVE) 
	&& !is_working_hours(current_hour) && !holiday_flag)	{
		k_mutex_lock(&state_mutex, K_FOREVER);
			current_state = STATE_PASSIVE;
		k_mutex_unlock(&state_mutex);

		LOG_INF("FSM: Transitioning to PASSIVE after ACTIVE mode state");
		k_work_submit(&disconnect_work);
	}

	if (((state0 == STATE_ACTIVE)||(state0 == STATE_ALARM)) && (state1 == STATE_MUTE)){
		k_mutex_lock(&state_mutex, K_FOREVER);
			previous_state = STATE_MUTE;
		k_mutex_unlock(&state_mutex);

		LOG_INF("FSM: Transitioning to MUTE after %s mode state",
			helper_state_str(state0));
		k_work_submit(&disconnect_work);
	}
} // end of slow worker

//========================= MAIN ===========================
int main(void)
{
	int err=-1;
	LOG_INF("========================================");
	LOG_INF("MQTT Alarm System (Work Queue Version)");
	LOG_INF("Board: %s", CONFIG_BOARD_TARGET);
	LOG_INF("========================================");

	/* Initialize RTC */
	if (!device_is_ready(rtc)) {
		LOG_ERR("RTC device not ready - cannot continue");
		return -ENODEV;
	}
	LOG_INF("RTC device ready");

	/* Initialize PIR sensor */
	#if DT_NODE_HAS_STATUS(DT_ALIAS(pir0), okay)
		/* Initialize PIR sensor GPIO */
		if (!gpio_is_ready_dt(&pir_sensor)) {
			LOG_INF("PIR: GPIO not ready - PIR disabled");
			pir_available = false;
		} else {
			err = gpio_pin_configure_dt(&pir_sensor, GPIO_INPUT);
			if (err < 0) {
				LOG_INF("PIR: Config failed: %d", err);
				pir_available = false;
			} else {
				/* Setup interrupt callback */
				gpio_init_callback(&pir_cb_data, pir_gpio_callback, BIT(pir_sensor.pin));
				err = gpio_add_callback(pir_sensor.port, &pir_cb_data);
				if (err < 0) {
					LOG_INF("PIR: Callback failed: %d", err);
					pir_available = false;
				} else {
					LOG_INF("PIR: Sensor ready on GPIO%d", pir_sensor.pin);
					LOG_INF("PIR: Note: Some warm-up time required");
    				gpio_pin_interrupt_configure_dt(&pir_sensor, GPIO_INT_DISABLE);
    				LOG_INF("PIR: Interrupts disabled (will enable in ACTIVE state)");
				}
			}
		}
	#else
		LOG_INF("PIR: Not available on this board");
	#endif

	/* Initialize IMU */
	if (!device_is_ready(imu_dev)) {
		LOG_INF("IMU: Device not ready");
	} else {
		LOG_INF("IMU: Device ready");

		/* Set sampling frequency (for LSM6DSL, not needed for MPU6050) */
		struct sensor_value odr_attr;
		odr_attr.val1 = 104;
		odr_attr.val2 = 0;

		sensor_attr_set(imu_dev, SENSOR_CHAN_ACCEL_XYZ,
				SENSOR_ATTR_SAMPLING_FREQUENCY, &odr_attr);
		sensor_attr_set(imu_dev, SENSOR_CHAN_GYRO_XYZ,
				SENSOR_ATTR_SAMPLING_FREQUENCY, &odr_attr);
	}

	/* Initialize display */
	err = display_init();
	if (err < 0) {
		LOG_INF("Display: Initialization failed: %d", err);
	} else {
		LOG_INF("Display: Initialized successfully");
		display_clear_screen();
	}
	k_work_schedule(&display_work, K_NO_WAIT);

	/* Initialize the timer */
	k_timer_init(&slow_timer, slow_timer_expired_handler, NULL);

	/* Start the slow FSM timer  */
	k_timer_start(&slow_timer,
		K_SECONDS(SLOWTIMER_SEC),
		K_SECONDS(SLOWTIMER_SEC));

	LOG_INF("Timer started - work queue ready (every %d seconds)", SLOWTIMER_SEC);
	LOG_INF("========================================");

	/* Main thread returns - system work queues handles all work */
	return 0;
}
