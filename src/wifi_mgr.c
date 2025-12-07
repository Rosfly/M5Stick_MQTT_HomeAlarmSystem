/*
 * WiFi Manager Implementation
 */

#include "wifi_mgr.h"
#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <string.h>

LOG_MODULE_REGISTER(wifi_mgr, LOG_LEVEL_INF);

#define WIFI_SSID_MAX_LEN 32
#define WIFI_PSK_MAX_LEN 64
#define WIFI_SETTINGS_KEY "wifi"
#define WIFI_RETRY_INTERVAL_MS 10000  /* 10 seconds */
#define XOR_KEY 0xA5  /* Simple obfuscation key */

/* WiFi credentials structure */
struct wifi_credentials {
	char ssid[WIFI_SSID_MAX_LEN + 1];
	char psk[WIFI_PSK_MAX_LEN + 1];
	bool valid;
};

/* WiFi manager state */
static struct {
	struct wifi_credentials creds;
	bool connected;
	struct net_mgmt_event_callback wifi_cb;
	struct net_mgmt_event_callback ipv4_cb;
	struct k_work_delayable monitor_work;
	const char *status_str;
	bool connection_in_progress;  /* Prevent concurrent connection attempts */
	int64_t disconnect_time;      /* Timestamp of last disconnect for grace period */
	int64_t connection_start_time; /* Timestamp when connection attempt started */
	bool stopped;                 /* Flag to stop background monitoring */
} wifi_mgr_state = {
	.connected = false,
	.status_str = "Not initialized",
	.connection_in_progress = false,
	.disconnect_time = 0,
	.connection_start_time = 0,
	.stopped = false
};

/* Forward declarations */
static void wifi_monitor_work_handler(struct k_work *work);
static int wifi_connect(void);
static void wifi_mgmt_event_handler(struct net_mgmt_event_callback *cb,
				    uint64_t mgmt_event, struct net_if *iface);
static void ipv4_mgmt_event_handler(struct net_mgmt_event_callback *cb,
				    uint64_t mgmt_event, struct net_if *iface);

/* XOR-based obfuscation (simple, not cryptographic) */
static void obfuscate_data(uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		data[i] ^= XOR_KEY;
	}
}

/* Settings subsystem handlers */
static int wifi_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;
	int rc;

	if (settings_name_steq(name, "creds", &next) && !next) {
		if (len != sizeof(struct wifi_credentials)) {
			LOG_ERR("Invalid credentials size in settings");
			return -EINVAL;
		}

		rc = read_cb(cb_arg, &wifi_mgr_state.creds, sizeof(struct wifi_credentials));
		if (rc < 0) {
			LOG_ERR("Failed to read credentials from settings");
			return rc;
		}

		/* Deobfuscate credentials */
		obfuscate_data((uint8_t *)wifi_mgr_state.creds.ssid, WIFI_SSID_MAX_LEN + 1);
		obfuscate_data((uint8_t *)wifi_mgr_state.creds.psk, WIFI_PSK_MAX_LEN + 1);

		if (wifi_mgr_state.creds.valid) {
			LOG_INF("WiFi credentials loaded from NVS");
		}

		return 0;
	}

	return -ENOENT;
}

static struct settings_handler wifi_settings = {
	.name = WIFI_SETTINGS_KEY,
	.h_set = wifi_settings_set,
};

