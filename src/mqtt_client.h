/*
 * MQTT Client Manager for Zephyr RTOS
 * Handles MQTT connection, reconnection, and publishing
 */

#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <zephyr/kernel.h>

/**
 * @brief Initialize MQTT client manager
 *
 * Sets up MQTT client context, buffers, and broker configuration.
 * Note: Does not connect to broker yet - call mqtt_mgr_connect() when WiFi is ready.
 *
 * @return 0 on success, negative errno on failure
 */
int mqtt_mgr_init(void);

/**
 * @brief Connect to MQTT broker
 *
 * Establishes connection to the configured MQTT broker.
 * Requires WiFi to be connected and network interface to be ready.
 * Automatically publishes online status message after successful connection.
 *
 * @return 0 on success, negative errno on failure
 */
int mqtt_mgr_connect(void);

/**
 * @brief Disconnect from MQTT broker
 *
 * Cleanly disconnects from MQTT broker if connected.
 *
 * @return 0 on success, negative errno on failure
 */
int mqtt_mgr_disconnect(void);

/**
 * @brief Check if MQTT client is connected
 *
 * @return true if connected to broker, false otherwise
 */
bool mqtt_mgr_is_connected(void);

/**
 * @brief Publish RTC time as "alive" message
 *
 * Publishes JSON payload with RTC timestamp and uptime to the alive topic.
 * Payload format: {"device_id":"IoT_device_365","rtc_time":"YYYY-MM-DD HH:MM:SS","uptime_sec":12345}
 *
 * @param rtc_time_str RTC time string in format "YYYY-MM-DD HH:MM:SS"
 * @param uptime_sec System uptime in seconds
 * @return 0 on success, negative errno on failure
 */
int mqtt_publish_alive(const char *rtc_time_str, uint32_t uptime_sec);

/**
 * @brief Publish status message with timestamp
 *
 * Publishes status message to MQTT broker with timestamp
 * Payload format: {"device_id":"IoT_device_365","status":"message","timestamp":"YYYY-MM-DD HH:MM:SS"}
 *
 * @param status_msg Status message string
 * @param timestamp_str Timestamp string in format "YYYY-MM-DD HH:MM:SS"
 * @return 0 on success, negative errno on failure
 */
int mqtt_publish_status(const char *status_msg, const char *timestamp_str);

/**
 * @brief Process MQTT events (must be called periodically)
 *
 * Handles incoming MQTT events, keep-alive, and connection monitoring.
 * Should be called from main loop or work queue.
 *
 * @return 0 on success, negative errno on failure
 */
int mqtt_mgr_poll(void);

#endif /* MQTT_CLIENT_H */
