// Host stand-in for the update state the bootloader keeps.
#pragma once

#ifndef ESP_OK
#define ESP_OK 0
#endif

typedef enum { ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID } esp_ota_img_states_t;
struct esp_partition_t {};

inline esp_ota_img_states_t g_imageState = ESP_OTA_IMG_VALID;
inline int g_confirmFailures = 0;  // the next confirmations that fail
inline const esp_partition_t* esp_ota_get_running_partition() { return nullptr; }
inline int esp_ota_get_state_partition(const esp_partition_t*, esp_ota_img_states_t* state) {
  *state = g_imageState;
  return ESP_OK;
}
inline int esp_ota_mark_app_valid_cancel_rollback() {
  if (g_confirmFailures > 0) {
    --g_confirmFailures;
    return -1;
  }
  g_imageState = ESP_OTA_IMG_VALID;
  return ESP_OK;
}