/* WiFi event handler */
static void wifi_mgmt_event_handler(struct net_mgmt_event_callback *cb,
				    uint64_t mgmt_event, struct net_if *iface)
{
	switch (mgmt_event) {
	case NET_EVENT_WIFI_CONNECT_RESULT: {
		const struct wifi_status *status = (const struct wifi_status *)cb->info;

		/* Clear connection in progress flag */
		wifi_mgr_state.connection_in_progress = false;

		if (status && status->status) {
			LOG_ERR("*** WiFi CONNECTION FAILED ***");
			LOG_ERR("Status code: %d (conn_status: %d)", status->status, status->conn_status);
			LOG_ERR("Possible reasons:");
			LOG_ERR("  - Wrong password");
			LOG_ERR("  - SSID not found");
			LOG_ERR("  - Weak signal");
			LOG_ERR("  - AP rejected connection");
			wifi_mgr_state.status_str = "Connection failed";
		} else {
			LOG_INF("WiFi connected to AP successfully");
			wifi_mgr_state.status_str = "Connected, waiting for IP";
		}
		break;
	}

	case NET_EVENT_WIFI_DISCONNECT_RESULT: {
		const struct wifi_status *status = (const struct wifi_status *)cb->info;

		if (status) {
			LOG_WRN("WiFi disconnected. Reason code: %d (disconn_reason: %d)",
				status->status, status->disconn_reason);

			if (status->disconn_reason == WIFI_REASON_DISCONN_USER_REQUEST) {
				wifi_mgr_state.status_str = "Disconnected (user)";
				LOG_INF("Disconnected by user request");
			} else if (status->disconn_reason == WIFI_REASON_DISCONN_AP_LEAVING) {
				wifi_mgr_state.status_str = "AP left/rebooted";
				LOG_WRN("AP is leaving or was rebooted");
			} else {
				wifi_mgr_state.status_str = "Disconnected";
			}
		} else {
			LOG_WRN("WiFi disconnected (no status info)");
			wifi_mgr_state.status_str = "Disconnected";
		}

		wifi_mgr_state.connected = false;
		wifi_mgr_state.disconnect_time = k_uptime_get();

		/* Schedule reconnection attempt with longer delay to allow cleanup */
		k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(WIFI_RETRY_INTERVAL_MS * 2));
		break;
	}

	case NET_EVENT_WIFI_SCAN_RESULT: {
		const struct wifi_scan_result *entry = (const struct wifi_scan_result *)cb->info;

		if (entry->ssid_length) {
			LOG_INF("WiFi scan result: %-32s Channel: %d RSSI: %d Security: %s",
				entry->ssid, entry->channel, entry->rssi,
				(entry->security == WIFI_SECURITY_TYPE_NONE) ? "Open" :
				(entry->security == WIFI_SECURITY_TYPE_PSK) ? "WPA2-PSK" :
				(entry->security == WIFI_SECURITY_TYPE_PSK_SHA256) ? "WPA2-PSK-SHA256" :
				(entry->security == WIFI_SECURITY_TYPE_SAE) ? "WPA3-SAE" : "Unknown");
		}
		break;
	}

	case NET_EVENT_WIFI_SCAN_DONE:
		LOG_INF("WiFi scan completed");
		break;

	default:
		break;
	}
}

/* IPv4 event handler */
static void ipv4_mgmt_event_handler(struct net_mgmt_event_callback *cb,
				    uint64_t mgmt_event, struct net_if *iface)
{
	if (mgmt_event == NET_EVENT_IPV4_ADDR_ADD && iface->config.ip.ipv4) {
		char buf[NET_IPV4_ADDR_LEN];

		for (int i = 0; i < NET_IF_MAX_IPV4_ADDR; i++) {
			struct net_if_addr *if_addr = &iface->config.ip.ipv4->unicast[i].ipv4;

			if (if_addr->addr_type == NET_ADDR_DHCP && if_addr->is_used) {
				net_addr_ntop(AF_INET, &if_addr->address.in_addr, buf, sizeof(buf));
				LOG_INF("WiFi connected, IP address: %s", buf);
				wifi_mgr_state.connected = true;
				wifi_mgr_state.status_str = "Connected";
				return;
			}
		}
	}
}

