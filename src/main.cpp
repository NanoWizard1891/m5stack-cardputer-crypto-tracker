#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <M5Cardputer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <ctype.h>
#include <math.h>
#include <time.h>

#ifndef M5CRYPTO_TARGET_NAME
#define M5CRYPTO_TARGET_NAME "M5Cardputer"
#endif

namespace {

constexpr uint32_t WIFI_TIMEOUT_MS = 18000;
constexpr uint32_t DRAW_INTERVAL_MS = 1000;
constexpr uint32_t DEFAULT_UPDATE_SEC = 30;
constexpr uint32_t MIN_PRICE_REQUEST_MS = 15000;
constexpr uint32_t MIN_CHART_REQUEST_MS = 60000;
constexpr uint32_t MIN_TICKER_REQUEST_MS = 60000;
constexpr uint32_t TICKER_SCROLL_MS = 90;
constexpr uint32_t RATE_LIMIT_BACKOFF_MS = 180000;
constexpr uint8_t SPEAKER_VOLUME = 170;
constexpr uint8_t WIFI_PAGE_SIZE = 5;
constexpr uint8_t HISTORY_SIZE = 48;
constexpr uint8_t TICKER_MAX_ITEMS = 8;

struct Coin { const char* id; const char* symbol; const char* name; };
struct Currency { const char* code; const char* label; };
struct PriceSource { const char* code; const char* label; };
struct TickerAsset { const char* id; const char* symbol; };
struct TickerSet { const char* label; const TickerAsset* assets; uint8_t count; };

const Coin COINS[] = {
  {"bitcoin","BTC","Bitcoin"}, {"ethereum","ETH","Ethereum"},
  {"solana","SOL","Solana"}, {"binancecoin","BNB","BNB"},
  {"ripple","XRP","XRP"}, {"dogecoin","DOGE","Dogecoin"},
  {"cardano","ADA","Cardano"}, {"tron","TRX","TRON"},
  {"avalanche-2","AVAX","Avalanche"}, {"chainlink","LINK","Chainlink"},
  {"polkadot","DOT","Polkadot"}, {"litecoin","LTC","Litecoin"},
  {"bitcoin-cash","BCH","Bitcoin Cash"}, {"stellar","XLM","Stellar"},
  {"uniswap","UNI","Uniswap"}, {"near","NEAR","NEAR"},
  {"aptos","APT","Aptos"}, {"arbitrum","ARB","Arbitrum"},
  {"optimism","OP","Optimism"}, {"sui","SUI","Sui"},
  {"the-open-network","TON","Toncoin"}, {"pepe","PEPE","Pepe"},
  {"shiba-inu","SHIB","Shiba Inu"},
};
const Currency CURRENCIES[] = {
  {"usd","USD"}, {"eur","EUR"}, {"rub","RUB"}, {"gbp","GBP"},
  {"jpy","JPY"}, {"btc","BTC"}, {"eth","ETH"},
};
const PriceSource SOURCES[] = {
  {"coingecko","CoinGecko"}, {"coinbase","Coinbase"}, {"binance","Binance"},
};
const TickerAsset TOP_TICKER[] = {
  {"bitcoin","BTC"}, {"ethereum","ETH"}, {"solana","SOL"}, {"binancecoin","BNB"},
  {"ripple","XRP"}, {"dogecoin","DOGE"}, {"cardano","ADA"}, {"the-open-network","TON"},
};
const TickerAsset DEFI_TICKER[] = {
  {"uniswap","UNI"}, {"chainlink","LINK"}, {"aave","AAVE"}, {"maker","MKR"},
  {"lido-dao","LDO"}, {"curve-dao-token","CRV"}, {"arbitrum","ARB"}, {"optimism","OP"},
};
const TickerAsset MEME_TICKER[] = {
  {"dogecoin","DOGE"}, {"shiba-inu","SHIB"}, {"pepe","PEPE"}, {"bonk","BONK"},
  {"dogwifcoin","WIF"}, {"floki","FLOKI"}, {"brett","BRETT"}, {"mog-coin","MOG"},
};
const TickerSet TICKER_SETS[] = {
  {"Top", TOP_TICKER, sizeof(TOP_TICKER) / sizeof(TOP_TICKER[0])},
  {"DeFi", DEFI_TICKER, sizeof(DEFI_TICKER) / sizeof(DEFI_TICKER[0])},
  {"Meme", MEME_TICKER, sizeof(MEME_TICKER) / sizeof(MEME_TICKER[0])},
  {"Selected", nullptr, 0},
};
constexpr uint8_t COIN_COUNT = sizeof(COINS) / sizeof(COINS[0]);
constexpr uint8_t CUR_COUNT = sizeof(CURRENCIES) / sizeof(CURRENCIES[0]);
constexpr uint8_t SRC_COUNT = sizeof(SOURCES) / sizeof(SOURCES[0]);
constexpr uint8_t TICKER_SET_COUNT = sizeof(TICKER_SETS) / sizeof(TICKER_SETS[0]);

enum ChartMode : uint8_t { CHART_LIVE, CHART_10M, CHART_1H, CHART_1D, CHART_1MO, CHART_COUNT };

struct AppConfig {
  String ssid, password, coingeckoKey;
  uint8_t coinIndex = 0, currencyIndex = 0, sourceIndex = 0, tickerSetIndex = 0;
  bool alertEnabled = false, alertAbove = true;
  double alertPrice = 0.0;
  uint32_t updateSec = DEFAULT_UPDATE_SEC;
};

Preferences prefs;
AppConfig cfg;
double currentPrice = NAN, previousPrice = NAN, change24h = NAN;
uint32_t lastUpdatedAt = 0, lastFetchMs = 0, lastPriceRequestMs = 0;
uint32_t lastChartRequestMs = 0, rateLimitUntilMs = 0, lastDrawMs = 0;
uint32_t lastTickerRequestMs = 0, lastTickerScrollMs = 0;
uint32_t wifiConnectStartMs = 0, wifiConnectPaintMs = 0;
uint8_t historyCount = 0, historicalCount = 0;
double priceHistory[HISTORY_SIZE] = {};
double historicalHistory[HISTORY_SIZE] = {};
ChartMode chartMode = CHART_LIVE;
bool wifiReady = false, qrMode = false, editAlertMode = false, infoMode = false;
bool wifiListMode = false, wifiPasswordMode = false, wifiConnectingMode = false;
bool pendingInitialFetch = false, alertTriggered = false;
uint16_t tickerOffset = 0;
int16_t wifiNetworkCount = 0, selectedNetwork = 0;
String selectedWifiSsid, wifiPasswordInput, alertInput, statusLine = "Booting";
String tickerText = "M Top loading...";

uint8_t activeCoin() { if (cfg.coinIndex >= COIN_COUNT) cfg.coinIndex = 0; return cfg.coinIndex; }
uint8_t activeCurrency() { if (cfg.currencyIndex >= CUR_COUNT) cfg.currencyIndex = 0; return cfg.currencyIndex; }
uint8_t activeSource() { if (cfg.sourceIndex >= SRC_COUNT) cfg.sourceIndex = 0; return cfg.sourceIndex; }
uint8_t activeTickerSet() { if (cfg.tickerSetIndex >= TICKER_SET_COUNT) cfg.tickerSetIndex = 0; return cfg.tickerSetIndex; }

int findCurrencyByCode(const String& code) {
  for (uint8_t i = 0; i < CUR_COUNT; ++i) {
    if (code.equalsIgnoreCase(CURRENCIES[i].code) || code.equalsIgnoreCase(CURRENCIES[i].label)) return i;
  }
  return -1;
}

const char* chartModeLabel() {
  switch (chartMode) {
    case CHART_10M: return "10m";
    case CHART_1H: return "1h";
    case CHART_1D: return "1d";
    case CHART_1MO: return "1mo";
    default: return "live";
  }
}

const char* tickerSetLabel() {
  return TICKER_SETS[activeTickerSet()].label;
}

uint8_t collectTickerAssets(const char* ids[], const char* symbols[], uint8_t maxItems) {
  uint8_t count = 0;
  if (activeTickerSet() != TICKER_SET_COUNT - 1) {
    const TickerSet& set = TICKER_SETS[activeTickerSet()];
    for (uint8_t i = 0; i < set.count && count < maxItems; ++i) {
      ids[count] = set.assets[i].id;
      symbols[count] = set.assets[i].symbol;
      ++count;
    }
    return count;
  }

  ids[count] = COINS[activeCoin()].id;
  symbols[count] = COINS[activeCoin()].symbol;
  ++count;
  for (uint8_t i = 0; i < sizeof(TOP_TICKER) / sizeof(TOP_TICKER[0]) && count < maxItems; ++i) {
    if (String(TOP_TICKER[i].id).equals(COINS[activeCoin()].id)) continue;
    ids[count] = TOP_TICKER[i].id;
    symbols[count] = TOP_TICKER[i].symbol;
    ++count;
  }
  return count;
}

void loadConfig() {
  cfg.ssid = prefs.getString("ssid", "");
  cfg.password = prefs.getString("pass", "");
  cfg.coingeckoKey = prefs.getString("cgkey", "");
  cfg.coinIndex = prefs.getUChar("coin", 0);
  cfg.currencyIndex = prefs.getUChar("cur", 0);
  cfg.sourceIndex = prefs.getUChar("source", 0);
  cfg.tickerSetIndex = prefs.getUChar("ticker", 0);
  cfg.alertEnabled = prefs.getBool("alert_on", false);
  cfg.alertAbove = prefs.getBool("alert_above", true);
  cfg.alertPrice = prefs.getDouble("alert_price", 0.0);
  cfg.updateSec = max<uint32_t>(15, prefs.getUInt("upd_sec", DEFAULT_UPDATE_SEC));
}

void saveConfig() {
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.password);
  prefs.putString("cgkey", cfg.coingeckoKey);
  prefs.putUChar("coin", activeCoin());
  prefs.putUChar("cur", activeCurrency());
  prefs.putUChar("source", activeSource());
  prefs.putUChar("ticker", activeTickerSet());
  prefs.putBool("alert_on", cfg.alertEnabled);
  prefs.putBool("alert_above", cfg.alertAbove);
  prefs.putDouble("alert_price", cfg.alertPrice);
  prefs.putUInt("upd_sec", cfg.updateSec);
}

