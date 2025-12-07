/*
 * NTP Time Synchronization Implementation
 * Uses POSIX timezone strings for automatic DST handling
 */

#include <zephyr/kernel.h>
#include <zephyr/autoconf.h>
#include <zephyr/net/sntp.h>
#include <zephyr/net/socketutils.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/logging/log.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#include "ntp_sync.h"

LOG_MODULE_REGISTER(ntp_sync, LOG_LEVEL_INF);

/* NTP server configuration - from Kconfig */
#define NTP_SERVER CONFIG_NTP_SERVER
#define NTP_TIMEOUT_MS CONFIG_NTP_TIMEOUT_MS

/* Timezone string - from Kconfig */
#define TIMEZONE_POSIX CONFIG_TIMEZONE_POSIX

/**
 * @brief Synchronize RTC with NTP server
 */
int ntp_sync_rtc(const struct device *rtc_dev)
{
	int err;
	struct sntp_time sntp_time;
	struct rtc_time rtc_tm;
	struct tm *time_info;
	time_t unix_time;

	if (!device_is_ready(rtc_dev)) {
		LOG_ERR("RTC device not ready");
		return -ENODEV;
	}

	LOG_INF("Synchronizing RTC with NTP server: %s", NTP_SERVER);
	LOG_INF("Timezone: %s", TIMEZONE_POSIX);

	/* Query NTP server */
	err = sntp_simple(NTP_SERVER, NTP_TIMEOUT_MS, &sntp_time);
	if (err < 0) {
		LOG_ERR("SNTP query failed: %d", err);
		return err;
	}

	/* Convert SNTP time to Unix timestamp (UTC) */
	unix_time = (time_t)sntp_time.seconds;

	LOG_INF("NTP time received: %lld seconds since 1970 (UTC)", (long long)unix_time);

	/* Set POSIX timezone environment variable for automatic DST handling */
	/* Format: "CET-1CEST,M3.5.0,M10.5.0/3"
	 *   CET-1      = Standard time name and offset (UTC+1, sign reversed!)
	 *   CEST       = DST name
	 *   M3.5.0     = Start DST: Month 3 (March), week 5 (last), day 0 (Sunday), 02:00
	 *   M10.5.0/3  = End DST: Month 10 (October), week 5 (last), day 0 (Sunday), 03:00
	 */
	setenv("TZ", TIMEZONE_POSIX, 1);
	tzset();  /* Apply timezone rules */

	/* Convert UTC to local time with automatic DST handling */
	time_info = localtime(&unix_time);
	if (time_info == NULL) {
		LOG_ERR("Failed to convert Unix time to local time");
		return -EINVAL;
	}

	/* Convert to RTC time structure */
	rtc_tm.tm_sec = time_info->tm_sec;
	rtc_tm.tm_min = time_info->tm_min;
	rtc_tm.tm_hour = time_info->tm_hour;
	rtc_tm.tm_mday = time_info->tm_mday;
	rtc_tm.tm_mon = time_info->tm_mon;
	rtc_tm.tm_year = time_info->tm_year;
	rtc_tm.tm_wday = time_info->tm_wday;
	rtc_tm.tm_yday = time_info->tm_yday;
	rtc_tm.tm_isdst = time_info->tm_isdst;  /* Set by localtime() automatically! */
	rtc_tm.tm_nsec = 0;

	/* Set RTC time */
	err = rtc_set_time(rtc_dev, &rtc_tm);
	if (err < 0) {
		LOG_ERR("Failed to set RTC time: %d", err);
		return err;
	}

	/* Log with DST status determined by POSIX timezone rules */
	const char *tz_name = time_info->tm_isdst > 0 ? "DST" : "STD";
	LOG_INF("RTC synchronized: %04d-%02d-%02d %02d:%02d:%02d (Local, %s)",
		rtc_tm.tm_year + 1900, rtc_tm.tm_mon + 1, rtc_tm.tm_mday,
		rtc_tm.tm_hour, rtc_tm.tm_min, rtc_tm.tm_sec, tz_name);
	LOG_INF("DST active: %s, Timezone: %s",
		time_info->tm_isdst > 0 ? "Yes" : "No", TIMEZONE_POSIX);

	return 0;
}
