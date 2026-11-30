#include "xz_services.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef enum { SH, SZ, BJ, HK, US } market_t;
static const char *const markets[] = {"SH", "SZ", "BJ", "HK", "US"};
static const char *const labels[] = {"沪市", "深市", "北交所", "港股", "美股"};

typedef struct {
  market_t market;
  int exchange;
  bool index;
  char code[16];
} security_t;

static bool security(const cJSON *item, security_t *out) {
  const char *id = xz_arg_text(item, "QuoteID"), *code = xz_arg_text(item, "Code");
  const char *type = xz_arg_text(item, "SecurityTypeName");
  size_t n = strlen(code);
  if (!*id || !isdigit((unsigned char)*id) || !n || n >= sizeof out->code ||
      strspn(code, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != n) return false;
  char *dot;
  long exchange = strtol(id, &dot, 10);
  if (*dot != '.' || strcmp(dot + 1, code)) return false;
  out->index = !strcmp(type, "指数");
  if (exchange == 1 && (out->index || !strcmp(type, "沪A"))) out->market = SH;
  else if (exchange == 0 && (!strcmp(type, "京A") || (out->index && !strncmp(code,"899",3)))) out->market = BJ;
  else if (exchange == 0 && (out->index || !strcmp(type, "深A"))) out->market = SZ;
  else if (exchange == 116 && !strcmp(type, "港股")) out->market = HK;
  else if (exchange >= 105 && exchange <= 107 && !strcmp(type, "美股")) out->market = US;
  else return false;
  out->exchange = (int)exchange;
  memcpy(out->code, code, n + 1);
  return true;
}

static bool market_matches(market_t market, const char *filter) {
  return !*filter || !strcasecmp(markets[market], filter) ||
         (!strcasecmp(filter, "CN") && market <= BJ);
}

static bool name_matches(const char *name, const char *term) {
  size_t n = strlen(term);
  if (strncasecmp(name, term, n)) return false;
  const char *suffix = name + n;
  return !*suffix || !strcmp(suffix, "-W") || !strcmp(suffix, "-SW") ||
         !strcmp(suffix, "股份");
}

static double number(const cJSON *obj, const char *key) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
  return cJSON_IsNumber(v) ? v->valuedouble : NAN;
}

enum { QUERY_FAILED, NEEDS_NAME, FOUND };
static int resolve(const char *term, const char *filter, security_t *out, char *reply, size_t cap) {
  char escaped[160], url[252];
  if (!xz_url_encode(escaped, sizeof escaped, term)) {
    snprintf(reply, cap, "请说股票简称或交易代码。");
    return NEEDS_NAME;
  }
  snprintf(url, sizeof url, "https://searchapi.eastmoney.com/api/suggest/get?type=14&count=5&input=%s", escaped);
  cJSON *json = xz_read_json(url, 3072);
  const cJSON *table = cJSON_GetObjectItemCaseSensitive(json, "QuotationCodeTable");
  const cJSON *rows = cJSON_GetObjectItemCaseSensitive(table, "Data"), *row;
  int result = QUERY_FAILED;
  if (number(table, "Status") != 0 || (!cJSON_IsArray(rows) && !cJSON_IsNull(rows))) goto done;

  unsigned matches = 0, candidates = 0;
  char choices[288] = "";
  cJSON_ArrayForEach(row, rows) {
    security_t s;
    if (!security(row, &s) || !market_matches(s.market, filter)) continue;
    const char *name = xz_arg_text(row, "Name");
    if (!*name || strlen(name) > 72) continue;
    if (!strcasecmp(s.code, term) || name_matches(name, term)) {
      *out = s;
      matches++;
    }
    if (candidates++ < 3) {
      size_t pos = strlen(choices);
      snprintf(choices + pos, sizeof choices - pos, "%s%s %s %s",
               pos ? "、" : "", labels[s.market], name, s.code);
    }
  }
  if (matches == 1) result = FOUND;
  else {
    if (candidates) snprintf(reply, cap, "请确认要查哪一个，可说市场和代码。%s。", choices);
    else snprintf(reply, cap, "没有找到匹配的股票或指数，请说市场和准确的名称或代码。");
    result = NEEDS_NAME;
  }
done:
  cJSON_Delete(json);
  return result;
}

