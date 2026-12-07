#pragma once
#include "cJSON.h"
#include "xiaozhi.h"

#define XZ_TITLE_CAPACITY 40 // Bytes, including the terminator.
// True for a 1-8 character UTF-8 nickname that can be quoted in tool JSON.
bool xz_mcp_title_valid(const char *name);
typedef struct {
  bool (*queue_url)(const char *);
  bool (*queue_reboot)(void);
  bool (*set_dark)(bool);
  const char *version;
  unsigned assets_address, assets_size;
  bool (*online)(const char *name, const cJSON *args, char *reply, size_t capacity);
  const char *title;               // Name now shown above the portrait.
  bool (*set_title)(const char *); // Validates and saves the assistant nickname.
} xz_mcp_device_t;
/* Returns an owned, serialized MQTT reply; notifications do not have a reply. */
char *xz_mcp_reply(const cJSON *request, const char *session, const xz_config_t *settings,
                   const xz_mcp_device_t *device);
