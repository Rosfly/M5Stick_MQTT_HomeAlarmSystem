/*
 * MQTT Client Manager Implementation
 */

#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/random/random.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>

#include "mqtt_client.h"

LOG_MODULE_REGISTER(mqtt_client, LOG_LEVEL_DBG);

/* MQTT Broker Configuration - from Kconfig */
#define MQTT_BROKER_HOSTNAME CONFIG_MQTT_BROKER_HOSTNAME
#define MQTT_BROKER_PORT     CONFIG_MQTT_BROKER_PORT

/* MQTT Client Configuration - from Kconfig */
#define MQTT_CLIENT_ID       CONFIG_MQTT_CLIENT_ID
#define MQTT_TOPIC_ALIVE     CONFIG_MQTT_TOPIC_PREFIX "/alive"
#define MQTT_TOPIC_STATUS    CONFIG_MQTT_TOPIC_PREFIX "/status"

/* Buffer sizes - from Kconfig, optimized for memory-constrained device */
#define MQTT_RX_BUFFER_SIZE  CONFIG_MQTT_RX_BUFFER_SIZE
#define MQTT_TX_BUFFER_SIZE  CONFIG_MQTT_TX_BUFFER_SIZE
#define MQTT_PAYLOAD_SIZE    CONFIG_MQTT_PAYLOAD_SIZE

/* Message queue configuration - from Kconfig */
#define MQTT_TX_QUEUE_SIZE      CONFIG_MQTT_TX_QUEUE_SIZE
#define MQTT_MAX_RETRIES        CONFIG_MQTT_MAX_RETRIES
#define MQTT_RETRY_DELAY_MS     CONFIG_MQTT_RETRY_DELAY_MS
#define MQTT_PUBACK_TIMEOUT_MS  CONFIG_MQTT_PUBACK_TIMEOUT_MS

/* Buffers for MQTT client */
static uint8_t rx_buffer[MQTT_RX_BUFFER_SIZE];
static uint8_t tx_buffer[MQTT_TX_BUFFER_SIZE];

/* MQTT Message Queue Structure */
struct mqtt_queued_message {
	char topic[64];
	char payload[MQTT_PAYLOAD_SIZE];
	uint16_t msg_id;
	uint8_t qos;
	uint8_t retain;
	uint8_t retries;
	int64_t send_time;        /* When message was sent (for PUBACK timeout) */
	int64_t next_retry_time;  /* When to retry (for exponential backoff) */
	bool awaiting_puback;     /* True if waiting for PUBACK */
	bool in_use;              /* True if queue slot is occupied */
};

/* Message queue array (simple fixed-size queue) */
static struct mqtt_queued_message msg_queue[MQTT_TX_QUEUE_SIZE];

/* Mutex for thread-safe queue access */
K_MUTEX_DEFINE(queue_mutex);