void drawSmallStatus(const String& text) {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5Cardputer.Display.setTextSize(1);
  M5Cardputer.Display.setCursor(8, 8);
  M5Cardputer.Display.printf("%s Crypto\n", M5CRYPTO_TARGET_NAME);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 32);
  M5Cardputer.Display.println(text);
}

void syncClock() {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  uint32_t start = millis();
  while (time(nullptr) < 100000 && millis() - start < 800) {
    M5Cardputer.update();
    delay(20);
  }
}

void drawWifiConnecting() {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5Cardputer.Display.setTextSize(1);
  M5Cardputer.Display.setCursor(8, 8);
  M5Cardputer.Display.printf("%s WiFi\n", M5CRYPTO_TARGET_NAME);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 32);
  M5Cardputer.Display.printf("Connecting: %.18s", cfg.ssid.c_str());
  M5Cardputer.Display.setCursor(8, 48);
  M5Cardputer.Display.printf("%lus / %lus", (millis() - wifiConnectStartMs) / 1000,
                              WIFI_TIMEOUT_MS / 1000);
  M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 70);
  M5Cardputer.Display.print("Tab cancel");
}

void beginWiFiConnect() {
  if (cfg.ssid.length() == 0) return;
  wifiListMode = false;
  wifiPasswordMode = false;
  wifiConnectingMode = true;
  wifiReady = false;
  wifiConnectStartMs = millis();
  wifiConnectPaintMs = 0;
  statusLine = "WiFi connecting";
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.disconnect(false);
  delay(50);
  drawWifiConnecting();
  WiFi.begin(cfg.ssid.c_str(), cfg.password.c_str());
}

