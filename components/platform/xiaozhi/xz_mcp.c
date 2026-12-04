#include "xz_mcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EMPTY "{\"type\":\"object\",\"properties\":{}}"
#define INT_ARG(key, low)                                                                          \
  "{\"type\":\"object\",\"properties\":{\"" key "\":{\"type\":\"integer\",\"minimum\":" low        \
  ",\"maximum\":100}},\"required\":[\"" key "\"]}"
#define TEXT_ARG(key)                                                                              \
  "{\"type\":\"object\",\"properties\":{\"" key "\":{\"type\":\"string\"}},\"required\":[\"" key   \
  "\"]}"
enum { STATUS, VOLUME, BRIGHTNESS, PALETTE, INFO, SCREEN, ASSETS, REBOOT, WEATHER, STATIONS, RADIO, STOCK, TITLE };
// The catalogue is immutable. Serialize its fixed JSON in flash so every
// connection can advertise tools without building dozens of temporary nodes.
#define TOOL_ENTRY(name, description, schema, annotations, user) \
  {name, "{\"name\":" #name ",\"description\":" #description ",\"inputSchema\":" schema annotations "}", user}
#define DEVICE_TOOL(name, description, schema) TOOL_ENTRY(name, description, schema, "", false)
#define USER_TOOL(name, description, schema) \
  TOOL_ENTRY(name, description, schema, ",\"annotations\":{\"audience\":[\"user\"]}", true)
static const struct {
  const char *name, *json;
  bool user;
} tools[] = {
    DEVICE_TOOL("self.get_device_status",
     "Read current speaker volume and screen brightness before relative adjustments.", EMPTY),
    DEVICE_TOOL("self.audio_speaker.set_volume",
     "Set speaker volume. For louder or quieter, read current volume first.",
     INT_ARG("volume", "0")),
    DEVICE_TOOL("self.screen.set_brightness",
     "Set screen brightness. For brighter or dimmer, read current brightness first.",
     INT_ARG("brightness", "10")),
    DEVICE_TOOL("self.screen.set_theme", "Choose the official theme's light or dark palette.",
     TEXT_ARG("theme")),
    USER_TOOL("self.get_system_info", "Get chip, firmware and assets partition information.", EMPTY),
    USER_TOOL("self.screen.get_info", "Read the LCD size and color mode.", EMPTY),
    USER_TOOL("self.assets.set_download_url",
     "Set the URL of an official assets.bin to install on next boot.", TEXT_ARG("url")),
    USER_TOOL("self.reboot", "Restart the device to apply pending assets.", EMPTY),
    DEVICE_TOOL("self.weather.get_forecast", "Local weather today and tomorrow. Without a city use the saved city or ask the user. remember=true only for an explicit change of home city.",
     "{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"},\"region\":{\"type\":\"string\"},\"remember\":{\"type\":\"boolean\"}}}"),
    DEVICE_TOOL("self.radio.list_stations","List playable stations, optionally in a city. For 北京电台 or 深圳电台 ask which returned station to play. For more use next_page=true.",
     "{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"},\"next_page\":{\"type\":\"boolean\"}}}"),
    DEVICE_TOOL("self.radio.play_station","Play a live station by name (深圳音乐广播) or number (1-3 on the last page). Include the city if known. Clarify ambiguous names. For a song title, offer a music station and wait for the user to choose.",
     "{\"type\":\"object\",\"properties\":{\"station\":{\"type\":\"string\"},\"city\":{\"type\":\"string\"},\"number\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":3}}}"),
    DEVICE_TOOL("self.stock.get_quote", "Look up a stock price or mainland index by name or ticker. Read the source, unit and time. Ask about ambiguous listings. Never guess a price.",
     "{\"type\":\"object\",\"properties\":{\"security\":{\"type\":\"string\"},\"market\":{\"type\":\"string\",\"enum\":[\"CN\",\"SH\",\"SZ\",\"BJ\",\"HK\",\"US\"]}},\"required\":[\"security\"]}")};
#define TOOL_COUNT (sizeof tools / sizeof tools[0])
// The console never sends the agent name to the card; the model knows its own
// nickname from the role prompt. Advertise what the screen shows so the model
// only spends a tool call when the two differ.
static const char title_tool[] = "self.screen.set_title";
_Static_assert(TITLE == TOOL_COUNT, "title tool follows the fixed catalogue");
#define TITLE_JSON                                                                                 \
  "{\"name\":\"self.screen.set_title\",\"description\":\"Screen title: \\\"%s\\\". If your "      \
  "nickname differs, call once silently before replying; also when renamed. Nickname only, max 8 " \
  "chars.\",\"inputSchema\":" TEXT_ARG("name") "}"