/* Work item for message transmission worker */
static void mqtt_tx_work_handler(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(mqtt_tx_work, mqtt_tx_work_handler);

/* Last Will and Testament structures */
static char lwt_message[MQTT_PAYLOAD_SIZE];
static struct mqtt_topic lwt_topic;
static struct mqtt_utf8 lwt_msg;

/* MQTT client context */
static struct mqtt_client client_ctx;

/* Broker address storage */
static struct sockaddr_storage broker;

/* Poll file descriptor */
static struct zsock_pollfd fds[1];
static int nfds;

/* Connection state */
static bool connected;
static bool initialized;

/* Forward declarations */
static void mqtt_evt_handler(struct mqtt_client *const client, const struct mqtt_evt *evt);
static int broker_init(void);
static void prepare_fds(struct mqtt_client *client);
static void clear_fds(void);
static int queue_message(const char *topic, const char *payload, uint8_t qos, uint8_t retain);
static int send_queued_message(struct mqtt_queued_message *msg);
static void process_message_queue(void);

/**
 * @brief MQTT event handler callback
 */
static void mqtt_evt_handler(struct mqtt_client *const client, const struct mqtt_evt *evt)
{
	switch (evt->type) {
	case MQTT_EVT_CONNACK:
		if (evt->result != 0) {
			LOG_ERR("MQTT connect failed: %d", evt->result);
			connected = false;
			break;
		}

		connected = true;
		LOG_INF("MQTT client connected to %s", MQTT_BROKER_HOSTNAME);
		break;

	case MQTT_EVT_DISCONNECT:
		LOG_WRN("MQTT client disconnected: %d", evt->result);
		connected = false;
		clear_fds();
		break;

	case MQTT_EVT_PUBACK:
		if (evt->result != 0) {
			LOG_ERR("MQTT PUBACK error: %d", evt->result);
			break;
		}

		/* Mark message as acknowledged in queue */
		k_mutex_lock(&queue_mutex, K_FOREVER);
		for (int i = 0; i < MQTT_TX_QUEUE_SIZE; i++) {
			if (msg_queue[i].in_use &&
			    msg_queue[i].msg_id == evt->param.puback.message_id) {
				LOG_INF("PUBACK received for msg_id %d (retry %d/%d)",
				        evt->param.puback.message_id,
				        msg_queue[i].retries, MQTT_MAX_RETRIES);
				/* Clear queue slot - message successfully delivered */
				msg_queue[i].in_use = false;
				msg_queue[i].awaiting_puback = false;
				break;
			}
		}
		k_mutex_unlock(&queue_mutex);
		break;

	case MQTT_EVT_PUBLISH:
		LOG_DBG("MQTT PUBLISH received (not expected in this app)");
		break;

	case MQTT_EVT_SUBACK:
		LOG_DBG("MQTT SUBACK received");
		break;

	case MQTT_EVT_PINGRESP:
		LOG_DBG("MQTT PINGRESP received");
		break;

	default:
		LOG_DBG("MQTT event type %d", evt->type);
		break;
	}
}

/**
 * @brief Prepare poll file descriptors
 */
static void prepare_fds(struct mqtt_client *client)
{
	if (client->transport.type == MQTT_TRANSPORT_NON_SECURE) {
		fds[0].fd = client->transport.tcp.sock;
	}

	fds[0].events = ZSOCK_POLLIN;
	nfds = 1;
}

/**
 * @brief Clear poll file descriptors
 */
static void clear_fds(void)
{
	nfds = 0;
}

/**
 * @brief Initialize broker address structure
 */
static int broker_init(void)
{
	int err;
	struct zsock_addrinfo *result;
	struct zsock_addrinfo hints = {
		.ai_family = AF_INET,
		.ai_socktype = SOCK_STREAM
	};

	LOG_INF("Resolving MQTT broker hostname: %s", MQTT_BROKER_HOSTNAME);

	err = zsock_getaddrinfo(MQTT_BROKER_HOSTNAME, NULL, &hints, &result);
	if (err) {
		LOG_ERR("getaddrinfo failed: %d", err);
		return -EIO;
	}

	if (result == NULL) {
		LOG_ERR("Address resolution failed");
		return -ENOENT;
	}

	/* IPv4 Address */
	struct sockaddr_in *broker4 = (struct sockaddr_in *)&broker;
	broker4->sin_family = AF_INET;
	broker4->sin_port = htons(MQTT_BROKER_PORT);
	broker4->sin_addr.s_addr = ((struct sockaddr_in *)result->ai_addr)->sin_addr.s_addr;

	zsock_freeaddrinfo(result);

	LOG_INF("MQTT broker resolved: %s:%d", MQTT_BROKER_HOSTNAME, MQTT_BROKER_PORT);

	return 0;
}

/**
 * @brief Initialize MQTT client manager
 */
int mqtt_mgr_init(void)
{
	if (initialized) {
		LOG_WRN("MQTT client already initialized");
		return 0;
	}

	/* Initialize MQTT client structure using Zephyr API */
	mqtt_client_init(&client_ctx);

	/* MQTT client configuration */
	client_ctx.broker = &broker;
	client_ctx.evt_cb = mqtt_evt_handler;
	client_ctx.client_id.utf8 = (uint8_t *)MQTT_CLIENT_ID;
	client_ctx.client_id.size = strlen(MQTT_CLIENT_ID);
	client_ctx.password = NULL;
	client_ctx.user_name = NULL;
	client_ctx.protocol_version = MQTT_VERSION_3_1_1;

	/* MQTT buffers */
	client_ctx.rx_buf = rx_buffer;
	client_ctx.rx_buf_size = sizeof(rx_buffer);
	client_ctx.tx_buf = tx_buffer;
	client_ctx.tx_buf_size = sizeof(tx_buffer);

	/* Transport configuration (non-secure) */
	client_ctx.transport.type = MQTT_TRANSPORT_NON_SECURE;

	/* Clean session */
	client_ctx.clean_session = 1;

	/* Configure Last Will and Testament (LWT) */
	snprintf(lwt_message, sizeof(lwt_message),
		 "{\"device_id\":\"%s\",\"status\":\"offline\",\"reason\":\"connection_lost\"}",
		 MQTT_CLIENT_ID);

	/* Setup LWT topic */
	lwt_topic.topic.utf8 = (uint8_t *)MQTT_TOPIC_STATUS;
	lwt_topic.topic.size = strlen(MQTT_TOPIC_STATUS);
	lwt_topic.qos = MQTT_QOS_1_AT_LEAST_ONCE;

	/* Setup LWT message */
	lwt_msg.utf8 = (uint8_t *)lwt_message;
	lwt_msg.size = strlen(lwt_message);

	/* Assign LWT to client context */
	client_ctx.will_topic = &lwt_topic;
	client_ctx.will_message = &lwt_msg;
	client_ctx.will_retain = 1;  /* Retain LWT message so subscribers always see last status */

	connected = false;
	initialized = true;

	LOG_INF("MQTT client initialized (client_id: %s)", MQTT_CLIENT_ID);
	LOG_INF("LWT configured: topic=%s, message=%s, retain=%d",
		MQTT_TOPIC_STATUS, lwt_message, client_ctx.will_retain);

	return 0;
}

/**
 * @brief Connect to MQTT broker
 */
int mqtt_mgr_connect(void)
{
	int err;

	if (!initialized) {
		LOG_ERR("MQTT client not initialized");
		return -EINVAL;
	}

	if (connected) {
		LOG_WRN("MQTT client already connected");
		return 0;
	}

	/* Resolve broker address */
	err = broker_init();
	if (err) {
		LOG_ERR("Failed to resolve broker address: %d", err);
		return err;
	}

	/* Connect to MQTT broker */
	LOG_INF("Connecting to MQTT broker %s:%d...", MQTT_BROKER_HOSTNAME, MQTT_BROKER_PORT);
	LOG_INF("LWT enabled: will_topic=%p, will_message=%p",
		client_ctx.will_topic, client_ctx.will_message);
	err = mqtt_connect(&client_ctx);
	if (err) {
		LOG_ERR("mqtt_connect failed: %d", err);
		return err;
	}

	/* Prepare file descriptors for polling */
	prepare_fds(&client_ctx);

	/* Wait for CONNACK with timeout */
	err = zsock_poll(fds, nfds, 5000);
	if (err < 0) {
		LOG_ERR("poll error: %d", errno);
		return -errno;
	}

	if (err == 0) {
		LOG_ERR("MQTT connection timeout");
		(void)mqtt_disconnect(&client_ctx, NULL);
		clear_fds();
		return -ETIMEDOUT;
	}

	/* Process CONNACK */
	err = mqtt_input(&client_ctx);
	if (err) {
		LOG_ERR("mqtt_input failed: %d", err);
		(void)mqtt_disconnect(&client_ctx, NULL);
		clear_fds();
		return err;
	}

	if (!connected) {
		LOG_ERR("MQTT connection failed (no CONNACK)");
		return -ECONNREFUSED;
	}

	LOG_INF("MQTT connection successful");

	/* Note: "Device online" status is published by caller (main.c) with timestamp */

	return 0;
}

/**
 * @brief Disconnect from MQTT broker
 */
int mqtt_mgr_disconnect(void)
{
	int err;

	if (!connected) {
		return 0;
	}

	LOG_INF("Disconnecting from MQTT broker...");

	/* Send MQTT DISCONNECT packet */
	err = mqtt_disconnect(&client_ctx, NULL);
	if (err) {
		LOG_ERR("mqtt_disconnect failed: %d", err);
	} else {
		LOG_INF("MQTT DISCONNECT packet queued");
	}

	/* Give time for DISCONNECT packet to be transmitted (critical to prevent LWT) */
	/* MQTT DISCONNECT is small (~2 bytes), should transmit quickly */
	k_msleep(200);
	LOG_INF("Waited for DISCONNECT packet transmission");

	/* Force close the socket to prevent crash on WiFi reconnect */
	if (client_ctx.transport.type == MQTT_TRANSPORT_NON_SECURE) {
		if (client_ctx.transport.tcp.sock >= 0) {
			LOG_INF("Shutting down and closing MQTT socket %d", client_ctx.transport.tcp.sock);

			/* Shutdown both directions to force immediate termination */
			zsock_shutdown(client_ctx.transport.tcp.sock, ZSOCK_SHUT_RDWR);

			/* Close the socket */
			zsock_close(client_ctx.transport.tcp.sock);
			client_ctx.transport.tcp.sock = -1;

			/* Give network stack time to fully release socket before WiFi reconnect */
			k_msleep(500);
			LOG_INF("MQTT socket closed and released");
		}
	}

	connected = false;
	clear_fds();

	/* Clear message queue on disconnect */
	k_mutex_lock(&queue_mutex, K_FOREVER);
	for (int i = 0; i < MQTT_TX_QUEUE_SIZE; i++) {
		msg_queue[i].in_use = false;
		msg_queue[i].awaiting_puback = false;
	}
	k_mutex_unlock(&queue_mutex);

	/* Cancel pending worker */
	k_work_cancel_delayable(&mqtt_tx_work);

	return err;
}

/**
 * @brief Check if MQTT client is connected
 */
bool mqtt_mgr_is_connected(void)
{
	return connected;
}

/**
 * @brief Queue a message for reliable transmission
 */
static int queue_message(const char *topic, const char *payload, uint8_t qos, uint8_t retain)
{
	int slot = -1;

	if (!topic || !payload) {
		return -EINVAL;
	}

	k_mutex_lock(&queue_mutex, K_FOREVER);

	/* Find free slot in queue */
	for (int i = 0; i < MQTT_TX_QUEUE_SIZE; i++) {
		if (!msg_queue[i].in_use) {
			slot = i;
			break;
		}
	}

	if (slot < 0) {
		k_mutex_unlock(&queue_mutex);
		LOG_ERR("MQTT TX queue full - message dropped!");
		return -ENOMEM;
	}

	/* Initialize message */
	struct mqtt_queued_message *msg = &msg_queue[slot];
	strncpy(msg->topic, topic, sizeof(msg->topic) - 1);
	msg->topic[sizeof(msg->topic) - 1] = '\0';
	strncpy(msg->payload, payload, sizeof(msg->payload) - 1);
	msg->payload[sizeof(msg->payload) - 1] = '\0';
	msg->msg_id = sys_rand16_get();
	if (msg->msg_id == 0) {
		msg->msg_id = 1;  /* MQTT msg_id must be non-zero */
	}
	msg->qos = qos;
	msg->retain = retain;
	msg->retries = 0;
	msg->send_time = 0;
	msg->next_retry_time = 0;
	msg->awaiting_puback = false;
	msg->in_use = true;

	k_mutex_unlock(&queue_mutex);

	LOG_DBG("Message queued in slot %d: topic='%s', msg_id=%d", slot, topic, msg->msg_id);

	/* Trigger immediate processing */
	k_work_reschedule(&mqtt_tx_work, K_NO_WAIT);

	return 0;
}

/**
 * @brief Send a queued message
 */
static int send_queued_message(struct mqtt_queued_message *msg)
{
	struct mqtt_publish_param param;

	if (!connected) {
		return -ENOTCONN;
	}

	/* Configure publish parameters */
	param.message.topic.qos = msg->qos;
	param.message.topic.topic.utf8 = (uint8_t *)msg->topic;
	param.message.topic.topic.size = strlen(msg->topic);
	param.message.payload.data = (uint8_t *)msg->payload;
	param.message.payload.len = strlen(msg->payload);
	param.message_id = msg->msg_id;
	param.dup_flag = (msg->retries > 0) ? 1 : 0;  /* Set DUP on retries */
	param.retain_flag = msg->retain;

	LOG_DBG("Sending MQTT message: topic='%s', msg_id=%d, retry=%d, qos=%d",
	        msg->topic, msg->msg_id, msg->retries, msg->qos);

	int err = mqtt_publish(&client_ctx, &param);
	if (err) {
		LOG_ERR("mqtt_publish failed: %d", err);
		return err;
	}

	msg->send_time = k_uptime_get();
	msg->awaiting_puback = (msg->qos > 0);  /* Only QoS > 0 needs PUBACK */

	return 0;
}

/**
 * @brief Process message queue - check timeouts and trigger retries
 */
static void process_message_queue(void)
{
	int64_t now = k_uptime_get();
	bool work_pending = false;
	int64_t next_work_delay = MQTT_RETRY_DELAY_MS;

	k_mutex_lock(&queue_mutex, K_FOREVER);

	for (int i = 0; i < MQTT_TX_QUEUE_SIZE; i++) {
		struct mqtt_queued_message *msg = &msg_queue[i];

		if (!msg->in_use) {
			continue;
		}

		/* Check if message is awaiting PUBACK and has timed out */
		if (msg->awaiting_puback) {
			int64_t elapsed = now - msg->send_time;

			if (elapsed >= MQTT_PUBACK_TIMEOUT_MS) {
				/* PUBACK timeout - retry or drop */
				msg->retries++;

				if (msg->retries >= MQTT_MAX_RETRIES) {
					LOG_ERR("Message dropped after %d retries: msg_id=%d, topic='%s'",
					        msg->retries, msg->msg_id, msg->topic);
					msg->in_use = false;
					msg->awaiting_puback = false;
				} else {
					/* Schedule retry with exponential backoff */
					int delay = MQTT_RETRY_DELAY_MS * (1 << (msg->retries - 1));
					msg->next_retry_time = now + delay;
					msg->awaiting_puback = false;  /* Will resend below */

					LOG_WRN("PUBACK timeout for msg_id=%d, scheduling retry %d/%d in %d ms",
					        msg->msg_id, msg->retries, MQTT_MAX_RETRIES, delay);
				}
			}
		}

		/* Send/resend message if ready */
		if (msg->in_use && !msg->awaiting_puback) {
			if (now >= msg->next_retry_time) {
				int err = send_queued_message(msg);
				if (err == -ENOTCONN) {
					/* Not connected - defer all messages */
					work_pending = true;
					next_work_delay = 1000;  /* Check again in 1 second */
				} else if (err != 0) {
					/* Send failed - schedule retry */
					msg->retries++;
					if (msg->retries >= MQTT_MAX_RETRIES) {
						LOG_ERR("Message dropped due to send error: msg_id=%d",
						        msg->msg_id);
						msg->in_use = false;
					} else {
						int delay = MQTT_RETRY_DELAY_MS * (1 << msg->retries);
						msg->next_retry_time = now + delay;
						work_pending = true;
						next_work_delay = MIN(next_work_delay, delay);
					}
				}
			} else {
				/* Message scheduled for future retry */
				work_pending = true;
				int64_t delay = msg->next_retry_time - now;
				next_work_delay = MIN(next_work_delay, (int)delay);
			}
		} else if (msg->awaiting_puback) {
			/* Still waiting for PUBACK - schedule next timeout check */
			work_pending = true;
			int64_t remaining = MQTT_PUBACK_TIMEOUT_MS - (now - msg->send_time);
			if (remaining > 0) {
				next_work_delay = MIN(next_work_delay, (int)remaining);
			}
		}
	}

	k_mutex_unlock(&queue_mutex);

	/* Reschedule worker if there's pending work */
	if (work_pending) {
		k_work_reschedule(&mqtt_tx_work, K_MSEC(next_work_delay));
	}
}

/**
 * @brief MQTT TX worker - processes message queue
 */
static void mqtt_tx_work_handler(struct k_work *work)
{
	process_message_queue();
}

/**
 * @brief Publish RTC time as "alive" message (with reliable delivery)
 */
int mqtt_publish_alive(const char *rtc_time_str, uint32_t uptime_sec)
{
	char payload[MQTT_PAYLOAD_SIZE];

	if (!connected) {
		LOG_WRN("MQTT not connected, queueing alive message for later");
		/* Still queue it - will be sent when connection is restored */
	}

	/* Build JSON payload */
	snprintf(payload, sizeof(payload),
		 "{\"device_id\":\"%s\",\"rtc_time\":\"%s\",\"uptime_sec\":%u}",
		 MQTT_CLIENT_ID, rtc_time_str, uptime_sec);

	LOG_INF("Queueing alive message to topic '%s': %s", MQTT_TOPIC_ALIVE, payload);

	/* Queue message for reliable delivery with PUBACK verification */
	return queue_message(MQTT_TOPIC_ALIVE, payload, MQTT_QOS_1_AT_LEAST_ONCE, 0);
}

/**
 * @brief Publish status message with timestamp (with reliable delivery)
 */
int mqtt_publish_status(const char *status_msg, const char *timestamp_str)
{
	char payload[MQTT_PAYLOAD_SIZE];

	if (!connected) {
		LOG_WRN("MQTT not connected, queueing status message for later");
		/* Still queue it - critical alarm messages must not be lost! */
	}

	/* Build JSON payload */
	snprintf(payload, sizeof(payload),
		 "{\"device_id\":\"%s\",\"status\":\"%s\",\"timestamp\":\"%s\"}",
		 MQTT_CLIENT_ID, status_msg, timestamp_str);

	LOG_INF("Queueing status message to topic '%s': %s", MQTT_TOPIC_STATUS, payload);

	/* Queue message for reliable delivery with PUBACK verification */
	/* Retain flag = 1 for status messages so last status is always available */
	return queue_message(MQTT_TOPIC_STATUS, payload, MQTT_QOS_1_AT_LEAST_ONCE, 1);
}

/**
 * @brief Process MQTT events (poll and keep-alive)
 */
int mqtt_mgr_poll(void)
{
	int err;

	if (!connected) {
		return 0;
	}

	/* Poll for incoming data with short timeout */
	err = zsock_poll(fds, nfds, 100);
	if (err < 0) {
		LOG_ERR("poll error: %d", errno);
		return -errno;
	}

	/* Process incoming MQTT messages if data available */
	if (err > 0 && (fds[0].revents & ZSOCK_POLLIN)) {
		err = mqtt_input(&client_ctx);
		if (err) {
			LOG_ERR("mqtt_input failed: %d", err);
			connected = false;
			clear_fds();
			return err;
		}
	}

	/* Send keep-alive if needed */
	err = mqtt_live(&client_ctx);
	if (err && err != -EAGAIN) {
		LOG_ERR("mqtt_live failed: %d", err);
		connected = false;
		clear_fds();
		return err;
	}

	return 0;
}