bool ensureUsdFallback() {
  if (String(CURRENCIES[activeCurrency()].code).equalsIgnoreCase("usd")) return false;
  int usd = findCurrencyByCode("usd");
  if (usd < 0) return false;
  cfg.currencyIndex = static_cast<uint8_t>(usd);
  saveConfig();
  statusLine = "Pair unsupported, USD";
  return true;
}

String upperCurrencyCode() {
  String code = CURRENCIES[activeCurrency()].label;
  code.toUpperCase();
  return code;
}

String priceUrl() {
  String url = "https://api.coingecko.com/api/v3/simple/price?ids=";
  url += COINS[activeCoin()].id;
  url += "&vs_currencies=";
  url += CURRENCIES[activeCurrency()].code;
  url += "&include_24hr_change=true&include_last_updated_at=true";
  return url;
}

String tickerUrl() {
  const char* ids[TICKER_MAX_ITEMS];
  const char* symbols[TICKER_MAX_ITEMS];
  uint8_t count = collectTickerAssets(ids, symbols, TICKER_MAX_ITEMS);
  String url = "https://api.coingecko.com/api/v3/simple/price?ids=";
  for (uint8_t i = 0; i < count; ++i) {
    if (i) url += ",";
    url += ids[i];
  }
  url += "&vs_currencies=";
  url += CURRENCIES[activeCurrency()].code;
  url += "&include_24hr_change=true";
  return url;
}

String coinbasePriceUrl() {
  String symbol = COINS[activeCoin()].symbol;
  symbol.toUpperCase();
  String url = "https://api.coinbase.com/v2/prices/";
  url += symbol + "-" + upperCurrencyCode() + "/spot";
  return url;
}

String binancePriceUrl() {
  String symbol = COINS[activeCoin()].symbol;
  symbol.toUpperCase();
  String quote = upperCurrencyCode() == "USD" ? "USDT" : upperCurrencyCode();
  return "https://api.binance.com/api/v3/ticker/price?symbol=" + symbol + quote;
}

uint32_t chartRangeSeconds() {
  switch (chartMode) {
    case CHART_10M: return 10UL * 60UL;
    case CHART_1H: return 60UL * 60UL;
    case CHART_1D: return 24UL * 60UL * 60UL;
    case CHART_1MO: return 30UL * 24UL * 60UL * 60UL;
    default: return 0;
  }
}

String marketChartRangeUrl() {
  uint32_t wallClock = time(nullptr) > 100000 ? static_cast<uint32_t>(time(nullptr)) : 0;
  uint32_t nowSec = wallClock ? wallClock : (lastUpdatedAt ? lastUpdatedAt : millis() / 1000UL);
  uint32_t range = chartRangeSeconds();
  uint32_t from = nowSec > range ? nowSec - range : 0;
  String url = "https://api.coingecko.com/api/v3/coins/";
  url += COINS[activeCoin()].id;
  url += "/market_chart/range?vs_currency=";
  url += CURRENCIES[activeCurrency()].code;
  url += "&from=" + String(from) + "&to=" + String(nowSec);
  if (chartMode == CHART_1MO) url += "&interval=daily";
  return url;
}

String tradeUrl() {
  String symbol = COINS[activeCoin()].symbol;
  symbol.toUpperCase();
  return "https://www.binance.com/en/trade/" + symbol + "_USDT?type=spot";
}

String compactPrice(double price) {
  if (isnan(price)) return "--";
  if (price >= 1000000.0) return String(price / 1000000.0, 2) + "M";
  if (price >= 100000.0) return String(price / 1000.0, 1) + "K";
  if (price >= 10000.0) return String(price, 0);
  if (price >= 1000.0) return String(price, 1);
  if (price >= 100.0) return String(price, 2);
  if (price >= 1.0) return String(price, 2);
  if (price >= 0.1) return String(price, 3);
  if (price >= 0.01) return String(price, 4);
  if (price >= 0.0001) return String(price * 1000.0, 2) + "m";
  return String(price * 1000000.0, 2) + "u";
}

void pushHistory(double price) {
  if (isnan(price)) return;
  if (historyCount < HISTORY_SIZE) {
    priceHistory[historyCount++] = price;
    return;
  }
  for (uint8_t i = 1; i < HISTORY_SIZE; ++i) priceHistory[i - 1] = priceHistory[i];
  priceHistory[HISTORY_SIZE - 1] = price;
}