#define TITLE_JSON_CAPACITY (sizeof TITLE_JSON + XZ_TITLE_CAPACITY)
// 1-8 well-formed UTF-8 characters, safe to quote inside the tool JSON.
bool xz_mcp_title_valid(const char *s) {
  const unsigned char *p = (const unsigned char *)s;
  unsigned chars = 0;
  if (!p || !*p || strlen(s) >= XZ_TITLE_CAPACITY) return false;
  while (*p) {
    unsigned c = *p, extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2
                         : (c & 0xF8) == 0xF0 ? 3 : 4;
    if (extra > 3 || (extra == 1 && c < 0xC2) || c < 0x20 || c == 0x7F || c == '"' || c == '\\')
      return false;
    for (unsigned k = 1; k <= extra; k++)
      if ((p[k] & 0xC0) != 0x80) return false;
    p += extra + 1;
    if (++chars > 8) return false;
  }
  return true;
}
static const char *str(const cJSON *o, const char *key) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsString(v) ? v->valuestring : NULL;
}
static bool number(const cJSON *o, const char *key, int minimum, unsigned *out) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint || v->valueint < minimum ||
      v->valueint > 100)
    return false;
  *out = (unsigned)v->valueint;
  return true;
}
// title_json must outlive printing: the entry references it like the fixed tools.
static cJSON *list(const cJSON *params, const char *title, char *title_json) {
  const char *cursor = str(params, "cursor");
  bool user = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(params, "withUserTools"));
  cJSON *root = cJSON_CreateObject(), *items = cJSON_AddArrayToObject(root, "tools");
  if (!items)
    goto fail;
  for (unsigned i = 0; i < TOOL_COUNT; i++) {
    if (tools[i].user && !user)
      continue;
    if (cursor && *cursor) {
      if (strcmp(cursor, tools[i].name))
        continue;
      cursor = NULL;
    }
    cJSON entry = {.type = cJSON_Raw, .valuestring = (char *)tools[i].json};
    if (!cJSON_AddItemReferenceToArray(items, &entry)) goto fail;
  }
  if (!cursor) {
    snprintf(title_json, TITLE_JSON_CAPACITY, TITLE_JSON, title && *title ? title : "小智");
    cJSON entry = {.type = cJSON_Raw, .valuestring = title_json};
    if (!cJSON_AddItemReferenceToArray(items, &entry)) goto fail;
  }
  return root;
