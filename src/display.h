/*
 * Display Module Header
 * Provides display functions for M5StickC Plus alarm system
 */

#ifndef _DISPLAY_H_
#define _DISPLAY_H_

#include <zephyr/device.h>
#include <stdint.h>
#include <stdbool.h>

/* Application states for display */
enum app_state_display {
	DISPLAY_STATE_PASSIVE,
	DISPLAY_STATE_STARTING,  /* New state for countdown before active */
	DISPLAY_STATE_ACTIVE,
	DISPLAY_STATE_ALARM,
	DISPLAY_STATE_MUTE,
	DISPLAY_STATE_INIT
};

/**
 * @brief Initialize display module
 * @return 0 on success, negative errno on error
 */
int display_init(void);

/**
 * @brief Check if display is available
 * @return true if display is ready, false otherwise
 */
bool display_is_available(void);

/**
 * @brief Update display to show current mode
 * @param state Current application state
 * @param hour Current hour (for time display)
 * @param minute Current minute (for time display)
 * @param time_valid Whether time is valid
 */
void display_update_mode(enum app_state_display state, int hour, int minute, bool time_valid);

/**
 * @brief Update display countdown for STARTING state
 * @param seconds_remaining Countdown seconds remaining (20...0)
 * @param hour Current hour
 * @param minute Current minute
 * @param time_valid Whether time is valid
 */
void display_update_countdown(int seconds_remaining, int hour, int minute, bool time_valid);

/**
 * @brief Clear entire display to black
 */
void display_clear_screen(void);

#endif /* _DISPLAY_H_ */