bool requestJson(const String& url, JsonDocument& doc, bool coinGecko, uint32_t minMs,
                 uint32_t& lastMs) {
  if (lastMs != 0 && millis() - lastMs < minMs) {
    statusLine = "Request throttled";
    return false;
  }
  if (millis() < rateLimitUntilMs) {
    statusLine = "Rate limit wait";
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    beginWiFiConnect();
    return false;
  }
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (!http.begin(client, url)) {
    statusLine = "HTTP init failed";
    return false;
  }
  http.setTimeout(12000);
  http.addHeader("Accept", "application/json");
  if (coinGecko && cfg.coingeckoKey.length() > 0) http.addHeader("x-cg-demo-api-key", cfg.coingeckoKey);
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    if (code == 429) {
      rateLimitUntilMs = millis() + RATE_LIMIT_BACKOFF_MS;
      statusLine = "HTTP 429 wait";
    } else {
      statusLine = "HTTP " + String(code);
    }
    http.end();
    if ((code == HTTP_CODE_BAD_REQUEST || code == HTTP_CODE_NOT_FOUND) && ensureUsdFallback()) return false;
    return false;
  }
  DeserializationError error = deserializeJson(doc, http.getString());
  http.end();
  if (error) {
    statusLine = "JSON parse failed";
    return false;
  }
  lastMs = millis();
  return true;
}

bool parseCoinGeckoPrice(JsonDocument& doc, double& price, double& change, uint32_t& updated) {
  JsonVariantConst node = doc[COINS[activeCoin()].id];
  if (node.isNull()) return false;
  const char* cur = CURRENCIES[activeCurrency()].code;
  if (!node[cur].is<double>() && !node[cur].is<int>()) return false;
  price = node[cur].as<double>();
  String changeKey = String(cur) + "_24h_change";
  change = node[changeKey].is<double>() ? node[changeKey].as<double>() : NAN;
  updated = node["last_updated_at"].is<uint32_t>() ? node["last_updated_at"].as<uint32_t>() : time(nullptr);
  return true;
}

bool parseCoinbasePrice(JsonDocument& doc, double& price) {
  JsonVariantConst amount = doc["data"]["amount"];
  if (amount.isNull()) return false;
  price = String(amount.as<const char*>()).toDouble();
  return price > 0.0;
}

bool parseBinancePrice(JsonDocument& doc, double& price) {
  JsonVariantConst node = doc["price"];
  if (node.isNull()) return false;
  price = String(node.as<const char*>()).toDouble();
  return price > 0.0;
}

void fetchHistoricalChart() {
  historicalCount = 0;
  if (chartMode == CHART_LIVE) return;

  JsonDocument doc;
  if (!requestJson(marketChartRangeUrl(), doc, true, MIN_CHART_REQUEST_MS, lastChartRequestMs)) return;
  JsonArrayConst prices = doc["prices"].as<JsonArrayConst>();
  if (prices.isNull() || prices.size() == 0) {
    if (ensureUsdFallback()) lastChartRequestMs = 0;
    return;
  }

  uint16_t total = prices.size();
  uint16_t step = max<uint16_t>(1, (total + HISTORY_SIZE - 1) / HISTORY_SIZE);
  for (uint16_t i = 0; i < total && historicalCount < HISTORY_SIZE; i += step) {
    JsonArrayConst row = prices[i].as<JsonArrayConst>();
    if (!row.isNull() && row.size() > 1) {
      historicalHistory[historicalCount++] = row[1].as<double>();
    }
  }
  statusLine = String("Chart ") + chartModeLabel();
}

bool fetchPrice(bool force = false) {
  if (wifiConnectingMode || wifiListMode || wifiPasswordMode) return false;
  if (!force && millis() - lastFetchMs < cfg.updateSec * 1000UL) return false;
  if (force) lastPriceRequestMs = 0;

  JsonDocument doc;
  double price = NAN, change = NAN;
  uint32_t updated = time(nullptr);
  bool ok = false;
  bool gotDoc = false;
  uint8_t beforeCurrency = activeCurrency();
  uint8_t source = activeSource();

  if (source == 0) {
    gotDoc = requestJson(priceUrl(), doc, true, MIN_PRICE_REQUEST_MS, lastPriceRequestMs);
    ok = gotDoc && parseCoinGeckoPrice(doc, price, change, updated);
  } else if (source == 1) {
    gotDoc = requestJson(coinbasePriceUrl(), doc, false, MIN_PRICE_REQUEST_MS, lastPriceRequestMs);
    ok = gotDoc && parseCoinbasePrice(doc, price);
  } else {
    gotDoc = requestJson(binancePriceUrl(), doc, false, MIN_PRICE_REQUEST_MS, lastPriceRequestMs);
    ok = gotDoc && parseBinancePrice(doc, price);
  }

  if (!gotDoc) {
    if (activeCurrency() != beforeCurrency) {
      lastPriceRequestMs = 0;
      lastChartRequestMs = 0;
      return fetchPrice(true);
    }
    return false;
  }

  if (!ok) {
    if (ensureUsdFallback()) {
      lastPriceRequestMs = 0;
      lastChartRequestMs = 0;
      return fetchPrice(true);
    }
    statusLine = "Price unavailable";
    return false;
  }

  if (!isnan(currentPrice)) previousPrice = currentPrice;
  currentPrice = price;
  change24h = change;
  lastUpdatedAt = updated;
  lastFetchMs = millis();
  pushHistory(price);
  statusLine = String(SOURCES[activeSource()].label) + " updated";
  if (chartMode != CHART_LIVE) fetchHistoricalChart();
  return true;
}

String compactChange(double change) {
  if (isnan(change)) return "--";
  String s = change >= 0.0 ? "+" : "";
  s += String(change, fabs(change) >= 10.0 ? 1 : 2);
  s += "%";
  return s;
}

