/*
 * Display Module Implementation
 * Provides display functions for M5StickC Plus alarm system
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <stdio.h>
#include "display.h"

LOG_MODULE_REGISTER(display, LOG_LEVEL_INF);

/* Display device */
static const struct device *display_dev = NULL;
static bool display_available = false;

/* Simple 5x7 font for minimal RAM usage */
static const uint8_t font_5x7[][5] = {
	{0x7E, 0x11, 0x11, 0x11, 0x7E}, // A = 0
	{0x7F, 0x49, 0x49, 0x49, 0x36}, // B = 1
	{0x3E, 0x41, 0x41, 0x41, 0x22}, // C = 2
	{0x7F, 0x41, 0x41, 0x22, 0x1C}, // D = 3
	{0x7F, 0x49, 0x49, 0x49, 0x41}, // E = 4
	{0x7F, 0x09, 0x09, 0x09, 0x01}, // F = 5
	{0x3E, 0x41, 0x49, 0x49, 0x7A}, // G = 6
	{0x7F, 0x08, 0x08, 0x08, 0x7F}, // H = 7
	{0x00, 0x41, 0x7F, 0x41, 0x00}, // I = 8
	{0x20, 0x40, 0x41, 0x3F, 0x01}, // J = 9
	{0x7F, 0x08, 0x14, 0x22, 0x41}, // K = 10
	{0x7F, 0x40, 0x40, 0x40, 0x40}, // L = 11
	{0x7F, 0x02, 0x04, 0x02, 0x7F}, // M = 12
	{0x7F, 0x04, 0x08, 0x10, 0x7F}, // N = 13
	{0x3E, 0x41, 0x41, 0x41, 0x3E}, // O = 14
	{0x7F, 0x09, 0x09, 0x09, 0x06}, // P = 15
	{0x3E, 0x41, 0x51, 0x21, 0x5E}, // Q = 16
	{0x7F, 0x09, 0x19, 0x29, 0x46}, // R = 17
	{0x46, 0x49, 0x49, 0x49, 0x31}, // S = 18
	{0x01, 0x01, 0x7F, 0x01, 0x01}, // T = 19
	{0x3F, 0x40, 0x40, 0x40, 0x3F}, // U = 20
	{0x1F, 0x20, 0x40, 0x20, 0x1F}, // V = 21
	{0x3F, 0x40, 0x38, 0x40, 0x3F}, // W = 22
	{0x63, 0x14, 0x08, 0x14, 0x63}, // X = 23
	{0x07, 0x08, 0x70, 0x08, 0x07}, // Y = 24
	{0x61, 0x51, 0x49, 0x45, 0x43}, // Z = 25
	{0x00, 0x00, 0x00, 0x00, 0x00}, // (space) = 26
	{0x00, 0x36, 0x36, 0x00, 0x00}, // : = 27
	{0x3E, 0x51, 0x49, 0x45, 0x3E}, // 0 = 28
	{0x00, 0x42, 0x7F, 0x40, 0x00}, // 1 = 29
	{0x62, 0x51, 0x49, 0x49, 0x46}, // 2 = 30
	{0x22, 0x41, 0x49, 0x49, 0x36}, // 3 = 31
	{0x18, 0x14, 0x12, 0x7F, 0x10}, // 4 = 32
	{0x27, 0x45, 0x45, 0x45, 0x39}, // 5 = 33
	{0x3C, 0x4A, 0x49, 0x49, 0x30}, // 6 = 34
	{0x01, 0x71, 0x09, 0x05, 0x03}, // 7 = 35
	{0x36, 0x49, 0x49, 0x49, 0x36}, // 8 = 36
	{0x06, 0x49, 0x49, 0x29, 0x1E}, // 9 = 37
	{0x00, 0x60, 0x60, 0x00, 0x00}, // - = 38
};

/* Shared framebuffer (135 wide x 60 tall = 8100 pixels * 2 bytes = 16200 bytes) */
static uint16_t display_fb[135 * 60];