/* Attempt WiFi connection */
static int wifi_connect(void)
{
	struct net_if *iface = net_if_get_default();
	struct wifi_connect_req_params params = {0};

	if (!iface) {
		LOG_ERR("No default network interface");
		wifi_mgr_state.status_str = "No network interface";
		return -ENODEV;
	}

	if (!wifi_mgr_state.creds.valid) {
		LOG_WRN("No WiFi credentials stored");
		wifi_mgr_state.status_str = "No credentials stored";
		return -EINVAL;
	}

	/* Prevent concurrent connection attempts */
	if (wifi_mgr_state.connection_in_progress) {
		LOG_DBG("Connection already in progress, skipping");
		return -EALREADY;
	}

	params.ssid = wifi_mgr_state.creds.ssid;
	params.ssid_length = strlen(wifi_mgr_state.creds.ssid);
	params.psk = wifi_mgr_state.creds.psk;
	params.psk_length = strlen(wifi_mgr_state.creds.psk);
	params.channel = WIFI_CHANNEL_ANY;
	params.security = WIFI_SECURITY_TYPE_PSK;
	params.band = WIFI_FREQ_BAND_2_4_GHZ;
	params.mfp = WIFI_MFP_OPTIONAL;

	LOG_INF("Connecting to WiFi SSID: %s (channel=%d, band=%d, security=%d)",
		params.ssid, params.channel, params.band, params.security);
	wifi_mgr_state.status_str = "Connecting...";
	wifi_mgr_state.connection_in_progress = true;
	wifi_mgr_state.connection_start_time = k_uptime_get();

	int ret = net_mgmt(NET_REQUEST_WIFI_CONNECT, iface, &params, sizeof(params));

	if (ret < 0) {
		LOG_ERR("WiFi connection request failed: %d (%s)", ret,
			ret == -EALREADY ? "Already connected" :
			ret == -EINVAL ? "Invalid parameters" :
			ret == -ENODEV ? "No device" :
			ret == -EBUSY ? "Device busy" :
			ret == -ETIMEDOUT ? "Timeout" : "Unknown error");
		wifi_mgr_state.connection_in_progress = false;  /* Clear flag on immediate error */

		if (ret == -EALREADY) {
			wifi_mgr_state.status_str = "Already connected";
		} else if (ret == -EINVAL) {
			wifi_mgr_state.status_str = "Invalid credentials";
		} else {
			wifi_mgr_state.status_str = "Connection failed";
		}
	}

	return ret;
}

/* Periodic monitor work handler */
static void wifi_monitor_work_handler(struct k_work *work)
{
	/* Check if manager was stopped (entering passive mode) */
	if (wifi_mgr_state.stopped) {
		LOG_INF("WiFi monitor work handler: manager stopped, exiting");
		return;  /* Don't reschedule */
	}

	if (!wifi_mgr_state.connected) {
		/* Only print status every 3rd attempt to reduce log spam */
		static uint8_t retry_count = 0;
		if (retry_count % 3 == 0) {
			printk("WiFi Status: %s (retry %u)\n", wifi_mgr_state.status_str, retry_count);
		}
		retry_count++;

		/* Wait at least 5 seconds after disconnect before attempting reconnect */
		/* This gives time for MQTT socket close and network stack cleanup */
		int64_t time_since_disconnect = k_uptime_get() - wifi_mgr_state.disconnect_time;
		if (wifi_mgr_state.disconnect_time > 0 && time_since_disconnect < 5000) {
			LOG_DBG("Waiting for cleanup grace period (%lld ms elapsed, need 5000 ms)",
				time_since_disconnect);
			/* Reschedule to check again */
			k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(1000));
			return;
		}

		/* Check for stuck connection attempts (timeout after 30 seconds) */
		if (wifi_mgr_state.connection_in_progress) {
			int64_t time_in_progress = k_uptime_get() - wifi_mgr_state.connection_start_time;
			if (time_in_progress > 30000) {
				LOG_ERR("WiFi connection attempt timeout after %lld ms - resetting state",
					time_in_progress);
				wifi_mgr_state.connection_in_progress = false;
				wifi_mgr_state.status_str = "Connection timeout";
			}
		}

		/* Retry connection if we have credentials, not already attempting, and truly disconnected */
		if (wifi_mgr_state.creds.valid && !wifi_mgr_state.connection_in_progress && !wifi_mgr_state.connected) {
			LOG_INF("Attempting WiFi reconnection (retry %u)", retry_count);
			int ret = wifi_connect();
			if (ret == -EALREADY) {
				/* Already connecting, this is fine */
				LOG_DBG("Connection attempt already in progress");
			} else if (ret < 0) {
				LOG_ERR("WiFi connect request failed: %d", ret);
			} else {
				LOG_INF("WiFi connect request submitted successfully");
			}
		}

		/* Always reschedule for indefinite retries */
		k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(WIFI_RETRY_INTERVAL_MS));
	} else {
		/* Still schedule periodic health checks even when connected */
		k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(WIFI_RETRY_INTERVAL_MS * 3));
	}
}