bool fetchTickerTape(bool force = false) {
  if (wifiConnectingMode || wifiListMode || wifiPasswordMode) return false;
  if (!force && lastTickerRequestMs != 0 && millis() - lastTickerRequestMs < MIN_TICKER_REQUEST_MS) return false;
  if (force) lastTickerRequestMs = 0;

  JsonDocument doc;
  if (!requestJson(tickerUrl(), doc, true, MIN_TICKER_REQUEST_MS, lastTickerRequestMs)) return false;

  const char* ids[TICKER_MAX_ITEMS];
  const char* symbols[TICKER_MAX_ITEMS];
  uint8_t count = collectTickerAssets(ids, symbols, TICKER_MAX_ITEMS);
  String line = String(tickerSetLabel()) + "  ";
  uint8_t added = 0;
  String changeKey = String(CURRENCIES[activeCurrency()].code) + "_24h_change";
  for (uint8_t i = 0; i < count; ++i) {
    JsonVariantConst node = doc[ids[i]];
    if (node.isNull() || node[CURRENCIES[activeCurrency()].code].isNull()) continue;
    double price = node[CURRENCIES[activeCurrency()].code].as<double>();
    double change = node[changeKey].is<double>() ? node[changeKey].as<double>() : NAN;
    if (added > 0) line += "  |  ";
    line += symbols[i];
    line += " ";
    line += compactPrice(price);
    line += " ";
    line += compactChange(change);
    ++added;
  }

  if (added == 0) return false;
  tickerText = line + "  |  ";
  tickerOffset = 0;
  statusLine = String("Ticker ") + tickerSetLabel();
  return true;
}

void playHappyChime() {
  const uint16_t notes[] = {880, 1175, 1397, 1760};
  M5Cardputer.Speaker.setVolume(SPEAKER_VOLUME);
  for (uint8_t i = 0; i < 4; ++i) {
    M5Cardputer.Speaker.tone(notes[i], 80);
    delay(95);
  }
}

void checkAlert() {
  if (!cfg.alertEnabled || cfg.alertPrice <= 0.0 || isnan(currentPrice)) return;
  bool hit = cfg.alertAbove ? currentPrice >= cfg.alertPrice : currentPrice <= cfg.alertPrice;
  if (hit && !alertTriggered) {
    alertTriggered = true;
    statusLine = "Alert reached";
    playHappyChime();
  }
  if (!hit) alertTriggered = false;
}

uint16_t marketColor() {
  if (isnan(previousPrice) || isnan(currentPrice)) return TFT_BLACK;
  if (currentPrice > previousPrice) return M5Cardputer.Display.color565(4, 52, 22);
  if (currentPrice < previousPrice) return M5Cardputer.Display.color565(78, 8, 12);
  return TFT_BLACK;
}

uint16_t marketAccentColor() {
  if (isnan(previousPrice) || isnan(currentPrice)) return TFT_CYAN;
  if (currentPrice > previousPrice) return TFT_GREEN;
  if (currentPrice < previousPrice) return TFT_RED;
  return TFT_CYAN;
}

void drawChart(int x, int y, int w, int h) {
  M5Cardputer.Display.drawRect(x, y, w, h, TFT_DARKGREY);
  M5Cardputer.Display.fillRect(x + 1, y + 1, w - 2, h - 2, TFT_BLACK);
  const int labelW = 34;
  const int plotX = x + labelW;
  const int plotW = w - labelW - 3;
  M5Cardputer.Display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font0);
  M5Cardputer.Display.drawString(chartModeLabel(), x + 4, y + 4);
  M5Cardputer.Display.drawFastVLine(plotX - 3, y + 3, h - 6, TFT_DARKGREY);

  const double* data = (chartMode == CHART_LIVE) ? priceHistory : historicalHistory;
  uint8_t count = (chartMode == CHART_LIVE) ? historyCount : historicalCount;
  if (count < 2) {
    M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    M5Cardputer.Display.setTextDatum(middle_center);
    M5Cardputer.Display.drawString("waiting data", plotX + plotW / 2, y + h / 2);
    M5Cardputer.Display.setTextDatum(top_left);
    return;
  }

  double mn = data[0], mx = data[0];
  for (uint8_t i = 1; i < count; ++i) {
    mn = min(mn, data[i]);
    mx = max(mx, data[i]);
  }
  if (fabs(mx - mn) < 0.0000001) mx = mn + 1.0;

  int lastX = plotX + 1;
  int lastY = y + h - 3 - static_cast<int>((data[0] - mn) * (h - 6) / (mx - mn));
  for (uint8_t i = 1; i < count; ++i) {
    int px = plotX + 1 + (plotW - 3) * i / (count - 1);
    int py = y + h - 3 - static_cast<int>((data[i] - mn) * (h - 6) / (mx - mn));
    M5Cardputer.Display.drawLine(lastX, lastY, px, py, marketAccentColor());
    M5Cardputer.Display.drawLine(lastX, lastY + 1, px, py + 1, marketAccentColor());
    lastX = px;
    lastY = py;
  }
}

void drawBoldString(const String& text, int x, int y, uint16_t color, uint16_t bg) {
  M5Cardputer.Display.setTextColor(color, bg);
  M5Cardputer.Display.drawString(text, x, y);
  M5Cardputer.Display.drawString(text, x + 1, y);
}

String pairName() {
  String symbol = COINS[activeCoin()].symbol;
  symbol.toUpperCase();
  return symbol + "/" + CURRENCIES[activeCurrency()].label;
}