/* RGB565 colors - byte-swapped format for ST7789V display */
#define COLOR_WHITE  0xFFFF
#define COLOR_RED    0x00F8  /* Red: byte-swapped 0xF800 -> 0x00F8 */
#define COLOR_BLUE   0x1F00  /* Blue: byte-swapped 0x001F -> 0x1F00 */
#define COLOR_GRAY   0x7BEF
#define COLOR_GREEN  0xE007  /* Green: byte-swapped 0x07E0 -> 0xE007 */
#define COLOR_YELLOW 0xE0FF  /* Yellow: byte-swapped 0xFFE0 -> 0xE0FF */
#define COLOR_ORANGE 0x20FD  /* Orange: byte-swapped 0xFD20 -> 0x20FD */

/* Helper function to get font index for character */
static int get_font_index(char c)
{
	if (c >= 'A' && c <= 'Z') {
		return c - 'A';
	} else if (c >= 'a' && c <= 'z') {
		return c - 'a';  /* Treat lowercase as uppercase */
	} else if (c == ' ') {
		return 26;
	} else if (c == ':') {
		return 27;
	} else if (c >= '0' && c <= '9') {
		return 28 + (c - '0');
	} else if (c == '-') {
		return 38;
	}
	return 26; /* Space for unknown chars */
}

/* Draw a character at position using RGB565 with optional scaling */
static void draw_char(uint16_t *buffer, int x, int y, char c, uint16_t color,
                      int buf_width, int buf_height, int scale)
{
	int idx = get_font_index(c);

	for (int col = 0; col < 5; col++) {
		uint8_t data = font_5x7[idx][col];
		for (int row = 0; row < 7; row++) {
			if (data & (1 << row)) {
				for (int sy = 0; sy < scale; sy++) {
					for (int sx = 0; sx < scale; sx++) {
						int px = x + (col * scale) + sx;
						int py = y + (row * scale) + sy;
						if (px >= 0 && px < buf_width && py >= 0 && py < buf_height) {
							buffer[py * buf_width + px] = color;
						}
					}
				}
			}
		}
	}
}

/* Draw string at position with scaling */
static void draw_string(uint16_t *buffer, int x, int y, const char *str,
                       uint16_t color, int buf_width, int buf_height, int scale)
{
	int offset = 0;
	while (*str) {
		draw_char(buffer, x + offset, y, *str, color, buf_width, buf_height, scale);
		offset += (6 * scale); /* 5 pixels + 1 space */
		str++;
	}
}

/* Draw a filled rectangle */
static void draw_rect(uint16_t *buffer, int x, int y, int width, int height,
                     uint16_t color, int buf_width, int buf_height)
{
	for (int row = 0; row < height; row++) {
		for (int col = 0; col < width; col++) {
			int px = x + col;
			int py = y + row;
			if (px >= 0 && px < buf_width && py >= 0 && py < buf_height) {
				buffer[py * buf_width + px] = color;
			}
		}
	}
}

int display_init(void)
{
	display_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
	if (!device_is_ready(display_dev)) {
		LOG_ERR("Display device not ready");
		display_available = false;
		return -ENODEV;
	}

	/* Turn off display blanking to make display visible */
	display_blanking_off(display_dev);

	display_available = true;
	LOG_INF("Display initialized successfully");
	return 0;
}

bool display_is_available(void)
{
	return display_available;
}

void display_clear_screen(void)
{
	if (!display_available || display_dev == NULL) {
		return;
	}

	memset(display_fb, 0, sizeof(display_fb));

	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(display_fb),
		.width = 135,
		.height = 60,
		.pitch = 135,
	};

	/* Clear display in 4 strips */
	for (int y = 0; y < 240; y += 60) {
		display_write(display_dev, 0, y, &desc, display_fb);
	}
}

