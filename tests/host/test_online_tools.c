/* Exercise the shipped voice tools with deterministic network and NVS boundaries. */
#include "xz_mcp.h"
#include "xz_services.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef union { max_align_t alignment; size_t size; } alloc_header_t;
static size_t json_calls, json_live, json_peak, deny_call;
static void *measure_alloc(size_t bytes) {
  if (++json_calls == deny_call) return NULL;
  alloc_header_t *header = malloc(sizeof *header + bytes);
  assert(header);
  header->size = bytes;
  json_live += bytes;
  if (json_peak < json_live) json_peak = json_live;
  return header + 1;
}
static void measure_free(void *p) {
  if (!p) return;
  alloc_header_t *header = (alloc_header_t *)p - 1;
  assert(json_live >= header->size);
  json_live -= header->size;
  free(header);
}
static void catalog_pressure(bool with_user_tools) {
  cJSON *request = cJSON_Parse("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\",\"params\":{}}");
  assert(request);
  assert(cJSON_AddBoolToObject(cJSON_GetObjectItem(request, "params"), "withUserTools", with_user_tools));
  deny_call = json_calls = json_live = json_peak = 0;
  cJSON_Hooks hooks = {.malloc_fn = measure_alloc, .free_fn = measure_free};
  cJSON_InitHooks(&hooks);
  char *wire = xz_mcp_reply(request, "demo", &(xz_config_t){0}, &(xz_mcp_device_t){0});
  assert(wire);
  assert(strstr(wire, "self.stock.get_quote"));
  size_t steps = json_calls;
  printf("%s tool catalogue: %zu allocations, %zu peak requested bytes, %zu wire bytes\n",
         with_user_tools ? "Full" : "Voice", steps, json_peak, strlen(wire));
  cJSON_free(wire);
  assert(!json_live);
  for (deny_call = 1; deny_call <= steps; ++deny_call) {
    json_calls = 0;
    wire = xz_mcp_reply(request, "demo", &(xz_config_t){0}, &(xz_mcp_device_t){0});
    cJSON_free(wire);
    assert(!json_live);
  }
  cJSON_InitHooks(NULL);
  cJSON_Delete(request);
}
#ifdef TEST_STATION_ALLOC
static unsigned directory_live, directory_peak;
static size_t largest_row;
static int fail_station_after = -1;
void *station_malloc(size_t n) {
  if (fail_station_after == 0) return NULL;
  if (fail_station_after > 0) --fail_station_after;
  void *p = malloc(n);
  assert(p);
  if (n > largest_row) largest_row = n;
  if (++directory_live > directory_peak) directory_peak = directory_live;
  return p;
}
void station_free(void *p) {
  if (p) { assert(directory_live); --directory_live; }
  free(p);
}
#endif
static const char *geo =
    "{\"results\":[{\"name\":\"深圳\",\"admin1\":\"广东\",\"country\":\"中国\",\"population\":"
    "1000000,\"latitude\":22.5,\"longitude\":114},{\"name\":\"深圳\",\"admin1\":\"福建\","
    "\"population\":100,\"latitude\":25,\"longitude\":118}]}";
static const char *forecast =
    "{\"current\":{\"temperature_2m\":22.1,\"weather_code\":2,\"time\":\"2026-11-10T12:00\"},"
    "\"daily\":{\"temperature_2m_min\":[16,17],\"temperature_2m_max\":[25,24],\"precipitation_"
    "probability_max\":[18,51]}}";
static const char *radio =
    "[{\"name\":\"杭州西湖之声\",\"url_resolved\":\"https://radio.example.org/"
    "x.mp3\",\"codec\":\"MP3\",\"hls\":0,\"lastcheckok\":1},"
    "{\"name\":\"重复台\",\"url_resolved\":\"https://radio.example.org/"
    "x.mp3\",\"codec\":\"MP3\",\"hls\":0,\"lastcheckok\":1},"
    "{\"name\":\"杭州交通广播\",\"url_resolved\":\"https://radio.example.org/"
    "jt.mp3\",\"codec\":\"MP3\",\"hls\":0,\"lastcheckok\":1},"
    "{\"name\":\"other\",\"url_resolved\":\"http://127.0.0.1/"
    "x\",\"codec\":\"MP3\",\"hls\":0,\"lastcheckok\":1},"
    "{\"name\":\"unsupported\",\"url_resolved\":\"https://radio.example.org/"
    "a.m3u8\",\"codec\":\"MP3\",\"hls\":1,\"lastcheckok\":1}]";