void drawTickerBand() {
  const int y = 80;
  const int h = 18;
  const int screenW = M5Cardputer.Display.width();
  M5Cardputer.Display.fillRect(0, y, screenW, h, TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextSize(1);
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  String line = tickerText.length() > 0 ? tickerText : String("M ") + tickerSetLabel() + " loading...";
  int textW = M5Cardputer.Display.textWidth(line);
  int x = screenW - static_cast<int>(tickerOffset);
  M5Cardputer.Display.drawString(line, x, y + 2);
  if (x + textW + 28 < screenW) M5Cardputer.Display.drawString(line, x + textW + 32, y + 2);
}

void updateTickerScroll() {
  if (millis() - lastTickerScrollMs < TICKER_SCROLL_MS) return;
  lastTickerScrollMs = millis();
  M5Cardputer.Display.setFont(&fonts::Font2);
  int textW = M5Cardputer.Display.textWidth(tickerText.length() > 0 ? tickerText : String("M ") + tickerSetLabel());
  tickerOffset += 3;
  if (tickerOffset > textW + M5Cardputer.Display.width() + 32) tickerOffset = 0;
  drawTickerBand();
}

void drawMainScreen() {
  uint16_t bg = marketColor();
  M5Cardputer.Display.fillScreen(bg);
  M5Cardputer.Display.setTextDatum(top_left);

  M5Cardputer.Display.setFont(&fonts::FreeSansBold12pt7b);
  M5Cardputer.Display.setTextSize(1);
  drawBoldString(pairName(), 8, 24, TFT_WHITE, bg);

  String price = compactPrice(currentPrice);
  M5Cardputer.Display.setFont(&fonts::FreeSansBold18pt7b);
  int priceW = M5Cardputer.Display.textWidth(price);
  drawBoldString(price, max(88, 236 - priceW), 18, TFT_YELLOW, bg);

  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextColor(TFT_WHITE, bg);
  String meta = String("I-info W-wifi M-") + tickerSetLabel() + " G-" + chartModeLabel();
  M5Cardputer.Display.drawString(meta, 8, 65);
  drawTickerBand();
  M5Cardputer.Display.setFont(&fonts::Font0);
  M5Cardputer.Display.setTextColor(TFT_LIGHTGREY, bg);
  M5Cardputer.Display.drawString(statusLine, 8, 100);

  drawChart(6, 108, 228, 24);
}

void drawInfoScreen() {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextSize(1);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(6, 4);
  M5Cardputer.Display.printf("%s %s\n", M5CRYPTO_TARGET_NAME, pairName().c_str());
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5Cardputer.Display.println(", / coin   ;/. fiat   X source");
  M5Cardputer.Display.println("G chart    M ticker");
  M5Cardputer.Display.println("F/Space price");
  M5Cardputer.Display.println("W wifi     Tab QR");
  M5Cardputer.Display.println("T target   E alert   R above/below");
  M5Cardputer.Display.printf("Ticker: %s\n", tickerSetLabel());
  M5Cardputer.Display.printf("Src: %s  Alert: %s\n", SOURCES[activeSource()].label,
                             cfg.alertEnabled ? "on" : "off");
  M5Cardputer.Display.printf("Target: %s %.6g\n", cfg.alertAbove ? ">=" : "<=", cfg.alertPrice);
  M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5Cardputer.Display.println("I closes");
}

void drawAlertEditor() {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 8);
  M5Cardputer.Display.println("Alert price");
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 34);
  M5Cardputer.Display.print(alertInput);
  M5Cardputer.Display.setCursor(8, 72);
  M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5Cardputer.Display.print("Enter save, Tab cancel");
}

void drawQrScreen() {
  M5Cardputer.Display.fillScreen(TFT_WHITE);
  M5Cardputer.Display.qrcode(tradeUrl(), 52, 4, 128, 6);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextColor(TFT_BLACK, TFT_WHITE);
  M5Cardputer.Display.drawString(pairName(), 8, 118);
  M5Cardputer.Display.drawString("Tab back", 176, 118);
}

void drawWifiList() {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(6, 4);
  M5Cardputer.Display.printf("WiFi networks: %d\n", wifiNetworkCount);
  if (wifiNetworkCount <= 0) {
    M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    M5Cardputer.Display.println("No networks. R scan");
    return;
  }

  int first = max(0, selectedNetwork - WIFI_PAGE_SIZE / 2);
  if (first + WIFI_PAGE_SIZE > wifiNetworkCount) first = max(0, wifiNetworkCount - WIFI_PAGE_SIZE);
  for (uint8_t row = 0; row < WIFI_PAGE_SIZE && first + row < wifiNetworkCount; ++row) {
    int idx = first + row;
    uint16_t fg = (idx == selectedNetwork) ? TFT_BLACK : TFT_WHITE;
    uint16_t bg = (idx == selectedNetwork) ? TFT_YELLOW : TFT_BLACK;
    int y = 25 + row * 18;
    M5Cardputer.Display.fillRect(4, y - 1, 232, 17, bg);
    M5Cardputer.Display.setTextColor(fg, bg);
    String line = WiFi.SSID(idx);
    if (line.length() > 22) line = line.substring(0, 22);
    M5Cardputer.Display.drawString(line, 8, y);
    M5Cardputer.Display.drawString(String(WiFi.RSSI(idx)), 196, y);
  }
  M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5Cardputer.Display.drawString(";/. move  Enter  R scan  Tab", 6, 121);
}

void drawWifiPassword() {
  M5Cardputer.Display.fillScreen(TFT_BLACK);
  M5Cardputer.Display.setFont(&fonts::Font2);
  M5Cardputer.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 8);
  M5Cardputer.Display.print(selectedWifiSsid);
  M5Cardputer.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 36);
  String masked;
  for (uint8_t i = 0; i < wifiPasswordInput.length(); ++i) masked += '*';
  M5Cardputer.Display.print(masked);
  M5Cardputer.Display.setTextColor(TFT_DARKGREY, TFT_BLACK);
  M5Cardputer.Display.setCursor(8, 76);
  M5Cardputer.Display.println("Enter connect");
  M5Cardputer.Display.println("Del erase, Tab cancel");
}