static const char *price_unit(const security_t *s, const cJSON *data) {
  if (s->index) return "点";
  const char *currency = xz_arg_text(data, "f172");
  if (!strcmp(currency, "USD")) return "美元";
  if (!strcmp(currency, "HKD")) return "港元";
  if (!strcmp(currency, "CNH")) return "离岸人民币元";
  if (!strcmp(currency, "CNY") || (s->market <= BJ && (!*currency || !strcmp(currency, "-"))))
    return "人民币元";
  return NULL;
}

static bool format_quote(const security_t *s, const cJSON *root, char *reply, size_t cap) {
  const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
  const char *name = xz_arg_text(data, "f58"), *unit = price_unit(s, data);
  double price = number(data, "f43"), precision = number(data, "f59");
  double stamp = number(data, "f86"), change = number(data, "f170");
  if (number(root, "rc") != 0 || number(data, "f107") != s->exchange ||
      strcmp(s->code, xz_arg_text(data, "f57")) || !*name || strlen(name) > 72 || !unit ||
      !isfinite(price) || price <= 0 || price > 1e9 ||
      !(precision >= 0 && precision <= 6) || precision != (int)precision ||
      !(stamp >= 946684800.0 && stamp <= 4102444800.0) || stamp != (uint64_t)stamp) return false;

  uint64_t now = xz_online_seconds();
  if (now >= 946684800 && stamp > (double)now + 300) return false;
  time_t beijing = (time_t)((uint64_t)stamp + 8 * 3600);
  struct tm local;
  if (!gmtime_r(&beijing, &local)) return false;
  char delta[48] = "";
  if (isfinite(change) && fabs(change) < 100000)
    snprintf(delta, sizeof delta, "，涨跌幅 %+.2f%%", change);
  snprintf(reply, cap, "东方财富%s，%s %s（%s）%.*f %s%s。行情更新时间为北京时间 %04d-%02d-%02d %02d:%02d，报价可能延时。",
           now > (uint64_t)stamp + 86400 ? "历史报价" : "最近报价", labels[s->market],
           name, s->code, (int)precision, price, unit, delta, local.tm_year + 1900,
           local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);
  return true;
}

bool xz_stock_query(const cJSON *args, char *reply, size_t cap) {
  const char *term = xz_arg_text(args, "security"), *filter = xz_arg_text(args, "market");
  if (!*term || !strcmp(term, "大盘") || !strcmp(term, "股市")) {
    snprintf(reply, cap, "想看哪只股票或哪个指数？例如上证指数、深证成指或贵州茅台。");
    return true;
  }
  if (!strcmp(term, "茅台")) term = "贵州茅台";
  else if (!strcmp(term, "上证综指") || !strcmp(term, "沪指")) term = "上证指数";
  else if (!strcmp(term, "深成指")) term = "深证成指";
  // The same CSI 300 index is published by both exchanges.
  if (!strcmp(term, "沪深300") && (!*filter || !strcasecmp(filter, "CN"))) filter = "SH";
  snprintf(reply, cap, "行情服务暂不可用，未取得可核对的报价，请稍后再查。");
  security_t selected;
  int result = resolve(term, filter, &selected, reply, cap);
  if (result != FOUND) return result == NEEDS_NAME;
  if (xz_online_cancelled()) return false;
  char url[192];
  snprintf(url, sizeof url, "https://push2.eastmoney.com/api/qt/stock/get?secid=%d.%s&fltt=2&fields=f43,f57,f58,f59,f86,f107,f170,f172",
           selected.exchange, selected.code);
  cJSON *json = xz_read_json(url, 1024);
  bool ok = format_quote(&selected, json, reply, cap);
  cJSON_Delete(json);
  return ok;
}