void display_update_mode(enum app_state_display state, int hour, int minute, bool time_valid)
{
	if (!display_available || display_dev == NULL) {
		LOG_ERR("Display not available: display_available=%d, display_dev=%p", display_available, display_dev);
		return;
	}

	char mode_text[32];
	char time_text[16];

	if (time_valid) {
		snprintf(time_text, sizeof(time_text), "%02d:%02d", hour, minute);
	} else {
		snprintf(time_text, sizeof(time_text), "--:--");
	}

	LOG_INF("Updating display: state=%d, time=%s", state, time_text);

	/* Prepare display text based on state */
	uint16_t block_color;
	switch (state) {
	case DISPLAY_STATE_PASSIVE:
		snprintf(mode_text, sizeof(mode_text), "PASSIVE");
		block_color = COLOR_GRAY;
		break;
	case DISPLAY_STATE_STARTING:
		snprintf(mode_text, sizeof(mode_text), "START");
		block_color = COLOR_ORANGE;
		break;
	case DISPLAY_STATE_ACTIVE:
		snprintf(mode_text, sizeof(mode_text), "ACTIVE");
		block_color = COLOR_GREEN;
		break;
	case DISPLAY_STATE_ALARM:
		snprintf(mode_text, sizeof(mode_text), "ALARM");
		block_color = COLOR_RED;
		break;
	case DISPLAY_STATE_MUTE:
		snprintf(mode_text, sizeof(mode_text), "MUTE");
		block_color = COLOR_GRAY;
		break;
	case DISPLAY_STATE_INIT:
		snprintf(mode_text, sizeof(mode_text), "INIT");
		block_color = COLOR_BLUE;
		break;
	default:
		snprintf(mode_text, sizeof(mode_text), "UNKNOWN");
		block_color = COLOR_GRAY;
		break;
	}

	/* Clear buffer to black */
	memset(display_fb, 0, sizeof(display_fb));

	/* Draw mode text (3x scale, centered) */
	int mode_len = strlen(mode_text);
	int mode_width = mode_len * 6 * 3;
	int mode_x = (135 - mode_width) / 2;
	draw_string(display_fb, mode_x, 1, mode_text, COLOR_WHITE, 135, 60, 3);

	/* Draw time (2x scale, centered) */
	int time_len = strlen(time_text);
	int time_width = time_len * 6 * 2;
	int time_x = (135 - time_width) / 2;
	draw_string(display_fb, time_x, 24, time_text, COLOR_WHITE, 135, 60, 2);

	/* Draw status bar at bottom (20 pixels tall, pushed down to avoid overlap) */
	draw_rect(display_fb, 0, 40, 135, 20, block_color, 135, 60);

	/* Write to display */
	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(display_fb),
		.width = 135,
		.height = 60,
		.pitch = 135,
	};

	int ret = display_write(display_dev, 0, 0, &desc, display_fb);
	if (ret != 0) {
		LOG_ERR("Display write failed: %d", ret);
	} else {
		LOG_INF("Display updated successfully: %s %s", mode_text, time_text);
	}
}

void display_update_countdown(int seconds_remaining, int hour, int minute, bool time_valid)
{
	if (!display_available || display_dev == NULL) {
		return;
	}

	char mode_text[32];
	char time_text[16];
	char countdown_text[8];

	/* Format texts */
	snprintf(mode_text, sizeof(mode_text), "START");

	if (time_valid) {
		snprintf(time_text, sizeof(time_text), "%02d:%02d", hour, minute);
	} else {
		snprintf(time_text, sizeof(time_text), "--:--");
	}

	snprintf(countdown_text, sizeof(countdown_text), "%d", seconds_remaining);

	/* Clear buffer to black */
	memset(display_fb, 0, sizeof(display_fb));

	/* Draw mode text (3x scale, centered at top) */
	int mode_len = strlen(mode_text);
	int mode_width = mode_len * 6 * 3;
	int mode_x = (135 - mode_width) / 2;
	draw_string(display_fb, mode_x, 1, mode_text, COLOR_WHITE, 135, 60, 3);

	/* Draw time (2x scale, centered) */
	int time_len = strlen(time_text);
	int time_width = time_len * 6 * 2;
	int time_x = (135 - time_width) / 2;
	draw_string(display_fb, time_x, 24, time_text, COLOR_WHITE, 135, 60, 2);

	/* Draw orange status bar (20 pixels tall) */
	draw_rect(display_fb, 0, 40, 135, 20, COLOR_ORANGE, 135, 60);

	/* Draw countdown seconds (2x scale, centered, BELOW color block) */
	int countdown_len = strlen(countdown_text);
	int countdown_width = countdown_len * 6 * 2;
	int countdown_x = (135 - countdown_width) / 2;
	draw_string(display_fb, countdown_x, 46, countdown_text, COLOR_YELLOW, 135, 60, 2);

	/* Write to display */
	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(display_fb),
		.width = 135,
		.height = 60,
		.pitch = 135,
	};

	int ret = display_write(display_dev, 0, 0, &desc, display_fb);
	if (ret != 0) {
		LOG_ERR("Display write failed: %d", ret);
	}
}
