// Host stand-in for esp-mqtt: records what is published and lets a suite play the
// broker (connect, accept or refuse the subscription, send commands).
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

typedef int esp_err_t;
#define ESP_OK 0
typedef struct FakeMqtt* esp_mqtt_client_handle_t;
enum esp_mqtt_transport_t {
  MQTT_TRANSPORT_OVER_TCP,
  MQTT_TRANSPORT_OVER_SSL,
  MQTT_TRANSPORT_OVER_WS,
  MQTT_TRANSPORT_OVER_WSS
};
enum esp_mqtt_event_id_t {
  MQTT_EVENT_ANY = -1,
  MQTT_EVENT_ERROR = 0,
  MQTT_EVENT_CONNECTED,
  MQTT_EVENT_DISCONNECTED,
  MQTT_EVENT_SUBSCRIBED,
  MQTT_EVENT_DATA
};
enum esp_mqtt_error_type_t {
  MQTT_ERROR_TYPE_NONE,
  MQTT_ERROR_TYPE_TCP_TRANSPORT,
  MQTT_ERROR_TYPE_CONNECTION_REFUSED,
  MQTT_ERROR_TYPE_SUBSCRIBE_FAILED
};
struct esp_mqtt_error_codes_t {
  esp_mqtt_error_type_t error_type;
  int connect_return_code, esp_tls_stack_err, esp_tls_cert_verify_flags, esp_transport_sock_errno;
};
struct esp_mqtt_event_t {
  char* data;
  int data_len, total_data_len, current_data_offset;
  char* topic;
  int topic_len;
  bool retain;
  esp_mqtt_error_codes_t* error_handle;
};
typedef esp_mqtt_event_t* esp_mqtt_event_handle_t;
struct esp_mqtt_topic_t {
  const char* filter;
  int qos;
};
struct esp_mqtt_client_config_t {
  struct {
    struct {
      const char* hostname;
      uint32_t port;
      esp_mqtt_transport_t transport;
      const char* path;
    } address;
    struct {
      const char* certificate;
      bool skip_cert_common_name_check;
    } verification;
  } broker;
  struct {
    const char *username, *client_id;
    struct {
      const char* password;
    } authentication;
  } credentials;
  struct {
    struct {
      const char *topic, *msg;
      int qos, retain;
    } last_will;
    int keepalive;
  } session;
  struct {
    int reconnect_timeout_ms, timeout_ms;
  } network;
  struct {
    int priority, stack_size;
  } task;
  struct {
    int size, out_size;
  } buffer;
};
typedef void (*FakeMqttHandler)(void*, const char*, int32_t, void*);

struct FakeMqtt {
  struct Message {
    std::string topic, payload;
    bool retain;
  };
  std::vector<Message> sent;
  std::vector<std::string> asked;  // topics of the last subscribe message
  int subscribeCalls = 0;
  bool failSubscribe = false;  // the message can't even be sent
  FakeMqttHandler handler = nullptr;
  void* self = nullptr;

  void event(esp_mqtt_event_id_t id, esp_mqtt_event_t e = {}) { handler(self, "", id, &e); }
  void answerSubscribe(bool accept) {
    std::string codes(asked.size(), accept ? '\0' : static_cast<char>(0x80));
    esp_mqtt_error_codes_t error = {};
    if (!accept) error.error_type = MQTT_ERROR_TYPE_SUBSCRIBE_FAILED;
    esp_mqtt_event_t e = {};
    e.data = codes.data();
    e.data_len = static_cast<int>(codes.size());
    e.error_handle = &error;
    event(MQTT_EVENT_SUBSCRIBED, e);
  }
  void command(std::string topic, std::string payload, bool retained = false) {
    esp_mqtt_event_t e = {};
    e.topic = topic.data();
    e.topic_len = static_cast<int>(topic.size());
    e.data = payload.data();
    e.data_len = e.total_data_len = static_cast<int>(payload.size());
    e.retain = retained;
    event(MQTT_EVENT_DATA, e);
  }
  // The last payload published on a topic, or "(none)".
  std::string last(const std::string& topic) const {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->topic == topic) return it->payload;
    }
    return "(none)";
  }
};
inline FakeMqtt g_mqttFake;

inline esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t*) {
  return &g_mqttFake;
}
inline int esp_mqtt_client_register_event(esp_mqtt_client_handle_t c, esp_mqtt_event_id_t,
                                          FakeMqttHandler h, void* self) {
  c->handler = h;
  c->self = self;
  return ESP_OK;
}
inline int esp_mqtt_client_start(esp_mqtt_client_handle_t) { return ESP_OK; }
inline int esp_mqtt_client_stop(esp_mqtt_client_handle_t) { return ESP_OK; }
inline int esp_mqtt_client_publish(esp_mqtt_client_handle_t c, const char* topic, const char* data,
                                   int len, int, int retain) {
  c->sent.push_back({topic, std::string(data, len), retain != 0});
  return 0;
}
inline int esp_mqtt_client_subscribe_multiple(esp_mqtt_client_handle_t c,
                                              const esp_mqtt_topic_t* topics, int n) {
  ++c->subscribeCalls;
  if (c->failSubscribe) return -1;
  c->asked.clear();
  for (int i = 0; i < n; ++i) c->asked.push_back(topics[i].filter);
  return 1;
}