void startWifiScan() {
  wifiConnectingMode = false;
  wifiPasswordMode = false;
  wifiListMode = true;
  wifiReady = false;
  statusLine = "Scanning WiFi";
  drawSmallStatus("Scanning WiFi...");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false);
  delay(80);
  wifiNetworkCount = WiFi.scanNetworks(false, true);
  selectedNetwork = 0;
  statusLine = wifiNetworkCount > 0 ? "Choose WiFi" : "No WiFi found";
  drawWifiList();
}

void resetMarketData() {
  currentPrice = NAN;
  previousPrice = NAN;
  change24h = NAN;
  historyCount = 0;
  historicalCount = 0;
  lastFetchMs = 0;
  lastPriceRequestMs = 0;
  lastChartRequestMs = 0;
  lastTickerRequestMs = 0;
  tickerOffset = 0;
  tickerText = String("M ") + tickerSetLabel() + " loading...";
}

void selectCoin(int delta) {
  cfg.coinIndex = (activeCoin() + COIN_COUNT + delta) % COIN_COUNT;
  saveConfig();
  resetMarketData();
  statusLine = "Coin changed";
  fetchPrice(true);
}

void selectCurrency(int delta) {
  cfg.currencyIndex = (activeCurrency() + CUR_COUNT + delta) % CUR_COUNT;
  saveConfig();
  resetMarketData();
  statusLine = "Currency changed";
  fetchPrice(true);
}

void selectSource() {
  cfg.sourceIndex = (activeSource() + 1) % SRC_COUNT;
  saveConfig();
  resetMarketData();
  statusLine = String("Source ") + SOURCES[activeSource()].label;
  fetchPrice(true);
}

void nextChartMode() {
  chartMode = static_cast<ChartMode>((chartMode + 1) % CHART_COUNT);
  historicalCount = 0;
  lastChartRequestMs = 0;
  if (chartMode != CHART_LIVE) fetchHistoricalChart();
}

void nextTickerSet() {
  cfg.tickerSetIndex = (activeTickerSet() + 1) % TICKER_SET_COUNT;
  saveConfig();
  lastTickerRequestMs = 0;
  tickerOffset = 0;
  tickerText = String("M ") + tickerSetLabel() + " loading...";
  statusLine = String("Ticker ") + tickerSetLabel();
  fetchTickerTape(true);
}

void handleAlertInput(const Keyboard_Class::KeysState& keys) {
  bool redraw = false;
  if (keys.enter) {
    cfg.alertPrice = alertInput.toDouble();
    cfg.alertEnabled = cfg.alertPrice > 0.0;
    saveConfig();
    editAlertMode = false;
    statusLine = "Alert saved";
    drawMainScreen();
    return;
  }
  if (keys.tab) {
    editAlertMode = false;
    drawMainScreen();
    return;
  }
  if (keys.del && alertInput.length() > 0) {
    alertInput.remove(alertInput.length() - 1);
    redraw = true;
  }
  for (char c : keys.word) {
    if ((c >= '0' && c <= '9') || c == '.') {
      if (alertInput.length() < 14) {
        alertInput += c;
        redraw = true;
      }
    }
  }
  if (redraw) drawAlertEditor();
}

void connectSelectedWifi() {
  cfg.ssid = selectedWifiSsid;
  cfg.password = wifiPasswordInput;
  saveConfig();
  beginWiFiConnect();
}

void forgetWifiConfig() {
  cfg.ssid = "";
  cfg.password = "";
  saveConfig();
  WiFi.disconnect(true);
  wifiReady = false;
  statusLine = "WiFi forgotten";
  startWifiScan();
}

void handleWifiPasswordInput(const Keyboard_Class::KeysState& keys) {
  bool redraw = false;
  if (keys.enter) {
    connectSelectedWifi();
    return;
  }
  if (keys.tab) {
    wifiPasswordMode = false;
    wifiListMode = true;
    drawWifiList();
    return;
  }
  if (keys.del && wifiPasswordInput.length() > 0) {
    wifiPasswordInput.remove(wifiPasswordInput.length() - 1);
    redraw = true;
  }
  if (keys.space && wifiPasswordInput.length() < 63) {
    wifiPasswordInput += ' ';
    redraw = true;
  }
  for (char c : keys.word) {
    if (c >= 33 && c <= 126 && wifiPasswordInput.length() < 63) {
      wifiPasswordInput += c;
      redraw = true;
    }
  }
  if (redraw) drawWifiPassword();
}

void chooseSelectedNetwork() {
  if (wifiNetworkCount <= 0) return;
  selectedWifiSsid = WiFi.SSID(selectedNetwork);
  if (WiFi.encryptionType(selectedNetwork) == WIFI_AUTH_OPEN) {
    wifiPasswordInput = "";
    connectSelectedWifi();
    return;
  }
  wifiListMode = false;
  wifiPasswordMode = true;
  wifiPasswordInput = "";
  drawWifiPassword();
}

void handleWifiListInput(const Keyboard_Class::KeysState& keys) {
  if (keys.tab) {
    wifiListMode = false;
    drawMainScreen();
    return;
  }
  if (keys.enter) {
    chooseSelectedNetwork();
    return;
  }
  if (M5Cardputer.Keyboard.isKeyPressed('r') || M5Cardputer.Keyboard.isKeyPressed('R')) {
    startWifiScan();
    return;
  }
  if (M5Cardputer.Keyboard.isKeyPressed('f') || M5Cardputer.Keyboard.isKeyPressed('F')) {
    forgetWifiConfig();
    return;
  }
  if (wifiNetworkCount <= 0) return;
  if (M5Cardputer.Keyboard.isKeyPressed(';')) {
    selectedNetwork = (selectedNetwork + wifiNetworkCount - 1) % wifiNetworkCount;
    drawWifiList();
  } else if (M5Cardputer.Keyboard.isKeyPressed('.')) {
    selectedNetwork = (selectedNetwork + 1) % wifiNetworkCount;
    drawWifiList();
  }
}

