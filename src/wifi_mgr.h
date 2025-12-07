/*
 * WiFi Manager Module
 * Handles WiFi connection and credential storage in NVS
 */

#ifndef WIFI_MGR_H
#define WIFI_MGR_H

#include <zephyr/kernel.h>

/**
 * @brief Initialize WiFi manager
 *
 * Reads WiFi credentials from NVS and attempts to connect if available.
 * Starts a background thread to monitor connection status.
 *
 * @return 0 on success, negative errno on failure
 */
int wifi_mgr_init(void);

/**
 * @brief Save WiFi credentials to NVS
 *
 * @param ssid WiFi SSID (max 32 chars)
 * @param psk WiFi password/PSK (max 64 chars)
 * @return 0 on success, negative errno on failure
 */
int wifi_mgr_save_credentials(const char *ssid, const char *psk);

/**
 * @brief Check if WiFi is currently connected
 *
 * @return true if connected, false otherwise
 */
bool wifi_mgr_is_connected(void);

/**
 * @brief Get current WiFi connection status string
 *
 * @return Status string (e.g., "Connected", "Disconnected", "Connecting...")
 */
const char *wifi_mgr_get_status(void);

/**
 * @brief Stop WiFi manager and disconnect
 *
 * Cancels background monitoring task and disconnects from WiFi.
 * Use this when entering passive mode to save power.
 *
 * @return 0 on success, negative errno on failure
 */
int wifi_mgr_stop(void);

/**
 * @brief Restart WiFi manager after stop
 *
 * Restarts background monitoring and reconnection attempts.
 * Use this when exiting passive mode to active mode.
 *
 * @return 0 on success, negative errno on failure
 */
int wifi_mgr_restart(void);

#endif /* WIFI_MGR_H */
