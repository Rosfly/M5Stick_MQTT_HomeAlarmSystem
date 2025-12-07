/*
 * NTP Time Synchronization Module
 * Synchronizes RTC with NTP server after WiFi connection
 */

#ifndef NTP_SYNC_H
#define NTP_SYNC_H

#include <zephyr/kernel.h>
#include <zephyr/drivers/rtc.h>

/**
 * @brief Synchronize RTC with NTP server
 *
 * Queries NTP server (pool.ntp.org) to get current UTC time
 * and updates the RTC device with the synchronized time.
 *
 * @param rtc_dev Pointer to RTC device
 * @return 0 on success, negative errno on failure
 */
int ntp_sync_rtc(const struct device *rtc_dev);

#endif /* NTP_SYNC_H */