/* Public API Implementation */

int wifi_mgr_init(void)
{
	int ret;

	LOG_INF("Initializing WiFi manager");

	/* Initialize settings subsystem */
	ret = settings_subsys_init();
	if (ret) {
		LOG_ERR("Settings subsystem init failed: %d", ret);
		return ret;
	}

	/* Register settings handler */
	ret = settings_register(&wifi_settings);
	if (ret) {
		LOG_ERR("Failed to register settings handler: %d", ret);
		return ret;
	}

	/* Load settings (will call our settings_set callback) */
	ret = settings_load();
	if (ret) {
		LOG_ERR("Failed to load settings: %d", ret);
		return ret;
	}

	/* Initialize monitor work */
	k_work_init_delayable(&wifi_mgr_state.monitor_work, wifi_monitor_work_handler);

	/* Register WiFi event callbacks */
	net_mgmt_init_event_callback(&wifi_mgr_state.wifi_cb,
				     wifi_mgmt_event_handler,
				     NET_EVENT_WIFI_CONNECT_RESULT |
				     NET_EVENT_WIFI_DISCONNECT_RESULT |
				     NET_EVENT_WIFI_SCAN_RESULT |
				     NET_EVENT_WIFI_SCAN_DONE);
	net_mgmt_add_event_callback(&wifi_mgr_state.wifi_cb);

	/* Register IPv4 event callbacks */
	net_mgmt_init_event_callback(&wifi_mgr_state.ipv4_cb,
				     ipv4_mgmt_event_handler,
				     NET_EVENT_IPV4_ADDR_ADD);
	net_mgmt_add_event_callback(&wifi_mgr_state.ipv4_cb);

	/* Attempt initial connection if we have credentials */
	if (wifi_mgr_state.creds.valid) {
		LOG_INF("Attempting auto-connect with stored credentials");
		wifi_connect();
	} else {
		LOG_INF("No stored credentials. Use custom WiFi shell commands:");
		LOG_INF("  wifi scan         - Scan for networks");
		LOG_INF("  wifi connect <ssid> <password> - Connect and save credentials");
		LOG_INF("  wifi status       - Show connection status");
		LOG_INF("  wifi disconnect   - Disconnect from network");
		LOG_INF("  wifi forget       - Clear saved credentials");
		wifi_mgr_state.status_str = "Not configured";
	}

	/* Start periodic monitoring */
	k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(WIFI_RETRY_INTERVAL_MS));

	LOG_INF("WiFi manager initialized");
	return 0;
}