void handleWiFiConnectState() {
  if (!wifiConnectingMode) return;
  if (WiFi.status() == WL_CONNECTED) {
    wifiConnectingMode = false;
    wifiReady = true;
    statusLine = "WiFi connected";
    syncClock();
    if (pendingInitialFetch) {
      pendingInitialFetch = false;
      fetchPrice(true);
      fetchTickerTape(true);
    }
    drawMainScreen();
    return;
  }
  if (millis() - wifiConnectStartMs > WIFI_TIMEOUT_MS) {
    wifiConnectingMode = false;
    wifiReady = false;
    statusLine = "WiFi timeout";
    startWifiScan();
    return;
  }
  if (millis() - wifiConnectPaintMs > 500) {
    wifiConnectPaintMs = millis();
    drawWifiConnecting();
  }
}

void handleKeyboard() {
  if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) return;
  Keyboard_Class::KeysState keys = M5Cardputer.Keyboard.keysState();

  if (wifiConnectingMode) {
    if (keys.tab) {
      WiFi.disconnect(false);
      wifiConnectingMode = false;
      startWifiScan();
    }
    return;
  }
  if (wifiPasswordMode) {
    handleWifiPasswordInput(keys);
    return;
  }
  if (wifiListMode) {
    handleWifiListInput(keys);
    return;
  }
  if (editAlertMode) {
    handleAlertInput(keys);
    return;
  }
  if (keys.tab) {
    qrMode = !qrMode;
    if (qrMode) drawQrScreen(); else drawMainScreen();
    return;
  }
  if (qrMode) return;

  if (M5Cardputer.Keyboard.isKeyPressed('i') || M5Cardputer.Keyboard.isKeyPressed('I')) {
    infoMode = !infoMode;
    if (infoMode) drawInfoScreen(); else drawMainScreen();
    return;
  }
  if (infoMode) return;

  if (M5Cardputer.Keyboard.isKeyPressed(',')) selectCoin(-1);
  else if (M5Cardputer.Keyboard.isKeyPressed('/')) selectCoin(1);
  else if (M5Cardputer.Keyboard.isKeyPressed(';')) selectCurrency(-1);
  else if (M5Cardputer.Keyboard.isKeyPressed('.')) selectCurrency(1);
  else if (M5Cardputer.Keyboard.isKeyPressed('x') || M5Cardputer.Keyboard.isKeyPressed('X')) selectSource();
  else if (M5Cardputer.Keyboard.isKeyPressed('g') || M5Cardputer.Keyboard.isKeyPressed('G')) nextChartMode();
  else if (M5Cardputer.Keyboard.isKeyPressed('m') || M5Cardputer.Keyboard.isKeyPressed('M')) nextTickerSet();
  else if (M5Cardputer.Keyboard.isKeyPressed('w') || M5Cardputer.Keyboard.isKeyPressed('W')) startWifiScan();
  else if (M5Cardputer.Keyboard.isKeyPressed('f') || M5Cardputer.Keyboard.isKeyPressed('F') || keys.space) fetchPrice(true);
  else if (M5Cardputer.Keyboard.isKeyPressed('e') || M5Cardputer.Keyboard.isKeyPressed('E')) {
    cfg.alertEnabled = !cfg.alertEnabled;
    saveConfig();
    statusLine = cfg.alertEnabled ? "Alert on" : "Alert off";
  } else if (M5Cardputer.Keyboard.isKeyPressed('r') || M5Cardputer.Keyboard.isKeyPressed('R')) {
    cfg.alertAbove = !cfg.alertAbove;
    saveConfig();
    statusLine = cfg.alertAbove ? "Alert above" : "Alert below";
  } else if (M5Cardputer.Keyboard.isKeyPressed('t') || M5Cardputer.Keyboard.isKeyPressed('T')) {
    alertInput = cfg.alertPrice > 0.0 ? String(cfg.alertPrice, 6) : "";
    editAlertMode = true;
    drawAlertEditor();
    return;
  }
  drawMainScreen();
}

}  // namespace

void setup() {
  auto m5cfg = M5.config();
  m5cfg.fallback_board = m5::board_t::board_M5Cardputer;
  m5cfg.internal_mic = false;
  m5cfg.internal_spk = true;
  M5Cardputer.begin(m5cfg, true);
  M5Cardputer.Display.setRotation(1);
  M5Cardputer.Display.setBrightness(190);
  M5Cardputer.Display.setTextDatum(top_left);
  M5Cardputer.Speaker.setVolume(SPEAKER_VOLUME);

  prefs.begin("m5crypto", false);
  loadConfig();
  saveConfig();
  drawSmallStatus("Starting...");

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  if (cfg.ssid.length() > 0) {
    pendingInitialFetch = true;
    beginWiFiConnect();
  } else {
    startWifiScan();
  }
}

void loop() {
  M5Cardputer.update();
  handleWiFiConnectState();
  handleKeyboard();

  if (WiFi.status() == WL_CONNECTED && !wifiConnectingMode && !wifiListMode &&
      !wifiPasswordMode && !qrMode && !editAlertMode && !infoMode) {
    if (fetchPrice(false)) {
      checkAlert();
      fetchTickerTape(false);
      drawMainScreen();
    } else if (fetchTickerTape(false)) {
      drawMainScreen();
    } else if (millis() - lastDrawMs > DRAW_INTERVAL_MS) {
      lastDrawMs = millis();
      drawMainScreen();
    } else {
      updateTickerScroll();
    }
  }
  delay(5);
}