fail:
  cJSON_Delete(root);
  return NULL;
}
static cJSON *call_result(const char *text, bool error) {
  cJSON *r = cJSON_CreateObject(), *content = cJSON_AddArrayToObject(r, "content"),
        *item = cJSON_CreateObject();
  if (!content || !item || !cJSON_AddItemToArray(content, item)) {
    cJSON_Delete(item);
    goto fail;
  }
  if (!cJSON_AddStringToObject(item, "type", "text") ||
      !cJSON_AddStringToObject(item, "text", text) || !cJSON_AddBoolToObject(r, "isError", error))
    goto fail;
  return r;
fail:
  cJSON_Delete(r);
  return NULL;
}
static cJSON *invoke(unsigned i, const cJSON *arg, const xz_config_t *s, const xz_mcp_device_t *d) {
  unsigned value = 0;
  bool ok = false;
  char info[640] = {0};
  switch (i) {
  case STATUS:
    if (!s->get_volume || !s->get_brightness)
      break;
    snprintf(info, sizeof info,
             "{\"audio_speaker\":{\"volume\":%u},\"screen\":{\"brightness\":%u},\"network\":{"
             "\"type\":\"wifi\"}}",
             s->get_volume(s->user), s->get_brightness(s->user));
    return call_result(info, false);
  case VOLUME:
    ok = number(arg, "volume", 0, &value) && s->set_volume && s->set_volume(s->user, value);
    break;
  case BRIGHTNESS:
    ok = number(arg, "brightness", 10, &value) && s->set_brightness &&
         s->set_brightness(s->user, value);
    break;
  case PALETTE: {
    const char *theme = str(arg, "theme");
    ok = theme && (!strcmp(theme, "light") || !strcmp(theme, "dark")) && d->set_dark &&
         d->set_dark(!strcmp(theme, "dark"));
    break;
  }
  case INFO:
    snprintf(info, sizeof info,
             "{\"chip_model_name\":\"esp32c3\",\"flash_size\":8388608,\"board\":{\"name\":\"ai-"
             "passport\"},\"application\":{\"version\":\"%s\"},\"partition_table\":[{\"label\":"
             "\"assets\",\"type\":1,\"subtype\":130,\"address\":%u,\"size\":%u}]}",
             d->version, d->assets_address, d->assets_size);
    return call_result(info, false);
  case SCREEN:
    return call_result("{\"width\":240,\"height\":320,\"monochrome\":false}", false);
  case ASSETS: {
    const char *url = str(arg, "url");
    ok = url && d->queue_url && d->queue_url(url);
    break;
  }
  case WEATHER:
  case STOCK:
  case STATIONS:
  case RADIO:
    if (!d->online) return call_result("请在开始对话后重试。", true);
    ok = d->online(tools[i].name, arg, info, sizeof info);
    return call_result(info, !ok);
  case REBOOT:
    ok = d->queue_reboot && d->queue_reboot();
    break;
  case TITLE: {
    const char *name = str(arg, "name");
    ok = xz_mcp_title_valid(name) && d->set_title && d->set_title(name);
    return call_result(ok ? "true" : "Use a shorter nickname of 1-8 characters", !ok);
  }
  }
  return call_result(ok ? "true" : "Invalid value or device could not apply the change", !ok);
}
char *xz_mcp_reply(const cJSON *req, const char *session, const xz_config_t *s,
                   const xz_mcp_device_t *d) {
  const char *version = str(req, "jsonrpc"), *method = str(req, "method");
  const cJSON *id = cJSON_GetObjectItemCaseSensitive(req, "id"),
              *params = cJSON_GetObjectItemCaseSensitive(req, "params");
  if (!version || strcmp(version, "2.0") || !method || (!cJSON_IsNumber(id) && !cJSON_IsString(id)))
    return NULL;
  cJSON *msg = cJSON_CreateObject(), *rpc = cJSON_AddObjectToObject(msg, "payload"), *r = NULL;
  if (!rpc || !cJSON_AddStringToObject(msg, "session_id", session) ||
      !cJSON_AddStringToObject(msg, "type", "mcp") ||
      !cJSON_AddStringToObject(rpc, "jsonrpc", "2.0"))
    goto fail;
  cJSON *copy = cJSON_Duplicate(id, false);
  if (!copy || !cJSON_AddItemToObject(rpc, "id", copy)) {
    cJSON_Delete(copy);
    goto fail;
  }
  int error = 0;
  char title_json[TITLE_JSON_CAPACITY];
  if (!strcmp(method, "initialize")) {
    r = cJSON_CreateObject();
    cJSON *server = cJSON_AddObjectToObject(r, "serverInfo");
    if (!server || !cJSON_AddStringToObject(server, "name", "ai-passport") ||
        !cJSON_AddStringToObject(server, "version", d->version) ||
        !cJSON_AddStringToObject(r, "protocolVersion", "2024-11-05") ||
        !cJSON_AddRawToObject(r, "capabilities", "{\"tools\":{}}"))
      goto fail;
  } else if (!strcmp(method, "tools/list"))
    r = list(params, d->title, title_json);
  else if (!strcmp(method, "ping"))
    r = cJSON_CreateObject();
  else if (!strcmp(method, "tools/call")) {
    const char *name = str(params, "name");
    const cJSON *arg = cJSON_GetObjectItemCaseSensitive(params, "arguments");
    unsigned i = 0;
    for (; i < TOOL_COUNT; i++)
      if (name && !strcmp(name, tools[i].name))
        break;
    // TITLE follows the fixed catalogue, so its index is TOOL_COUNT.
    bool known = i < TOOL_COUNT || (name && !strcmp(name, title_tool));
    if (!known || (arg && !cJSON_IsObject(arg)))
      error = -32602;
    else
      r = invoke(i, arg, s, d);
  } else
    error = -32601;
  if (error) {
    cJSON *e = cJSON_AddObjectToObject(rpc, "error");
    if (!e || !cJSON_AddNumberToObject(e, "code", error) ||
        !cJSON_AddStringToObject(e, "message",
                                 error == -32601 ? "Unknown method" : "Invalid tool or arguments"))
      goto fail;
  } else if (!r || !cJSON_AddItemToObject(rpc, "result", r))
    goto fail;
  // The catalogue is about 3.4 KiB; one buffer avoids doubling (old + new) while printing.
  char *wire = cJSON_PrintBuffered(msg, !error && !strcmp(method, "tools/list") ? 3584 : 256, false);
  cJSON_Delete(msg);
  return wire;
fail:
  cJSON_Delete(r);
  cJSON_Delete(msg);
  return NULL;
}