int wifi_mgr_save_credentials(const char *ssid, const char *psk)
{
	int ret;

	if (!ssid || !psk) {
		return -EINVAL;
	}

	if (strlen(ssid) > WIFI_SSID_MAX_LEN || strlen(psk) > WIFI_PSK_MAX_LEN) {
		LOG_ERR("SSID or PSK too long");
		return -EINVAL;
	}

	/* Prepare credentials structure */
	struct wifi_credentials creds = {0};
	strncpy(creds.ssid, ssid, WIFI_SSID_MAX_LEN);
	strncpy(creds.psk, psk, WIFI_PSK_MAX_LEN);
	creds.valid = true;

	/* Obfuscate before storing */
	obfuscate_data((uint8_t *)creds.ssid, WIFI_SSID_MAX_LEN + 1);
	obfuscate_data((uint8_t *)creds.psk, WIFI_PSK_MAX_LEN + 1);

	/* Save to settings */
	ret = settings_save_one(WIFI_SETTINGS_KEY "/creds", &creds, sizeof(creds));
	if (ret) {
		LOG_ERR("Failed to save credentials: %d", ret);
		return ret;
	}

	/* Update runtime state (deobfuscate for use) */
	wifi_mgr_state.creds = creds;
	obfuscate_data((uint8_t *)wifi_mgr_state.creds.ssid, WIFI_SSID_MAX_LEN + 1);
	obfuscate_data((uint8_t *)wifi_mgr_state.creds.psk, WIFI_PSK_MAX_LEN + 1);

	LOG_INF("WiFi credentials saved to NVS");
	return 0;
}

bool wifi_mgr_is_connected(void)
{
	return wifi_mgr_state.connected;
}

const char *wifi_mgr_get_status(void)
{
	return wifi_mgr_state.status_str;
}

/* Shell command handlers */

static int cmd_wifi_scan(const struct shell *sh, size_t argc, char *argv[])
{
	struct net_if *iface = net_if_get_default();
	int ret;

	if (!iface) {
		shell_error(sh, "No default network interface");
		return -ENODEV;
	}

	shell_print(sh, "Initiating WiFi scan...");

	ret = net_mgmt(NET_REQUEST_WIFI_SCAN, iface, NULL, 0);
	if (ret) {
		shell_error(sh, "WiFi scan request failed: %d", ret);
		return ret;
	}

	shell_print(sh, "Scan requested. Results will appear in logs.");
	shell_print(sh, "Wait a few seconds, then use 'wifi connect <ssid> <password>'");

	return 0;
}

static int cmd_wifi_connect(const struct shell *sh, size_t argc, char *argv[])
{
	int ret;

	if (argc < 3) {
		shell_error(sh, "Usage: wifi connect <ssid> <password>");
		return -EINVAL;
	}

	const char *ssid = argv[1];
	const char *psk = argv[2];

	shell_print(sh, "Connecting to WiFi network: %s", ssid);

	/* Save credentials to NVS */
	ret = wifi_mgr_save_credentials(ssid, psk);
	if (ret) {
		shell_error(sh, "Failed to save credentials: %d", ret);
		return ret;
	}

	/* Attempt connection */
	ret = wifi_connect();
	if (ret && ret != -EALREADY) {
		shell_error(sh, "WiFi connection failed: %d", ret);
		return ret;
	}

	shell_print(sh, "Connection initiated. Check logs for status.");
	shell_print(sh, "Use 'wifi status' to check connection state.");

	return 0;
}

static int cmd_wifi_disconnect(const struct shell *sh, size_t argc, char *argv[])
{
	struct net_if *iface = net_if_get_default();
	int ret;

	if (!iface) {
		shell_error(sh, "No default network interface");
		return -ENODEV;
	}

	shell_print(sh, "Disconnecting from WiFi...");

	ret = net_mgmt(NET_REQUEST_WIFI_DISCONNECT, iface, NULL, 0);
	if (ret) {
		shell_error(sh, "WiFi disconnect failed: %d", ret);
		return ret;
	}

	wifi_mgr_state.connected = false;
	wifi_mgr_state.status_str = "Disconnected";

	shell_print(sh, "Disconnected successfully");
	return 0;
}