static unsigned geos, forecasts, dirs, saves;
static const char *securities, *quotation;
static unsigned quote_requests;
static bool cancel_quote;
bool xz_online_cancelled(void) { return cancel_quote; }
static uint64_t now = 100;
static bool offline, broken, save_ok = true;
static xz_city_t home;
bool xz_home_load(xz_city_t *out) {
  *out = home;
  return home.name[0] != 0;
}
bool xz_home_save(const xz_city_t *v) {
  if (!save_ok)
    return false;
  home = *v;
  saves++;
  return true;
}
uint64_t xz_online_seconds(void) { return now; }
bool xz_http_visit(const char *url, xz_body_fn receive, void *ctx) {
  const char *body;
  if (strstr(url, "https://searchapi.eastmoney.com/")) {
    body = securities;
  } else if (strstr(url, "https://push2.eastmoney.com/")) {
    ++quote_requests;
    body = quotation;
  } else if (strstr(url, "/v1/search?")) {
    geos++;
    body = geo;
  } else if (strstr(url, "/v1/forecast?")) {
    forecasts++;
    body = forecast;
  } else {
    assert(strstr(url, ".api.radio-browser.info"));
    dirs++;
    body = radio;
  }
  if (offline || !body)
    return false;
  if (broken)
    body = "{broken[";
  for (size_t i = 0, n = strlen(body); i < n; i += 11)
    if (!receive(body + i, n - i < 11 ? n - i : 11, ctx))
      break;
  return true;
}
static bool adapter(const char *tool, const cJSON *args, char *out, size_t size) {
  if (!strcmp(tool, "self.stock.get_quote")) return xz_stock_query(args, out, size);
  return !strcmp(tool, "self.weather.get_forecast")
             ? xz_weather_query(args, out, size)
             : xz_radio_query(args, !strcmp(tool, "self.radio.play_station"), out, size);
}
static char answer[750];
static const char *ask(const char *tool, const char *args, bool error) {
  char json[512];
  snprintf(json, sizeof json,
           "{\"jsonrpc\":\"2.0\",\"id\":21,\"method\":\"tools/"
           "call\",\"params\":{\"name\":\"self.%s\",\"arguments\":%s}}",
           tool, args);
  cJSON *request = cJSON_Parse(json);
  xz_mcp_device_t dev = {.version = "2.1.0.20", .online = adapter};
  char *wire = xz_mcp_reply(request, "local-test", &(xz_config_t){0}, &dev);
  assert(wire);
  cJSON *obj = cJSON_Parse(wire);
  const cJSON *rpc = cJSON_GetObjectItem(obj, "payload"), *r = cJSON_GetObjectItem(rpc, "result");
  assert(cJSON_GetObjectItem(rpc, "id")->valueint == 21 && r &&
         cJSON_IsTrue(cJSON_GetObjectItem(r, "isError")) == error);
  snprintf(answer, sizeof answer, "%s",
           xz_arg_text(cJSON_GetArrayItem(cJSON_GetObjectItem(r, "content"), 0), "text"));
  cJSON_Delete(request);
  cJSON_Delete(obj);
  cJSON_free(wire);
  return answer;
}
#define W(args, err) ask("weather.get_forecast", args, err)
#define L(args, err) ask("radio.list_stations", args, err)
#define P(args, err) ask("radio.play_station", args, err)
#define Q(args, err) ask("stock.get_quote", args, err)
static void stock_cases(void) {
  const char *bank = "{\"security\":\"000001\",\"market\":\"SZ\"}";
  securities = "{\"QuotationCodeTable\":{\"Status\":0,\"Data\":["
               "{\"Code\":\"000001\",\"Name\":\"平安银行\",\"QuoteID\":\"0.000001\",\"SecurityTypeName\":\"深A\"},"
               "{\"Code\":\"000001\",\"Name\":\"上证指数\",\"QuoteID\":\"1.000001\",\"SecurityTypeName\":\"指数\"}]}}";
  const char *good = "{\"rc\":0,\"data\":{\"f57\":\"000001\",\"f58\":\"平安银行\",\"f107\":0,"
                     "\"f43\":12.30,\"f59\":2,\"f86\":1795505679,\"f170\":-0.32}}";
  quotation = good;
  uint64_t saved_now = now;
  now = 1795505700;
  assert(strstr(Q("{\"security\":\"000001\"}", false), "确认") && strstr(answer, "平安银行") &&
         strstr(answer, "上证指数") && !quote_requests);
  assert(strstr(Q(bank, false), "12.30 人民币元") && strstr(answer, "2026-11-24 15:34") &&
         strstr(answer, "东方财富") && strstr(answer, "-0.32%"));
  now += 3 * 86400;
  assert(strstr(Q(bank, false), "历史报价"));
  now = 1795000000;
  assert(strstr(Q(bank, true), "未取得") && !strstr(answer,"12.30"));
  now = 1795505700;
  assert(strstr(Q("{\"security\":\"000001\",\"market\":\"SH\"}", true), "未取得"));
  quotation = "{\"rc\":0,\"data\":{\"f57\":\"000001\",\"f58\":\"平安银行\",\"f107\":0,\"f43\":\"-\",\"f59\":2,\"f86\":1795505679}}";
  assert(strstr(Q(bank, true), "未取得"));
  quotation = "{\"rc\":0,\"data\":{\"f57\":\"000001\",\"f58\":\"平安银行\",\"f107\":0,\"f43\":12.30,\"f59\":2}}";
  assert(strstr(Q(bank, true), "未取得"));
  quotation = good;
  cancel_quote = true;
  unsigned before = quote_requests;
  assert(strstr(Q(bank, true), "未取得") && before == quote_requests);
  cancel_quote = false;
  offline = true;
  assert(strstr(Q(bank, true), "未取得") && before == quote_requests);
  offline = false;
  securities = "{\"QuotationCodeTable\":{\"Status\":0,\"Data\":null}}";
  assert(strstr(Q("{\"security\":\"不存在\"}", false), "没有找到") && before == quote_requests);
  assert(strstr(Q("{\"security\":\"大盘\"}", false), "哪个指数") && before == quote_requests);
  securities = "{\"QuotationCodeTable\":{\"Status\":0,\"Data\":["
               "{\"Code\":\"80700\",\"Name\":\"腾讯控股-R\",\"QuoteID\":\"116.80700\",\"SecurityTypeName\":\"港股\"}]}}";
  quotation = "{\"rc\":0,\"data\":{\"f57\":\"80700\",\"f58\":\"腾讯控股-R\",\"f107\":116,\"f43\":300.5,"
              "\"f59\":3,\"f86\":1795505679,\"f172\":\"CNY\"}}";
  const char *hk = "{\"security\":\"80700\",\"market\":\"HK\"}";
  assert(strstr(Q(hk,false),"300.500 人民币元") && !strstr(answer,"涨跌幅"));
  for (int i=0;i<30;i++) {
    assert(strstr(Q(hk,false),"人民币元"));
    assert(strstr(P("{\"station\":\"深圳音乐广播\"}",false),"飞扬"));
    xz_radio_unqueue();
  }
  now = saved_now;
  puts("MCP quote lookup, market disambiguation, timestamp, currency, bad feed, cancellation and 30 mixed rounds PASS");
}
static char *fixture(const char *folder, const char *name) {
  char file[1024];
  snprintf(file, sizeof file, "%s/%s.json", folder, name);
  FILE *f = fopen(file, "rb");
  assert(f);
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char *out = calloc((size_t)n + 1, 1);
  assert(out && fread(out, 1, n, f) == (size_t)n);
  fclose(f);
  return out;
}
static char saved_title[40];
static bool title_saves_ok = true;
static unsigned title_saves;
static bool save_title(const char *name) {
  ++title_saves;
  if (!title_saves_ok) return false;
  snprintf(saved_title, sizeof saved_title, "%s", name);
  return true;
}
static cJSON *title_rpc(const char *json, const char *title) {
  cJSON *request = cJSON_Parse(json);
  assert(request);
  xz_mcp_device_t dev = {.version = "2.1.0.45", .title = title, .set_title = save_title};
  char *wire = xz_mcp_reply(request, "title-test", &(xz_config_t){0}, &dev);
  assert(wire);
  cJSON *obj = cJSON_Parse(wire);
  assert(obj);
  cJSON_Delete(request);
  cJSON_free(wire);
  return obj;
}
static const char *title_description(cJSON *obj) {
  const cJSON *tool = NULL;
  cJSON_ArrayForEach(tool, cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(obj, "payload"), "result"), "tools"))
    if (!strcmp(cJSON_GetObjectItem(tool, "name")->valuestring, "self.screen.set_title"))
      return cJSON_GetObjectItem(tool, "description")->valuestring;
  return NULL;
}
static bool title_call(const char *args) {
  char json[256];
  snprintf(json, sizeof json, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":"
           "{\"name\":\"self.screen.set_title\",\"arguments\":%s}}", args);
  cJSON *obj = title_rpc(json, "小智");
  const cJSON *r = cJSON_GetObjectItem(cJSON_GetObjectItem(obj, "payload"), "result");
  assert(r);
  bool ok = !cJSON_IsTrue(cJSON_GetObjectItem(r, "isError"));
  cJSON_Delete(obj);
  return ok;
}
static void title_cases(void) {
  const char *list = "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/list\",\"params\":{}}";
  cJSON *obj = title_rpc(list, NULL);
  assert(title_description(obj) && strstr(title_description(obj), "title: \"小智\""));
  cJSON_Delete(obj);
  obj = title_rpc(list, "Kelly");
  assert(strstr(title_description(obj), "title: \"Kelly\"") && strstr(title_description(obj), "nickname"));
  cJSON_Delete(obj);
  assert(title_call("{\"name\":\"小美\"}") && !strcmp(saved_title, "小美") && title_saves == 1);
  assert(title_call("{\"name\":\"하늘\"}") && !strcmp(saved_title, "하늘"));
  assert(!title_call("{\"name\":\"\"}") && !title_call("{\"name\":\"一二三四五六七八九\"}") &&
         !title_call("{\"name\":\"a\\\"b\"}") && !title_call("{\"name\":\"a\\\\b\"}") &&
         !title_call("{\"name\":\"a\\nb\"}") && !title_call("{\"name\":7}") && !title_call("{}"));
  assert(title_saves == 2);
  title_saves_ok = false;
  assert(!title_call("{\"name\":\"阿福\"}") && title_saves == 3);
  title_saves_ok = true;
  assert(xz_mcp_title_valid("abcdefgh") && !xz_mcp_title_valid("abcdefghi") &&
         xz_mcp_title_valid("Ash Lee") && !xz_mcp_title_valid(NULL) &&
         !xz_mcp_title_valid("\xC0\x80") && !xz_mcp_title_valid("\xE5\xB0") &&
         !xz_mcp_title_valid("\xF8\x88\x80\x80\x80") && !xz_mcp_title_valid("a\x7F"));
  printf("Screen title tool: list shows the current name, 2 valid saves, 9 rejected inputs\n");
}
int main(int argc, char **argv) {
  title_cases();
  catalog_pressure(false);
  catalog_pressure(true);
  stock_cases();
  assert(strstr(W("{}", false), "所在的城市") && !geos && !forecasts);
  assert(strstr(W("{\"city\":\"深圳市\"}", false), "多云") && strstr(answer, "51%") && saves == 1 &&
         geos == 1);
  assert(strstr(W("{}", false), "深圳") && forecasts == 1);
  now += 601;
  offline = true;
  assert(strstr(W("{}", false), "上次") && strstr(answer, "22℃"));
  now += 3601;
  assert(strstr(W("{}", true), "暂时") && !strstr(answer, "22℃"));
  offline = false;
  geo = "{\"results\":[{\"name\":\"青山\",\"admin1\":\"甲省\",\"country\":\"中国\",\"population\":"
        "300,\"latitude\":30,\"longitude\":110},{\"name\":\"青山\",\"admin1\":\"乙省\",\"country\":"
        "\"中国\",\"population\":280,\"latitude\":31,\"longitude\":111}]}";
  assert(strstr(W("{\"city\":\"青山\"}", false), "确认城市") && saves == 1);
  assert(strstr(W("{\"city\":\"青山\",\"region\":\"乙省\"}", false), "乙省") &&
         !strcmp(home.name, "深圳"));
  assert(strstr(W("{\"city\":\"青山\",\"region\":\"甲省\",\"remember\":true}", false), "甲省") &&
         !strcmp(home.name, "青山") && saves == 2);
  now += 3601;
  broken = true;
  assert(strstr(W("{}", true), "暂时"));
  broken = false;
  assert(strstr(L("{}", false), "北京新闻广播") && strstr(answer, "下一页") && !xz_radio_queued());
  assert(strstr(L("{\"next_page\":true}", false), "深圳飞扬971"));
  assert(strstr(P("{\"number\":2}", false), "飞扬") && xz_radio_queued());
  assert(strstr(xz_radio_select(0)->url, "/1271/"));
  xz_radio_unqueue();
  assert(strstr(P("{\"station\":\"北京电台\"}", false), "北京交通广播") && !xz_radio_queued());
  assert(strstr(L("{\"city\":\"深圳市的电台\"}", false), "深圳飞扬971") && !xz_radio_queued() &&
         !dirs);
  assert(strstr(P("{\"station\":\"深圳电台\"}", false), "深圳先锋") && !xz_radio_queued());
  assert(strstr(P("{\"station\":\"深圳音乐广播\"}", false), "飞扬") && xz_radio_queued());
  assert(strstr(xz_radio_select(1)->name, "交通"));
  assert(strstr(xz_radio_select(-1)->url, "/1271/"));
  xz_radio_unqueue();
  assert(strstr(P("{\"number\":4}", false), "本页"));
  assert(strstr(L("{\"city\":\"杭州市\"}", false), "西湖") && strstr(answer, "杭州交通") &&
         !strstr(answer, "重复") && dirs == 1);
  assert(strstr(P("{\"number\":2}", false), "杭州交通") &&
         strstr(xz_radio_select(0)->url, "/jt.mp3"));
  xz_radio_unqueue();
  assert(strstr(L("{\"next_page\":true}", false), "最后一页") && !xz_radio_queued());
#ifdef TEST_STATION_ALLOC
  assert(directory_live == 2);
  for (unsigned cycle = 0; cycle < 100; ++cycle) {
    fail_station_after = 1;
    assert(strstr(L("{\"city\":\"杭州\"}", true), "暂时") && directory_live == 0);
    fail_station_after = -1;
    assert(strstr(L("{\"city\":\"杭州\"}", false), "西湖") && directory_live == 2);
    assert(strstr(P("{\"number\":2}", false), "交通") && strstr(xz_radio_select(0)->url, "/jt.mp3"));
    assert(strstr(L("{\"city\":\"深圳\"}", false), "飞扬") && directory_live == 0);
  }
  assert(directory_peak == 2 && largest_row < 150);
  puts("100 directory OOM, retry, selection and preset replacements: zero retained rows PASS");
#endif
  radio = "[]";
  assert(strstr(L("{\"city\":\"无此城市\"}", false), "没有找到") && !xz_radio_queued());
  offline = true;
  assert(strstr(L("{\"city\":\"杭州\"}", true), "暂时") && !xz_radio_queued());
  offline = false;
  assert(!xz_url_public("http://192.168.1.1/") &&
         !xz_url_public("https://cdn.org@127.0.0.1/file") && !xz_url_public("file:///etc/hosts"));
  assert(!xz_url_public("https://abc.local/file") &&
         xz_url_public("https://cdn.example.org/live/stream.mp3"));
  if (argc == 2) {
    char *g = fixture(argv[1], "geo"), *f = fixture(argv[1], "forecast"),
         *d = fixture(argv[1], "directory");
    geo = g;
    forecast = f;
    radio = d;
    now += 7200;
    assert(strstr(W("{\"city\":\"深圳\"}", false), "Open-Meteo"));
    printf("Live provider response: %s\n", answer);
    assert(strstr(L("{\"city\":\"杭州\"}", false), "杭州"));
    printf("Live directory: %s\n", answer);
    assert(strstr(P("{\"number\":1}", false), "即将播放") && xz_radio_queued());
    printf("Directory selection: %s %s\n", xz_radio_select(0)->name, xz_radio_select(0)->url);
    free(g);
    free(f);
    free(d);
  }
  xz_radio_forget();
  assert(!xz_radio_queued() && !xz_radio_select(0));
  puts("PASS: MCP, city selection/persistence, forecasts, cache/failures, "
       "city/station/ordinal/paging and directory filtering");
}
