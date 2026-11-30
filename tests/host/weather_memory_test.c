/* Weather response storage under a fragmented heap and interrupted HTTP reads. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *response;
static size_t largest_block, largest_granted, rejected, attempts, fail_from;

static void *response_realloc(void *p, size_t bytes) {
  assert(p == response && bytes);
  ++attempts;
  if (bytes > largest_block || (fail_from && attempts >= fail_from)) {
    ++rejected;
    return NULL;
  }
  response = realloc(p, bytes);
  assert(response);
  if (bytes > largest_granted) largest_granted = bytes;
  return response;
}
static void response_free(void *p) {
  assert(p == response);
  free(p);
  response = NULL;
}

#define realloc response_realloc
#define free response_free
#include "xz_weather.c"
#undef realloc
#undef free

static char geo[6145], forecast[3073];
static size_t chunk = 61;
static bool interrupt_body;
static unsigned lookups, forecasts;
static uint64_t now = 200;
static xz_city_t home;

bool xz_http_visit(const char *url, xz_body_fn receive, void *ctx) {
  assert(!response); /* No weather body allocation during connect / TLS. */
  bool city = strstr(url, "/search?") != NULL;
  if (city) ++lookups; else ++forecasts;
  const char *body = city ? geo : forecast;
  if (!receive(body, 0, ctx)) return true;
  assert(!response);
  for (size_t pos = 0, total = strlen(body); pos < total;) {
    size_t count = total - pos < chunk ? total - pos : chunk;
    if (!receive(body + pos, count, ctx)) return true;
    if (interrupt_body) return false;
    pos += count;
  }
  return true;
}
uint64_t xz_online_seconds(void) { return now; }
bool xz_home_load(xz_city_t *city) { *city = home; return home.name[0] != 0; }
bool xz_home_save(const xz_city_t *city) { home = *city; return true; }

static void padded(char *dst, size_t length, const char *json) {
  size_t n = strlen(json);
  assert(n <= length);
  memcpy(dst, json, n);
  memset(dst+n, ' ', length-n);
  dst[length] = 0;
}
static bool parse(size_t length, size_t limit) {
  assert(length < sizeof geo);
  padded(geo, length, "{}");
  cJSON *json = xz_read_json("/search?", limit);
  bool ok = json != NULL;
  cJSON_Delete(json);
  assert(!response);
  return ok;
}

int main(void) {
  largest_block = sizeof geo;
  assert(parse(6143, 6144) && !parse(6144, 6144));
  assert(parse(3071, 3072) && !parse(3072, 3072));
  geo[0] = 0;
  attempts = 0;
  assert(!xz_read_json("/search?", 6144) && !attempts);
  largest_block = 1013; rejected = largest_granted = 0;
  assert(parse(1012, 6144) && rejected && largest_granted == 1013);
  assert(!parse(1013, 6144));
  largest_block = 5000; attempts = 0; fail_from = 2;
  assert(!parse(1012, 6144)); /* A valid JSON prefix followed by OOM must fail. */
  fail_from = 0; interrupt_body = true;
  assert(!parse(1012, 6144));
  interrupt_body = false;
  assert(parse(1012, 6144));

  padded(geo, 1012, "{\"results\":[{\"name\":\"深圳\",\"admin1\":\"广东\",\"latitude\":22.5,\"longitude\":114}]}");
  padded(forecast, 655, "{\"current\":{\"temperature_2m\":22,\"weather_code\":2,\"time\":\"2026-11-10T12:00\"},"
         "\"daily\":{\"temperature_2m_min\":[16,17],\"temperature_2m_max\":[25,24],\"precipitation_probability_max\":[18,51]}}");
  cJSON *args = cJSON_Parse("{\"city\":\"深圳市\"}");
  assert(args);
  lookups = forecasts = largest_granted = 0;
  largest_block = 1024;
  for (unsigned i = 0; i < 100; ++i) {
    char result[384];
    now += 3601; /* Skip the cache and exercise both endpoints each time. */
    chunk = i % 2 ? 7 : 1024;
    assert(xz_weather_query(args, result, sizeof result) && strstr(result, "22℃"));
    assert(!response);
  }
  assert(lookups == 100 && forecasts == 100 && largest_granted == 1024);
  char saved_result[384];
  largest_granted = 0; largest_block = 768; now += 3601;
  assert(xz_weather_query(NULL, saved_result, sizeof saved_result) && largest_granted == 768);
  assert(!response);
  cJSON_Delete(args);
  puts("100 uncached city/forecast pairs, 1024/768-byte buffers; exact fit, limits, OOM, truncation and cleanup PASS");
}