static int cmd_wifi_status(const struct shell *sh, size_t argc, char *argv[])
{
	struct net_if *iface = net_if_get_default();

	shell_print(sh, "WiFi Status: %s", wifi_mgr_get_status());
	shell_print(sh, "Connected: %s", wifi_mgr_is_connected() ? "Yes" : "No");

	if (wifi_mgr_state.creds.valid) {
		shell_print(sh, "Configured SSID: %s", wifi_mgr_state.creds.ssid);
	} else {
		shell_print(sh, "No credentials configured");
	}

	if (wifi_mgr_is_connected() && iface && iface->config.ip.ipv4) {
		/* Print IP address if connected */
		char buf[NET_IPV4_ADDR_LEN];
		for (int i = 0; i < NET_IF_MAX_IPV4_ADDR; i++) {
			struct net_if_addr *if_addr = &iface->config.ip.ipv4->unicast[i].ipv4;
			if (if_addr->is_used) {
				net_addr_ntop(AF_INET, &if_addr->address.in_addr, buf, sizeof(buf));
				shell_print(sh, "IP Address: %s", buf);
			}
		}
	}

	return 0;
}

static int cmd_wifi_forget(const struct shell *sh, size_t argc, char *argv[])
{
	int ret;

	shell_print(sh, "Forgetting WiFi credentials...");

	/* Clear credentials */
	struct wifi_credentials creds = {0};
	creds.valid = false;

	ret = settings_save_one(WIFI_SETTINGS_KEY "/creds", &creds, sizeof(creds));
	if (ret) {
		shell_error(sh, "Failed to clear credentials: %d", ret);
		return ret;
	}

	wifi_mgr_state.creds.valid = false;
	memset(&wifi_mgr_state.creds, 0, sizeof(wifi_mgr_state.creds));

	shell_print(sh, "WiFi credentials cleared from NVS");
	shell_print(sh, "Device will not auto-connect on next boot");

	return 0;
}

int wifi_mgr_stop(void)
{
	struct net_if *iface = net_if_get_first_wifi();

	if (!iface) {
		LOG_ERR("No WiFi interface found");
		return -ENODEV;
	}

	/* Set stopped flag FIRST to prevent work handler from rescheduling */
	wifi_mgr_state.stopped = true;

	/* Cancel background monitoring work */
	k_work_cancel_delayable(&wifi_mgr_state.monitor_work);
	LOG_INF("WiFi manager background monitoring stopped");

	/* Disconnect if currently connected or connecting */
	if (wifi_mgr_state.connected || wifi_mgr_state.connection_in_progress) {
		int ret = net_mgmt(NET_REQUEST_WIFI_DISCONNECT, iface, NULL, 0);
		if (ret) {
			LOG_WRN("WiFi disconnect request failed: %d", ret);
		} else {
			LOG_INF("WiFi disconnect requested");
		}

		/* Update state */
		wifi_mgr_state.connected = false;
		wifi_mgr_state.connection_in_progress = false;
	} else {
		LOG_INF("WiFi already disconnected");
	}

	return 0;
}

int wifi_mgr_restart(void)
{
	LOG_INF("Restarting WiFi manager background monitoring");

	/* Clear stopped flag to allow work handler to run */
	wifi_mgr_state.stopped = false;

	/* Restart background monitoring work */
	k_work_reschedule(&wifi_mgr_state.monitor_work, K_MSEC(WIFI_RETRY_INTERVAL_MS));

	return 0;
}

/* Define shell commands */
SHELL_STATIC_SUBCMD_SET_CREATE(wifi_cmds,
	SHELL_CMD(scan, NULL, "Scan for WiFi networks", cmd_wifi_scan),
	SHELL_CMD(connect, NULL, "Connect to WiFi: connect <ssid> <password>", cmd_wifi_connect),
	SHELL_CMD(disconnect, NULL, "Disconnect from WiFi", cmd_wifi_disconnect),
	SHELL_CMD(status, NULL, "Show WiFi connection status", cmd_wifi_status),
	SHELL_CMD(forget, NULL, "Clear saved WiFi credentials", cmd_wifi_forget),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(wifi, &wifi_cmds, "WiFi management commands", NULL);
