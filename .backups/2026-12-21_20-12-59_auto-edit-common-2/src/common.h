#include <Arduino.h>
#include <HTTPClient.h>
#include <StreamString.h>
#include <ctype.h>
#include <time.h>
#ifdef ESP32
#include <esp_task_wdt.h>
#endif

#include "GSONCompat.h"
extern const int max_readings;
extern const int max_dayly_readings;

// Plausible Unix timestamp (after 1973) to reject empty or broken dates.
static inline bool isPlausibleWeatherUnix(int dt) { return dt > 100000000; }

// Категории ошибок получения погоды. Значения вне диапазона HTTP-кодов
// используются для ошибок, которые возникают до/после HTTP-запроса.
enum WeatherFetchErrorCode : int16_t {
  WEATHER_ERR_NONE = 0,
  WEATHER_ERR_WIFI = -100,
  WEATHER_ERR_HTTP_BEGIN = -101,
  WEATHER_ERR_NO_MEMORY = -102,
  WEATHER_ERR_PAYLOAD_TOO_LARGE = -103,
  WEATHER_ERR_PAYLOAD_READ = -104,
  WEATHER_ERR_JSON_PARSE = -105,
  WEATHER_ERR_JSON_NO_MEMORY = -106,
  WEATHER_ERR_BAD_DATA = -107,
  WEATHER_ERR_UNSUPPORTED = -109,
  WEATHER_ERR_UNKNOWN = -110,
};

static inline void setWeatherFetchError(int16_t* outCode, String* outStr,
                                        int16_t code, const char* detail = "") {
  if (outCode) *outCode = code;
  if (outStr) *outStr = detail ? String(detail) : String();
}

// Прогнозные метки времени в декодерах хранятся как псевдолокальные
// Unix-времена: UTC-эпоха локальных часов точки. Поэтому границы локальных
// суток и часов считаем прямо по ним, без обращения к системной TZ.
static inline int weatherLocalDayIndex(int pseudoLocalDt) {
  return pseudoLocalDt > 0 ? pseudoLocalDt / 86400 : 0;
}

static inline int weatherLocalHourStart(int pseudoLocalDt) {
  return pseudoLocalDt > 0 ? (pseudoLocalDt / 3600) * 3600 : 0;
}

// Текущий псевдолокальный момент по NTP; если часы ещё не синхронизированы,
// используем переданное время из ответа API.
static inline int weatherPseudoLocalNow(int tzOffset, int fallbackPseudoLocal) {
  uint32_t now = NTP.getUnix();
  if (now > 100000000UL && now < 2147483647UL) return (int)now + tzOffset;
  return fallbackPseudoLocal;
}

// Структуры 
typedef struct { // For current Day and Day 1, 2, 3, etc
  char Time[32];
  float  High;
  float  Low;
} HL_record_type;

HL_record_type  HLReadings[max_dayly_readings];

typedef struct {
  int      Dt;
  char     Icon[4];
  char     Trend[2];
  char     Description[64];
  uint8_t  WeatherSource;
  float    lat;
  float    lon;
  float    Temperature;
  float    FeelsLike;
  float    Humidity;
  float    DewPoint;
  float    High;
  float    Low;
  float    Winddir;
  float    Windspeed;
  float    Rainfall;
  float    Snowfall;
  float    Pressure;
  int      Cloudcover;
  int      Visibility;
  int      Sunrise;
  int      Sunset;
  int      Moonrise;
  int      Moonset;
  int      Timezone;
  float    UVI;
  float    PoP;
  float    Precipitation;
  bool     IsDay;

} Forecast_record_type;

Forecast_record_type  WxConditions[1];
Forecast_record_type  WxForecast[max_readings];
Forecast_record_type  Daily[max_dayly_readings];

// Сумма осадков по почасовому прогнозу на оставшуюся часть текущих локальных
// суток: записи текущего локального дня начиная с текущего часа включительно.
static bool weatherSumRemainingToday(const Forecast_record_type* rows, int count, int nowLocalDt,
                                     float& precip, float& rain, float& snow) {
  precip = 0.0f;
  rain = 0.0f;
  snow = 0.0f;
  if (!rows || count <= 0 || !isPlausibleWeatherUnix(nowLocalDt)) return false;
  const int todayIdx = weatherLocalDayIndex(nowLocalDt);
  const int cutoff = weatherLocalHourStart(nowLocalDt);
  bool hasHourly = false;
  for (int i = 0; i < count; i++) {
    int dt = rows[i].Dt;
    if (dt <= 0) continue;
    hasHourly = true;
    if (weatherLocalDayIndex(dt) == todayIdx && dt >= cutoff) {
      precip += rows[i].Precipitation;
      rain += rows[i].Rainfall;
      snow += rows[i].Snowfall;
    }
  }
  return hasHourly;
}

// Прототипы
String ConvertUnixTime(int unix_time);
void ConvertUnixTime(int unix_time, char* output, size_t output_size);
float mm_to_inches(float value_mm);
float hPa_to_inHg(float value_hPa);
int JulianDate(int d, int m, int y);
float SumOfPrecip(float DataArray[], int readings);
String TitleCase(String text);
double NormalizedMoonPhase(int d, int m, int y);

bool ReceiveOpenMeteoWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr);
bool DecodeOpenMeteoWeather(const char* payload, size_t length, bool print,
                            int16_t* outErrCode = nullptr, String* outErrStr = nullptr);

bool ReceiveMetNoWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr);
bool DecodeMetNoWeather(const char* payload, size_t length, bool print);

bool Receive7TimerWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr);
bool Decode7TimerWeather(const char* payload, size_t length, bool print,
                         int16_t* outErrCode = nullptr, String* outErrStr = nullptr);
void SevenTimerWeatherToIcon(const char* weather, char out[4]);

bool ReceiveWeatherApiWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr);
bool ReceiveVisualCrossingWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr);
void clearWeatherData();

void WMO_to_Icon(int code, bool is_day, char out[4]);
int iso_to_unix(const char* iso);

// Общий буфер под ответ погоды. Выделяется лениво только перед запросом
// Open-Meteo/7Timer и освобождается сразу после разбора JSON, чтобы не держать
// память кучи постоянно. MET.NO и WeatherAPI разбираются потоково и этот буфер
// не используют.
static const size_t WEATHER_PAYLOAD_CAPACITY = 48 * 1024;
static char* weather_payload = nullptr;
static size_t weather_payload_capacity = 0;

static bool allocateWeatherPayload(size_t capacity = WEATHER_PAYLOAD_CAPACITY) {
  if (weather_payload) {
    if (weather_payload_capacity >= capacity) return true;
    free(weather_payload);
    weather_payload = nullptr;
    weather_payload_capacity = 0;
  }
  weather_payload = (char*)malloc(capacity);
  if (!weather_payload) return false;
  weather_payload_capacity = capacity;
  return true;
}

static void releaseWeatherPayload() {
  if (weather_payload) {
    free(weather_payload);
    weather_payload = nullptr;
  }
  weather_payload_capacity = 0;
}

class WeatherPayloadStream : public Stream {
   public:
    WeatherPayloadStream(char* buf, size_t cap) : _buf(buf), _cap(cap) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
        if (_len + size > _cap) {
            _overflow = true;
            return 0;
        }
        memcpy(_buf + _len, data, size);
        _len += size;
        return size;
    }

    size_t length() const { return _len; }
    bool overflow() const { return _overflow; }

   private:
    char* _buf;
    size_t _cap;
    size_t _len = 0;
    bool _overflow = false;
};

// -----------------------------------------------------------------------------
// HTTP-клиент с ограниченным временем чтения тела ответа.
//
// Штатный HTTPClient::writeToStream() опасен для TLS (NetworkClientSecure):
// HTTPClient::connected() вызывает available(), который у TLS блокирует
// управляющий поток в mbedtls_ssl_read() до socket-таймаута, а цикл чтения тела
// не имеет общего дедлайна. Если сервер перестал присылать тело, но не закрыл
// соединение, loopTask зависает до срабатывания task watchdog (60 с в этой
// прошивке) и плата перезагружается.
//
// Здесь цикл чтения ограничен дедлайнами по простою и по общему времени,
// периодически сбрасывается watchdog, а при таймауте сокет закрывается и
// возвращается ошибка чтения.
// -----------------------------------------------------------------------------
class BoundedHTTPClient : public HTTPClient {
   public:
    static const uint32_t kStallTimeoutMs = 8000;
    static const uint32_t kTotalTimeoutMs = 30000;

    // Заменяет HTTPClient::writeToStream: сам разбирает Content-Length и chunked,
    // но с дедлайнами и принудительным закрытием соединения.
    int writeToStream(Stream* stream) {
        if (!stream) return failWith(HTTPC_ERROR_NO_STREAM);
        if (!_client) return failWith(HTTPC_ERROR_NOT_CONNECTED);

        const uint32_t start = millis();
        uint32_t lastProgress = start;
        int result = 0;

        if (_transferEncoding == HTTPC_TE_IDENTITY) {
            int len = _size;
            result = readDataBlock(stream, len, lastProgress, start);
            if (result < 0) return failWith(result);
            if (_size > 0 && _size != result) return failWith(HTTPC_ERROR_STREAM_WRITE);
        } else if (_transferEncoding == HTTPC_TE_CHUNKED) {
            int total = 0;
            while (true) {
                if (timedOut(lastProgress, start)) return failWith(HTTPC_ERROR_READ_TIMEOUT);
                feedWatchdog();
                String chunkHeader = _client->readStringUntil('\n');
                if (chunkHeader.length() == 0) return failWith(HTTPC_ERROR_READ_TIMEOUT);
                chunkHeader.trim();
                int len = (int)strtol(chunkHeader.c_str(), NULL, 16);
                if (len > 0) {
                    int got = readDataBlock(stream, len, lastProgress, start);
                    if (got < 0) return failWith(got);
                    if (got != len) return failWith(HTTPC_ERROR_STREAM_WRITE);
                    total += got;
                } else {
                    if (_size <= 0) _size = total;
                    if (total != _size) return failWith(HTTPC_ERROR_STREAM_WRITE);
                    break;
                }
                uint8_t crlf[2];
                if (readExact(crlf, 2, lastProgress, start) != 2 || crlf[0] != '\r' || crlf[1] != '\n')
                    return failWith(HTTPC_ERROR_READ_TIMEOUT);
                feedWatchdog();
                delay(0);
            }
            result = total;
        } else {
            return failWith(HTTPC_ERROR_ENCODING);
        }

        closeConnection();
        return result;
    }

    // Аналог HTTPClient::getString() поверх ограниченного чтения.
    String getString() {
        if (_size == 0) return String();
        StreamString sstring;
        if (_size > 0) sstring.reserve(_size + 1);
        int ret = writeToStream(&sstring);
        if (ret < 0) return String();
        return sstring;
    }

   private:
    static const int kRxChunk = 1024;

    static bool timedOut(uint32_t lastProgress, uint32_t start) {
        const uint32_t now = millis();
        return (uint32_t)(now - lastProgress) > kStallTimeoutMs ||
               (uint32_t)(now - start) > kTotalTimeoutMs;
    }

    static void feedWatchdog() {
#if defined(ESP32) || defined(ARDUINO_ARCH_ESP32)
        esp_task_wdt_reset();
#endif
    }

    void closeConnection() {
        if (_client) _client->stop();
        _client = nullptr;
#ifdef HTTPCLIENT_1_1_COMPATIBLE
        if (_tcpDeprecated) {
            _tcpDeprecated.reset(nullptr);
        }
#endif
    }

    int failWith(int error) {
        closeConnection();
        return error;
    }

    int readDataBlock(Stream* stream, int len, uint32_t& lastProgress, uint32_t start) {
        int buffSize = (len > 0 && len < kRxChunk) ? len : kRxChunk;
        uint8_t* buff = (uint8_t*)malloc(buffSize);
        if (!buff) return HTTPC_ERROR_TOO_LESS_RAM;

        int bytesWritten = 0;
        while (len > 0 || len == -1) {
            feedWatchdog();
            if (timedOut(lastProgress, start)) {
                free(buff);
                return HTTPC_ERROR_READ_TIMEOUT;
            }
            int avail = _client->available();
            if (avail < 0) {
                free(buff);
                return HTTPC_ERROR_CONNECTION_LOST;
            }
            if (avail == 0) {
                // Если available() только что блокировался до socket-таймаута,
                // не вызываем connected() (это ещё один блокирующий вызов).
                if (timedOut(lastProgress, start)) {
                    free(buff);
                    return HTTPC_ERROR_READ_TIMEOUT;
                }
                if (!_client->connected()) break;
                delay(1);
                continue;
            }
            int toRead = avail;
            if (toRead > buffSize) toRead = buffSize;
            if (len > 0 && toRead > len) toRead = len;
            int n = _client->read(buff, toRead);
            if (n <= 0) {
                delay(1);
                continue;
            }
            lastProgress = millis();
            int written = (int)stream->write(buff, n);
            if (written != n) {
                if (stream->getWriteError()) stream->clearWriteError();
                delay(1);
                written += (int)stream->write(buff + written, n - written);
                if (written != n) {
                    free(buff);
                    return HTTPC_ERROR_STREAM_WRITE;
                }
            }
            bytesWritten += written;
            if (stream->getWriteError()) {
                free(buff);
                return HTTPC_ERROR_STREAM_WRITE;
            }
            if (len > 0) len -= n;
            delay(0);
        }
        free(buff);
        if (len > 0) return HTTPC_ERROR_CONNECTION_LOST;
        return bytesWritten;
    }

    size_t readExact(uint8_t* dst, size_t size, uint32_t& lastProgress, uint32_t start) {
        size_t got = 0;
        while (got < size) {
            feedWatchdog();
            if (timedOut(lastProgress, start)) return got;
            int avail = _client->available();
            if (avail < 0) return got;
            if (avail == 0) {
                if (timedOut(lastProgress, start)) return got;
                if (!_client->connected()) return got;
                delay(1);
                continue;
            }
            int want = (int)(size - got);
            if (avail < want) want = avail;
            int n = _client->read(dst + got, want);
            if (n <= 0) {
                delay(1);
                continue;
            }
            got += (size_t)n;
            lastProgress = millis();
            delay(0);
        }
        return got;
    }
};

// Читает тело HTTP-ответа в готовый буфер, не создавая String.
// BoundedHTTPClient::writeToStream сам разбирает Content-Length и chunked
// и ограничивает время чтения.
static bool receiveHttpPayload(BoundedHTTPClient& http, char* buf, size_t cap, size_t& outLen,
                               int* outError = nullptr, bool* outOverflow = nullptr) {
    WeatherPayloadStream sink(buf, cap - 1);  // оставляем место под '\0'
    int total = http.writeToStream(&sink);
    outLen = sink.length();
    if (outError) *outError = total;
    if (outOverflow) *outOverflow = sink.overflow();
    if (total < 0 || sink.overflow() || outLen == 0) return false;
    buf[outLen] = 0;
    return true;
}


//Open-Meteo.com #################################################################################
bool ReceiveOpenMeteoWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr) {
  errCode = WEATHER_ERR_NONE;
  errStr = "";
  printHeap("[OPEN-METEO] запрос");
  if (print) DEBUG(SIMBOL_WAR, "[OPEN-METEO][Receive] FreeHeap before request: ", ESP.getFreeHeap(), " bytes");

  client.stop();
  BoundedHTTPClient http;

  // Нужны все используемые на экране параметры: текущая погода,
  // 24 часа почасового прогноза и 7 дней суточного прогноза.
  // forecast_hours ограничивает только hourly и не сокращает daily.
  char uri[768];
  snprintf(uri, sizeof(uri),
           "/v1/forecast?latitude=%.5f&longitude=%.5f"
           "&current=temperature_2m,apparent_temperature,dew_point_2m,relative_humidity_2m,"
           "pressure_msl,cloud_cover,visibility,wind_speed_10m,wind_direction_10m,"
           "precipitation,rain,snowfall,weather_code,uv_index,is_day"
           "&hourly=temperature_2m,apparent_temperature,dew_point_2m,relative_humidity_2m,"
           "pressure_msl,cloud_cover,visibility,wind_speed_10m,wind_direction_10m,"
           "precipitation,rain,snowfall,weather_code,precipitation_probability,is_day"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
           "precipitation_sum,rain_sum,snowfall_sum,"
           "precipitation_probability_max,uv_index_max,sunrise,sunset"
           "&wind_speed_unit=ms&timezone=auto&forecast_days=7&forecast_hours=24",
           settings.latitude, settings.longitude);

  if (!http.begin(client, "api.open-meteo.com", 80, uri, true)) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP begin failed");
    setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN);
    return false;
  }

  http.setConnectTimeout(10000);
  http.setTimeout(15000);

  if (!allocateWeatherPayload()) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] Payload buffer allocation failed");
    setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_NO_MEMORY);
    http.end();
    client.stop();
    return false;
  }

  const int httpCode = http.GET();
  printHeap("[OPEN-METEO] HTTP-ответ получен");

  if (httpCode != HTTP_CODE_OK) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP error: ", http.errorToString(httpCode), " (code ", httpCode, ")");
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP error: ", http.errorToString(httpCode));
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] WiFi status: ", WiFi.status());
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] RSSI: ", WiFi.RSSI());
    errCode = (int16_t)httpCode;
    errStr = (httpCode < 0) ? http.errorToString(httpCode) : ("HTTP " + String(httpCode));
    http.end();
    client.stop();
    releaseWeatherPayload();
    return false;
  }

  // Тело читаем сразу в буфер, выделенный перед запросом: без String и
  // без дополнительной копии, которую раньше делал GSON.
  size_t payloadSize = 0;
  int readError = 0;
  bool payloadOverflow = false;
  if (!weather_payload) {
    setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_NO_MEMORY);
    http.end();
    client.stop();
    releaseWeatherPayload();
    return false;
  }
  if (!receiveHttpPayload(http, weather_payload, WEATHER_PAYLOAD_CAPACITY, payloadSize, &readError, &payloadOverflow)) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] Payload read failed or buffer overflow");
    if (payloadOverflow) {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_TOO_LARGE, "ответ больше 48 КБ");
    } else if (readError < 0) {
      errCode = (int16_t)readError;
      errStr = http.errorToString(readError);
    } else if (payloadSize == 0) {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_BAD_DATA, "сервер вернул пустой ответ");
    } else {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_READ);
    }
    http.end();
    client.stop();
    releaseWeatherPayload();
    return false;
  }

  // Закрываем HTTPS до разбора, освобождая память TLS для GSON.
  http.end();
  client.stop();
  printHeap("[OPEN-METEO] соединение закрыто");

  if (print) {
    DEBUG(SIMBOL_INFO, "[OPEN-METEO] Payload size: ", payloadSize, " bytes");
    DEBUG(SIMBOL_WAR, "[OPEN-METEO][Receive] FreeHeap after HTTP: ", ESP.getFreeHeap(), " bytes");
  }

  clearWeatherData();
  bool ok = DecodeOpenMeteoWeather(weather_payload, payloadSize, print, &errCode, &errStr);
  releaseWeatherPayload();
  printHeap("[OPEN-METEO] после разбора JSON");
  return ok;
}

bool DecodeOpenMeteoWeather(const char* payload, size_t length, bool print,
                            int16_t* outErrCode, String* outErrStr) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from Open-Meteo ======");

  JsonDocument doc;
  doc.reserve(length / 24 + 64);

  DeserializationError error = deserializeJson(doc, payload, length);

  if (error) {
    DEBUG(SIMBOL_ERR, "deserializeJson() failed: ", error.c_str());
    if (outErrCode || outErrStr) {
      int16_t ec = (error == DeserializationError::NoMemory)
                       ? WEATHER_ERR_JSON_NO_MEMORY
                       : WEATHER_ERR_JSON_PARSE;
      if (outErrCode) *outErrCode = ec;
      if (outErrStr) {
        *outErrStr = (ec == WEATHER_ERR_JSON_NO_MEMORY)
                         ? "недостаточно памяти для разбора JSON"
                         : "ошибка разбора JSON: " + String(error.c_str());
      }
    }
    if(print) DEBUG(SIMBOL_WAR, "[OPEN-METEO][Decode] FreeHeap: ", ESP.getFreeHeap(), " bytes");
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] Payload length: ", length, " bytes");

    char head[81];
    size_t headLen = length < 80 ? length : 80;
    memcpy(head, payload, headLen);
    head[headLen] = 0;
    DEBUG("Payload head: ", head);

    if (length > 80) {
      char tail[81];
      size_t tailLen = length < 80 ? length : 80;
      memcpy(tail, payload + length - tailLen, tailLen);
      tail[tailLen] = 0;
      DEBUG("Payload tail: ", tail);
    }

    return false;
  }

  // CURRENT conditions
  if (print) DEBUG(SIMBOL_WAR, "=== CURRENT ==============");

  JsonObject current = doc["current"];
  auto time_str = current["time"].entry.c_str();
  int curDt = iso_to_unix(time_str);
  if (!isPlausibleWeatherUnix(curDt)) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] Invalid or missing current time");
    if (print) DEBUG(SIMBOL_WAR, "[OPEN-METEO][Decode] FreeHeap: ", ESP.getFreeHeap(), " bytes");
    setWeatherFetchError(outErrCode, outErrStr, WEATHER_ERR_BAD_DATA,
                         "в ответе нет корректного времени наблюдения");
    return false;
  }

  WxConditions[0].Timezone    = doc["utc_offset_seconds"] | 0;
  WxConditions[0].Dt = curDt;
  
  WxConditions[0].lat         = doc["latitude"]  | 0.0f;
  WxConditions[0].lon         = doc["longitude"] | 0.0f;

  WxConditions[0].Temperature   = current["temperature_2m"]       | 0.0f;
  WxConditions[0].FeelsLike     = current["apparent_temperature"] | 0.0f;
  WxConditions[0].DewPoint      = current["dew_point_2m"]          | 0.0f;
  WxConditions[0].Humidity      = current["relative_humidity_2m"] | 0;
  WxConditions[0].Pressure      = current["pressure_msl"]         | 0.0f;
  WxConditions[0].Cloudcover    = current["cloud_cover"]          | 0;
  WxConditions[0].Visibility    = current["visibility"]           | 0;
  WxConditions[0].Windspeed     = current["wind_speed_10m"]       | 0.0f;
  WxConditions[0].Winddir       = current["wind_direction_10m"]   | 0.0f;
  WxConditions[0].Rainfall      = current["rain"] | current["precipitation"] | 0.0f;
  WxConditions[0].Precipitation = current["precipitation"] | 0.0f;
  WxConditions[0].Snowfall      = (current["snowfall"] | 0.0f) * 10.0f;
  WxConditions[0].UVI           = current["uv_index"] | 0.0f;

  WxConditions[0].IsDay         = current["is_day"] | 1;

  int wmo_code                  = current["weather_code"] | 0;
  bool is_day                   = current["is_day"] | 1;
  WMO_to_Icon(wmo_code, is_day, WxConditions[0].Icon);
  WxConditions[0].Description[0] = '\0';
  WxConditions[0].WeatherSource = 0;

  // Sunrise / Sunset из первого дня daily
  JsonArray sunrise_arr = doc["daily"]["sunrise"];
  JsonArray sunset_arr  = doc["daily"]["sunset"];
  if (sunrise_arr.size() > 0) {
    WxConditions[0].Sunrise = iso_to_unix(sunrise_arr[0].as<String>().c_str());
    WxConditions[0].Sunset  = iso_to_unix(sunset_arr[0].as<String>().c_str());
  } else {
    WxConditions[0].Sunrise = 0;
    WxConditions[0].Sunset  = 0;
  }

  if (print) {
    if(settings.extra_debug) DEBUG("Unix: ", WxConditions[0].Dt);
    if(settings.extra_debug) DEBUG("Timezone: ", WxConditions[0].Timezone);
    char dateBuf[40];
    ConvertUnixTime(WxConditions[0].Dt, dateBuf, sizeof(dateBuf));
    DEBUG("Date: ", dateBuf);

    if(settings.extra_debug) DEBUG("---");
    DEBUG("Temp: ", WxConditions[0].Temperature);
    if(settings.extra_debug) DEBUG("Icon: ", WxConditions[0].Icon);
    if(settings.extra_debug) DEBUG("Pres(Pa): ", WxConditions[0].Pressure);
    if(settings.extra_debug) DEBUG("Humi: ", WxConditions[0].Humidity);
    DEBUG("Rain: ", WxConditions[0].Rainfall);
    DEBUG("Snow: ", WxConditions[0].Snowfall);
  }





  // HOURLY data
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY ==============");

  JsonArray h_time = doc["hourly"]["time"];
  int h_count = min((int)h_time.size(), max_readings);

  for (int r = 0; r < h_count; r++) {
    if (print) DEBUG("Hour ", r, " --------------");

    WxForecast[r].Dt          = iso_to_unix(h_time[r].as<String>().c_str());
    WxForecast[r].Temperature = doc["hourly"]["temperature_2m"][r]       | 0.0f;
    WxForecast[r].FeelsLike   = doc["hourly"]["apparent_temperature"][r] | 0.0f;
    WxForecast[r].DewPoint    = doc["hourly"]["dew_point_2m"][r]          | 0.0f;
    WxForecast[r].Humidity    = doc["hourly"]["relative_humidity_2m"][r] | 0;
    WxForecast[r].Pressure    = doc["hourly"]["pressure_msl"][r]         | 0.0f;
    WxForecast[r].Cloudcover  = doc["hourly"]["cloud_cover"][r]          | 0;
    WxForecast[r].Visibility  = doc["hourly"]["visibility"][r]           | 0;
    WxForecast[r].Windspeed   = doc["hourly"]["wind_speed_10m"][r]       | 0.0f;
    WxForecast[r].Winddir     = doc["hourly"]["wind_direction_10m"][r]   | 0.0f;
    WxForecast[r].Rainfall    = doc["hourly"]["rain"][r]                 | 0.0f;
    WxForecast[r].Snowfall    = (doc["hourly"]["snowfall"][r] | 0.0f) * 10.0f;
    WxForecast[r].PoP         = (doc["hourly"]["precipitation_probability"][r] | 0) / 100.0f;
    WxForecast[r].Precipitation = doc["hourly"]["precipitation"][r] | 0.0f;

    int code = doc["hourly"]["weather_code"][r] | 0;
    bool is_day = doc["hourly"]["is_day"][r] | 1;
    WMO_to_Icon(code, is_day, WxForecast[r].Icon);

    if (print) {
      if(settings.extra_debug) DEBUG("Unix: ", WxForecast[r].Dt);
      char dateBuf[40];
      ConvertUnixTime(WxForecast[r].Dt, dateBuf, sizeof(dateBuf));
      DEBUG("Dt: ", dateBuf);
      DEBUG("Temp: ", WxForecast[r].Temperature);
      if(settings.extra_debug) DEBUG("Icon: ", WxForecast[r].Icon);
      DEBUG("Precip: ", WxForecast[r].Precipitation);
    }
  }

  // Обнуляем остаток массива, если данных меньше max_readings
  for (int r = h_count; r < max_readings; r++) {
    WxForecast[r].Dt = 0;
  }

  // Осадки на оставшуюся часть текущих локальных суток: почасовой прогноз
  // текущего локального дня, начиная с текущего часа включительно.
  float remainingTodayPrecip = 0.0f;
  float remainingTodayRain = 0.0f;
  float remainingTodaySnow = 0.0f;
  bool hasHourlyRemaining = weatherSumRemainingToday(
      WxForecast, h_count, curDt, remainingTodayPrecip, remainingTodayRain, remainingTodaySnow);

  // DAILY data
  if (print) DEBUG(SIMBOL_WAR, "=== DAILY ==============");

  JsonArray d_time = doc["daily"]["time"];
  int d_count = min((int)d_time.size(), max_dayly_readings);

  for (int r = 0; r < d_count; r++) {
    if (print) DEBUG("\nData for DAY - ", r, " --------------");

    Daily[r].Dt          = iso_to_unix(d_time[r].as<String>().c_str());
    Daily[r].High        = doc["daily"]["temperature_2m_max"][r] | 0.0f;
    Daily[r].Low         = doc["daily"]["temperature_2m_min"][r] | 0.0f;
    Daily[r].Rainfall    = doc["daily"]["rain_sum"][r]           | 0.0f;
    Daily[r].Snowfall    = (doc["daily"]["snowfall_sum"][r] | 0.0f) * 10.0f;
    Daily[r].PoP         = (doc["daily"]["precipitation_probability_max"][r] | 0) / 100.0f;
    Daily[r].UVI         = doc["daily"]["uv_index_max"][r]       | 0.0f;
    Daily[r].Humidity    = 0;  // нет в daily
    Daily[r].Description[0] = '\0';
    Daily[r].Precipitation = (r == 0 && hasHourlyRemaining)
                                 ? remainingTodayPrecip
                                 : (doc["daily"]["precipitation_sum"][r] | 0.0f);
    if (r == 0 && hasHourlyRemaining) {
      Daily[r].Rainfall = remainingTodayRain;
      Daily[r].Snowfall = remainingTodaySnow;
    }

    int code = doc["daily"]["weather_code"][r] | 0;
    WMO_to_Icon(code, true, Daily[r].Icon);

    if (print) {
      if(settings.extra_debug) DEBUG("Unix: ", Daily[r].Dt);
      char dateBuf[40];
      ConvertUnixTime(Daily[r].Dt, dateBuf, sizeof(dateBuf));
      DEBUG("Date: ", dateBuf);
      DEBUG("High Temp  : ", Daily[r].High);
      DEBUG("Low  Temp  : ", Daily[r].Low);
      if(settings.extra_debug) DEBUG("Icon: ", Daily[r].Icon);
      if(settings.extra_debug) DEBUG("Rain: ", Daily[r].Rainfall);
      if(settings.extra_debug) DEBUG("Snow: ", Daily[r].Snowfall);
      DEBUG("Precipitation: ", Daily[r].Precipitation);
    }
  }

  for (int r = d_count; r < max_dayly_readings; r++) {
    Daily[r].Dt = 0;
  }

  // Тренд давления
  float pressure_trend = 0.0f;
  if (max_readings >= 3 && WxForecast[2].Dt != 0) {
    pressure_trend = WxForecast[0].Pressure - WxForecast[2].Pressure;
  } else if (max_readings >= 2 && WxForecast[1].Dt != 0) {
    pressure_trend = WxForecast[0].Pressure - WxForecast[1].Pressure;
  }
  pressure_trend = ((int)(pressure_trend * 10)) / 10.0f;

  strlcpy(WxConditions[0].Trend, "=", sizeof(WxConditions[0].Trend));
  if (pressure_trend > 0) strlcpy(WxConditions[0].Trend, "+", sizeof(WxConditions[0].Trend));
  if (pressure_trend < 0) strlcpy(WxConditions[0].Trend, "-", sizeof(WxConditions[0].Trend));
  if (pressure_trend == 0) strlcpy(WxConditions[0].Trend, "0", sizeof(WxConditions[0].Trend));


  if(print) DEBUG(SIMBOL_WAR, "[OPEN-METEO][Decode] FreeHeap: ", ESP.getFreeHeap(), " bytes");
  return true;
}

bool DecodeOpenMeteoWeatherFromStringHourly(const String& payload, bool print) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from Open-Meteo ======");

  //
  JsonDocument doc;

  DeserializationError error = deserializeJson(doc, payload);

  if (error) {
    DEBUG(SIMBOL_ERR, "deserializeJson() failed: ", error.c_str());

    // Для отладки: выводим начало и конец строки, если ошибка
    if (payload.length() > 200) {
      DEBUG("Problematic part around beginning:");
      DEBUG(payload.substring(0, 200));
      DEBUG("...");
      DEBUG(payload.substring(payload.length() - 200));
    } else {
      DEBUG("Full payload (small):");
      DEBUG(payload);
    }

    return false;
  }

  // CURRENT conditions
  if (print) DEBUG(SIMBOL_WAR, "=== CURRENT conditions ===");

  JsonObject current = doc["current"];

  WxConditions[0].Timezone    = doc["utc_offset_seconds"] | 0;
  WxConditions[0].lat         = doc["latitude"]  | 0.0f;
  WxConditions[0].lon         = doc["longitude"] | 0.0f;

  WxConditions[0].Temperature = current["temperature_2m"]       | 0.0f;
  WxConditions[0].FeelsLike   = current["apparent_temperature"] | 0.0f;
  WxConditions[0].DewPoint    = current["dew_point_2m"]          | 0.0f;
  WxConditions[0].Humidity    = current["relative_humidity_2m"] | 0;
  WxConditions[0].Pressure    = current["pressure_msl"]         | 0.0f;
  WxConditions[0].Cloudcover  = current["cloud_cover"]          | 0;
  WxConditions[0].Visibility  = current["visibility"]           | 0;
  WxConditions[0].Windspeed   = (current["wind_speed_10m"] | 0.0f) / 3.6f;
  WxConditions[0].Winddir     = current["wind_direction_10m"]   | 0.0f;
  WxConditions[0].Rainfall    = current["rain"] | current["precipitation"] | 0.0f;
  WxConditions[0].Snowfall    = (current["snowfall"] | 0.0f) * 10.0f;
  WxConditions[0].UVI         = current["uv_index"] | 0.0f;

  int wmo_code = current["weather_code"] | 0;
  bool is_day  = current["is_day"] | 1;
  WMO_to_Icon(wmo_code, is_day, WxConditions[0].Icon);
  WxConditions[0].Description[0] = '\0';
  WxConditions[0].WeatherSource = 0;

  // Sunrise / Sunset из первого дня daily
  JsonArray sunrise_arr = doc["daily"]["sunrise"];
  JsonArray sunset_arr  = doc["daily"]["sunset"];
  if (sunrise_arr.size() > 0) {
    WxConditions[0].Sunrise = iso_to_unix(sunrise_arr[0].as<String>().c_str());
    WxConditions[0].Sunset  = iso_to_unix(sunset_arr[0].as<String>().c_str());
  } else {
    WxConditions[0].Sunrise = 0;
    WxConditions[0].Sunset  = 0;
  }

  if (print) {
    DEBUG("Temp: ", WxConditions[0].Temperature);
    DEBUG("Icon: ", WxConditions[0].Icon);
    DEBUG("Pres (Pa): ", WxConditions[0].Pressure);
    DEBUG("Humi: ", WxConditions[0].Humidity);
    DEBUG("Rain: ", WxConditions[0].Rainfall);
  }

  // HOURLY data
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY data ===");

  JsonArray h_time = doc["hourly"]["time"];
  int h_count = min((int)h_time.size(), max_readings);

  for (int r = 0; r < h_count; r++) {
    if (print) DEBUG("Hour ", r, " --------------");

    WxForecast[r].Dt          = iso_to_unix(h_time[r].as<String>().c_str());
    WxForecast[r].Temperature = doc["hourly"]["temperature_2m"][r]       | 0.0f;
    WxForecast[r].FeelsLike   = doc["hourly"]["apparent_temperature"][r] | 0.0f;
    WxForecast[r].DewPoint    = doc["hourly"]["dew_point_2m"][r]          | 0.0f;
    WxForecast[r].Humidity    = doc["hourly"]["relative_humidity_2m"][r] | 0;
    WxForecast[r].Pressure    = doc["hourly"]["pressure_msl"][r]         | 0.0f;
    WxForecast[r].Cloudcover  = doc["hourly"]["cloud_cover"][r]          | 0;
    WxForecast[r].Visibility  = doc["hourly"]["visibility"][r]           | 0;
    WxForecast[r].Windspeed   = (doc["hourly"]["wind_speed_10m"][r] | 0.0f) / 3.6f;
    WxForecast[r].Winddir     = doc["hourly"]["wind_direction_10m"][r]   | 0.0f;
    WxForecast[r].Rainfall    = doc["hourly"]["rain"][r]                 | 0.0f;
    WxForecast[r].Snowfall    = (doc["hourly"]["snowfall"][r] | 0.0f) * 10.0f;
    WxForecast[r].PoP         = (doc["hourly"]["precipitation_probability"][r] | 0) / 100.0f;

    int code = doc["hourly"]["weather_code"][r] | 0;
    bool is_day = doc["hourly"]["is_day"][r] | 1;
    WMO_to_Icon(code, is_day, WxForecast[r].Icon);

    if (print) {
      DEBUG("Unix: ", WxForecast[r].Dt);
      char dateBuf[40];
      ConvertUnixTime(WxForecast[r].Dt, dateBuf, sizeof(dateBuf));
      DEBUG("Dt: ", dateBuf);
      DEBUG("Temp: ", WxForecast[r].Temperature);
      DEBUG("Icon: ", WxForecast[r].Icon);
      DEBUG("Rain: ", WxForecast[r].Rainfall);
    }
  }

  // Обнуляем остаток массива, если данных меньше max_readings
  for (int r = h_count; r < max_readings; r++) {
    WxForecast[r].Dt = 0;
  }

  // DAILY data
  if (print) DEBUG(SIMBOL_WAR, "=== DAILY Data ==============");

  JsonArray d_time = doc["daily"]["time"];
  int d_count = min((int)d_time.size(), max_dayly_readings);

  for (int r = 0; r < d_count; r++) {
    if (print) DEBUG("\nData for DAY - ", r, " --------------");

    Daily[r].Dt          = iso_to_unix(d_time[r].as<String>().c_str());
    Daily[r].High        = doc["daily"]["temperature_2m_max"][r] | 0.0f;
    Daily[r].Low         = doc["daily"]["temperature_2m_min"][r] | 0.0f;
    Daily[r].Rainfall    = doc["daily"]["rain_sum"][r]           | 0.0f;
    Daily[r].Snowfall    = (doc["daily"]["snowfall_sum"][r] | 0.0f) * 10.0f;
    Daily[r].PoP         = (doc["daily"]["precipitation_probability_max"][r] | 0) / 100.0f;
    Daily[r].UVI         = doc["daily"]["uv_index_max"][r]       | 0.0f;
    Daily[r].Humidity    = 0;  // нет в daily
    Daily[r].Description[0] = '\0';

    int code = doc["daily"]["weather_code"][r] | 0;
    WMO_to_Icon(code, true, Daily[r].Icon);

    if (print) {
      DEBUG("Unix: ", Daily[r].Dt);
      char dateBuf[40];
      ConvertUnixTime(Daily[r].Dt, dateBuf, sizeof(dateBuf));
      DEBUG("Date: ", dateBuf);
      DEBUG("High   : ", Daily[r].High);
      DEBUG("Low    : ", Daily[r].Low);
      DEBUG("Icon   : ", Daily[r].Icon);
      DEBUG("Rain   : ", Daily[r].Rainfall);
    }
  }

  for (int r = d_count; r < max_dayly_readings; r++) {
    Daily[r].Dt = 0;
  }

  // Тренд давления
  float pressure_trend = 0.0f;
  if (max_readings >= 3 && WxForecast[2].Dt != 0) {
    pressure_trend = WxForecast[0].Pressure - WxForecast[2].Pressure;
  } else if (max_readings >= 2 && WxForecast[1].Dt != 0) {
    pressure_trend = WxForecast[0].Pressure - WxForecast[1].Pressure;
  }
  pressure_trend = ((int)(pressure_trend * 10)) / 10.0f;

  strlcpy(WxConditions[0].Trend, "=", sizeof(WxConditions[0].Trend));
  if (pressure_trend > 0) strlcpy(WxConditions[0].Trend, "+", sizeof(WxConditions[0].Trend));
  if (pressure_trend < 0) strlcpy(WxConditions[0].Trend, "-", sizeof(WxConditions[0].Trend));
  if (pressure_trend == 0) strlcpy(WxConditions[0].Trend, "0", sizeof(WxConditions[0].Trend));



  return true;
}

/* 
Code	Description
0	Clear sky
1, 2, 3	Mainly clear, partly cloudy, and overcast
45, 48	Fog and depositing rime fog
51, 53, 55	Drizzle: Light, moderate, and dense intensity
56, 57	Freezing Drizzle: Light and dense intensity
61, 63, 65	Rain: Slight, moderate and heavy intensity
66, 67	Freezing Rain: Light and heavy intensity
71, 73, 75	Snow fall: Slight, moderate, and heavy intensity
77	Snow grains
80, 81, 82	Rain showers: Slight, moderate, and violent
85, 86	Snow showers slight and heavy
95 *	Thunderstorm: Slight or moderate
96, 99 *	Thunderstorm with slight and heavy hail
 */
void WMO_to_Icon(int code, bool is_day, char out[4]) {
  int base = 4;
  if (code == 0) base = 1;
  else if (code == 1 || code == 2) base = 2;
  else if (code == 3) base = 3;
  else if (code >= 45 && code <= 48) base = 50;
  else if (code >= 51 && code <= 67) base = 9;
  else if (code >= 71 && code <= 77) base = 13;
  else if (code >= 80 && code <= 82) base = 10;
  else if (code >= 95 && code <= 99) base = 11;

  if (base >= 10) {
    out[0] = (char)('0' + base / 10);
    out[1] = (char)('0' + base % 10);
  } else {
    out[0] = '0';
    out[1] = (char)('0' + base);
  }
  out[2] = is_day ? 'd' : 'n';
  out[3] = '\0';
}



//MET.NO #########################################################################################
// Потоковый JSON-декодер MET.NO. Не строит DOM и не накапливает тело ответа:
// разбирает JSON по байтам, хранит только одну текущую точку и дневной аккумулятор.
class MetNoStreamDecoder {
   public:
    explicit MetNoStreamDecoder(bool print) : _print(print) {
      memset(&_point, 0, sizeof(_point));
      memset(_frames, 0, sizeof(_frames));
      _prevDay[0] = '\0';
      _dayIcon[0] = '0';
      _dayIcon[1] = '4';
      _dayIcon[2] = 'd';
      _dayIcon[3] = '\0';
    }

    bool feed(const uint8_t* data, size_t len) {
      if (_failed) return false;
      if (!len) return true;
      if (!data) return fail("null input");
      for (size_t i = 0; i < len; i++) {
        _bytes++;
        if (!feedByte((char)data[i])) return false;
      }
      return true;
    }

    bool finish() {
      if (_finished) return _result;
      _finished = true;

      if (!_failed) {
        if (_mode == MODE_STRING) fail("truncated string");
        else if (_mode == MODE_LITERAL) fail("truncated literal");
        else if (_mode == MODE_NUMBER || _numState != NUM_NONE) fail("truncated number");
        else if (!_rootCompleted || _depth != 0) fail("incomplete JSON");
        else if (!_rootIsObject) fail("root is not object");
        else if (!_sawTimeseries) fail("no timeseries");
        else if (_timeseriesCount == 0) fail("empty timeseries");
        else if (!isPlausibleWeatherUnix(WxConditions[0].Dt)) fail("missing current time");
      }

      if (_failed) {
        _result = false;
        if (_print) {
          DEBUG(SIMBOL_ERR, "[MET.NO] JSON parse failed: ", _errorMsg ? _errorMsg : "unknown");
          DEBUG(SIMBOL_ERR, "[MET.NO] Bytes received: ", (unsigned long)_bytes);
          DEBUG(SIMBOL_ERR, "[MET.NO] Points applied: ", (unsigned long)_pointsApplied);
        }
        return false;
      }

      // Завершаем последний накопленный день только после успешного конца JSON.
      if (_prevDay[0] != '\0' && _d_count < max_dayly_readings) {
        finalizeDay();
      }

      for (int i = _h_count; i < max_readings; i++) WxForecast[i].Dt = 0;
      for (int i = _d_count; i < max_dayly_readings; i++) Daily[i].Dt = 0;

      if (_print) DEBUG(SIMBOL_WAR, "[MET.NO][Decode] Done");
      _result = true;
      return true;
    }

    bool failed() const { return _failed; }
    const char* errorText() const { return _errorMsg; }
    size_t bytesReceived() const { return _bytes; }
    uint32_t pointsApplied() const { return _pointsApplied; }

   private:
    static const uint8_t METNO_MAX_DEPTH = 16;
    static const uint8_t TOKEN_CAP = 48;
    static const uint8_t FLAG_NEXT1 = 0x01;
    static const uint8_t FLAG_NEXT6 = 0x02;

    enum : uint8_t {
      CTX_ROOT = 0,
      CTX_GEOMETRY,
      CTX_COORDS,
      CTX_PROPERTIES,
      CTX_TIMESERIES,
      CTX_POINT,
      CTX_DATA,
      CTX_INSTANT,
      CTX_INSTANT_DETAILS,
      CTX_NEXT1,
      CTX_NEXT1_SUMMARY,
      CTX_NEXT1_DETAILS,
      CTX_NEXT6,
      CTX_NEXT6_SUMMARY,
      CTX_NEXT6_DETAILS,
      CTX_SKIP
    };

    enum : uint8_t {
      TGT_SKIP = 0,
      TGT_GEO_LAT,
      TGT_GEO_LON,
      TGT_GEO_H,
      TGT_TIME,
      TGT_AIR_TEMP,
      TGT_AIR_PRESSURE,
      TGT_DEW_POINT,
      TGT_HUMIDITY,
      TGT_CLOUD_FRACTION,
      TGT_WIND_SPEED,
      TGT_WIND_DIRECTION,
      TGT_NEXT1_PRECIP,
      TGT_NEXT1_SYMBOL,
      TGT_NEXT6_PRECIP,
      TGT_NEXT6_SYMBOL
    };

    enum : uint8_t { KIND_OBJ = 0, KIND_ARR = 1 };

    enum : uint8_t {
      FS_OBJ_FIRST_KEY_OR_END = 0,
      FS_OBJ_KEY,
      FS_OBJ_COLON,
      FS_OBJ_VALUE,
      FS_OBJ_COMMA_OR_END,
      FS_ARR_FIRST_VALUE_OR_END,
      FS_ARR_VALUE,
      FS_ARR_COMMA_OR_END
    };

    enum : uint8_t { SC_STRING = 0, SC_NUMBER, SC_TRUE, SC_FALSE, SC_NULL };

    enum : uint8_t { MODE_NORMAL = 0, MODE_STRING, MODE_NUMBER, MODE_LITERAL };

    enum : uint8_t {
      NUM_NONE = 0,
      NUM_SIGN,
      NUM_ZERO,
      NUM_INT,
      NUM_DOT,
      NUM_FRAC,
      NUM_EXP,
      NUM_EXP_SIGN,
      NUM_EXP_DIGITS
    };

    enum : uint8_t { STR_ESC_NONE = 0, STR_ESC_SLASH, STR_ESC_UHEX };

    struct Frame {
      uint8_t ctx;
      uint8_t kind;
      uint8_t state;
      uint16_t index;
    };

    struct MetNoPoint {
      char time[32];
      char symbol1[32];
      char symbol6[32];
      float airTemperature;
      float airPressure;
      float dewPoint;
      float relativeHumidity;
      float cloudAreaFraction;
      float windSpeed;
      float windFromDirection;
      float precip1;
      float precip6;
      uint8_t flags;
    };

    bool _print;
    bool _finished = false;
    bool _result = false;
    bool _failed = false;
    const char* _errorMsg = nullptr;
    size_t _bytes = 0;

    // JSON tokenizer / parser state
    uint8_t _mode = MODE_NORMAL;
    uint8_t _depth = 0;
    Frame _frames[METNO_MAX_DEPTH];
    bool _rootStarted = false;
    bool _rootCompleted = false;
    bool _rootIsObject = false;
    uint8_t _pendingScalar = TGT_SKIP;
    uint8_t _pendingContainer = CTX_SKIP;

    // String token buffer (только текущая строка/ключ, не весь JSON)
    char _tokBuf[TOKEN_CAP];
    uint8_t _tokLen = 0;
    bool _tokOverflow = false;
    uint8_t _strEsc = STR_ESC_NONE;
    uint8_t _strHexLeft = 0;
    uint16_t _strCode = 0;

    // Number token state
    uint8_t _numState = NUM_NONE;
    bool _numNeg = false;
    double _numMantissa = 0;
    int _numFracDigits = 0;
    int _numExpValue = 0;
    bool _numExpNeg = false;

    // Literal state
    uint8_t _litType = SC_TRUE;
    uint8_t _litPos = 0;

    // MET.NO data state
    MetNoPoint _point;
    uint32_t _activePointIndex = 0;
    uint32_t _pointsApplied = 0;
    bool _sawTimeseries = false;
    uint16_t _timeseriesCount = 0;

    bool _hasLat = false;
    bool _hasLon = false;
    bool _hasH = false;
    float _coordLat = 0.0f;
    float _coordLon = 0.0f;
    float _coordH = 0.0f;

    int _h_count = 0;
    int _d_count = 0;
    int _nowLocalDt = 0;
    float _dayHigh = -100;
    float _dayLow = 100;
    float _dayRain = 0;
    float _daySnow = 0;
    char _prevDay[11];
    char _dayIcon[4];
    bool _hourlyHeaderPrinted = false;
    bool _dailyHeaderPrinted = false;

    bool fail(const char* msg) {
      if (!_failed) {
        _failed = true;
        _errorMsg = msg;
      }
      return false;
    }

    static bool isObjectCtx(uint8_t ctx) {
      return ctx == CTX_ROOT || ctx == CTX_GEOMETRY || ctx == CTX_PROPERTIES ||
             ctx == CTX_POINT || ctx == CTX_DATA || ctx == CTX_INSTANT ||
             ctx == CTX_INSTANT_DETAILS || ctx == CTX_NEXT1 ||
             ctx == CTX_NEXT1_SUMMARY || ctx == CTX_NEXT1_DETAILS ||
             ctx == CTX_NEXT6 || ctx == CTX_NEXT6_SUMMARY ||
             ctx == CTX_NEXT6_DETAILS;
    }

    static bool isArrayCtx(uint8_t ctx) {
      return ctx == CTX_COORDS || ctx == CTX_TIMESERIES;
    }

    static void copyField(char* dst, size_t cap, const char* src) {
      if (!dst || !cap) return;
      size_t i = 0;
      if (src) {
        while (i + 1 < cap && src[i]) {
          dst[i] = src[i];
          i++;
        }
      }
      dst[i] = '\0';
    }

    static void appendUtf8(char* dst, size_t& len, size_t cap, uint16_t cp) {
      if (cp <= 0x7F) {
        if (len + 1 < cap) dst[len++] = (char)cp;
      } else if (cp <= 0x7FF) {
        if (len + 2 < cap) {
          dst[len++] = (char)(0xC0 | (cp >> 6));
          dst[len++] = (char)(0x80 | (cp & 0x3F));
        }
      } else {
        if (len + 3 < cap) {
          dst[len++] = (char)(0xE0 | (cp >> 12));
          dst[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
          dst[len++] = (char)(0x80 | (cp & 0x3F));
        }
      }
      dst[len] = '\0';
    }

    void appendTok(char c) {
      if (_tokLen + 1 < TOKEN_CAP) {
        _tokBuf[_tokLen++] = c;
        _tokBuf[_tokLen] = '\0';
      } else {
        _tokOverflow = true;
      }
    }

    void appendTokUtf8(uint16_t cp) {
      size_t len = _tokLen;
      if (cp <= 0x7F) {
        appendTok((char)cp);
        return;
      } else if (cp <= 0x7FF) {
        if (len + 2 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xC0 | (cp >> 6));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      } else {
        if (len + 3 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xE0 | (cp >> 12));
          _tokBuf[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      }
    }

    static int hexVal(char c) {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    }

    void startString() {
      _mode = MODE_STRING;
      _tokLen = 0;
      _tokBuf[0] = '\0';
      _tokOverflow = false;
      _strEsc = STR_ESC_NONE;
      _strHexLeft = 0;
      _strCode = 0;
    }

    void startLiteral(uint8_t type, char first) {
      (void)first;
      _mode = MODE_LITERAL;
      _litType = type;
      _litPos = 1;
    }

    void startNumber(char c) {
      _mode = MODE_NUMBER;
      _numNeg = false;
      _numMantissa = 0;
      _numFracDigits = 0;
      _numExpValue = 0;
      _numExpNeg = false;
      if (c == '-') {
        _numNeg = true;
        _numState = NUM_SIGN;
      } else if (c == '0') {
        _numState = NUM_ZERO;
      } else {
        _numState = NUM_INT;
        _numMantissa = (double)(c - '0');
      }
    }

    bool consumeStringByte(char c) {
      if (_strEsc == STR_ESC_NONE) {
        if (c == '"') {
          _mode = MODE_NORMAL;
          handleStringToken(_tokBuf, _tokLen, _tokOverflow);
          return !_failed;
        }
        if (c == '\\') {
          _strEsc = STR_ESC_SLASH;
          return true;
        }
        if ((unsigned char)c < 0x20) return fail("control char in string");
        appendTok(c);
        return true;
      }

      if (_strEsc == STR_ESC_SLASH) {
        switch (c) {
          case '"': appendTok('"'); break;
          case '\\': appendTok('\\'); break;
          case '/': appendTok('/'); break;
          case 'b': appendTok('\b'); break;
          case 'f': appendTok('\f'); break;
          case 'n': appendTok('\n'); break;
          case 'r': appendTok('\r'); break;
          case 't': appendTok('\t'); break;
          case 'u':
            _strEsc = STR_ESC_UHEX;
            _strHexLeft = 4;
            _strCode = 0;
            return true;
          default:
            return fail("bad string escape");
        }
        _strEsc = STR_ESC_NONE;
        return true;
      }

      // STR_ESC_UHEX
      int hv = hexVal(c);
      if (hv < 0) return fail("bad unicode escape");
      _strCode = (uint16_t)((_strCode << 4) | (uint16_t)hv);
      _strHexLeft--;
      if (_strHexLeft == 0) {
        appendTokUtf8(_strCode);
        _strEsc = STR_ESC_NONE;
      }
      return true;
    }

    bool consumeLiteralByte(char c) {
      const char* want = "null";
      if (_litType == SC_TRUE) want = "true";
      else if (_litType == SC_FALSE) want = "false";
      if (want[_litPos] == '\0' || c != want[_litPos]) return fail("invalid literal");
      _litPos++;
      if (want[_litPos] == '\0') {
        _mode = MODE_NORMAL;
        handleLiteral(_litType);
        return !_failed;
      }
      return true;
    }

    int consumeNumberByte(char c) {
      if (c >= '0' && c <= '9') {
        int d = c - '0';
        switch (_numState) {
          case NUM_SIGN:
            _numMantissa = (double)d;
            _numState = (d == 0) ? NUM_ZERO : NUM_INT;
            return 0;
          case NUM_ZERO:
            return fail("leading zero in number") ? 0 : -1;
          case NUM_INT:
            _numMantissa = _numMantissa * 10.0 + d;
            return 0;
          case NUM_DOT:
            _numMantissa = _numMantissa * 10.0 + d;
            _numFracDigits = 1;
            _numState = NUM_FRAC;
            return 0;
          case NUM_FRAC:
            if (_numFracDigits < 350) {
              _numMantissa = _numMantissa * 10.0 + d;
              _numFracDigits++;
            }
            return 0;
          case NUM_EXP:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_SIGN:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_DIGITS:
            if (_numExpValue < 10000) _numExpValue = _numExpValue * 10 + d;
            return 0;
          default:
            return -1;
        }
      }

      if (c == '.') {
        if (_numState == NUM_ZERO || _numState == NUM_INT) {
          _numState = NUM_DOT;
          return 0;
        }
        return fail("bad decimal point") ? 0 : -1;
      }

      if (c == 'e' || c == 'E') {
        if (_numState == NUM_ZERO || _numState == NUM_INT || _numState == NUM_FRAC) {
          _numState = NUM_EXP;
          _numExpValue = 0;
          _numExpNeg = false;
          return 0;
        }
        return fail("bad exponent") ? 0 : -1;
      }

      if (c == '+' || c == '-') {
        if (_numState == NUM_EXP) {
          if (c == '-') _numExpNeg = true;
          _numState = NUM_EXP_SIGN;
          return 0;
        }
        return fail("bad number sign") ? 0 : -1;
      }

      // Конец числа: следующий символ должен быть разделителем/пробелом
      // (или структурным символом; его проверит парсер при повторной обработке).
      if (_numState != NUM_ZERO && _numState != NUM_INT &&
          _numState != NUM_FRAC && _numState != NUM_EXP_DIGITS) {
        return fail("incomplete number") ? 0 : -1;
      }

      finalizeNumber();
      if (_failed) return -1;
      return 1;
    }

    void finalizeNumber() {
      int exp = (_numExpNeg ? -_numExpValue : _numExpValue) - _numFracDigits;
      double v;
      if (_numMantissa == 0.0) {
        v = 0.0;
      } else {
        v = _numMantissa;
        if (exp != 0) v *= pow(10.0, (double)exp);
      }
      if (_numNeg) v = -v;
      _numState = NUM_NONE;
      _mode = MODE_NORMAL;
      handleNumber(v);
    }

    bool feedByte(char c) {
      for (;;) {
        if (_failed) return false;

        if (_mode == MODE_STRING) return consumeStringByte(c);
        if (_mode == MODE_LITERAL) return consumeLiteralByte(c);
        if (_mode == MODE_NUMBER) {
          int r = consumeNumberByte(c);
          if (r < 0) return false;
          if (r == 0) return true;
          // число завершено, обрабатываем этот же символ как обычный
          continue;
        }

        // MODE_NORMAL
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') return true;
        if (_rootCompleted) return fail("trailing data after JSON");
        switch (c) {
          case '{': return handleBeginObj();
          case '}': return handleEndObj();
          case '[': return handleBeginArr();
          case ']': return handleEndArr();
          case ':': return handleColon();
          case ',': return handleComma();
          case '"': startString(); return true;
          case 't': startLiteral(SC_TRUE, c); return true;
          case 'f': startLiteral(SC_FALSE, c); return true;
          case 'n': startLiteral(SC_NULL, c); return true;
          default:
            if (c == '-' || (c >= '0' && c <= '9')) {
              startNumber(c);
              return true;
            }
            return fail("unexpected character");
        }
      }
    }

    bool pushFrame(uint8_t ctx, uint8_t kind) {
      if (_depth >= METNO_MAX_DEPTH) return fail("depth exceeded");
      Frame& f = _frames[_depth++];
      f.ctx = ctx;
      f.kind = kind;
      f.state = (kind == KIND_OBJ) ? FS_OBJ_FIRST_KEY_OR_END : FS_ARR_FIRST_VALUE_OR_END;
      f.index = 0;
      if (ctx == CTX_TIMESERIES) _sawTimeseries = true;
      return true;
    }

    bool handleBeginObj() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("unexpected root object");
        _rootStarted = true;
        _rootIsObject = true;
        return pushFrame(CTX_ROOT, KIND_OBJ);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("unexpected object");
        if (isObjectCtx(_pendingContainer)) ctx = _pendingContainer;
        else ctx = CTX_SKIP;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (ctx == CTX_NEXT1) _point.flags |= FLAG_NEXT1;
        else if (ctx == CTX_NEXT6) _point.flags |= FLAG_NEXT6;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("unexpected object in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (parent.ctx == CTX_TIMESERIES) {
          memset(&_point, 0, sizeof(_point));
          _activePointIndex = parent.index;
          ctx = CTX_POINT;
        } else {
          ctx = CTX_SKIP;
        }
      }

      return pushFrame(ctx, KIND_OBJ);
    }

    bool handleEndObj() {
      if (_depth == 0) return fail("unexpected }");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ) return fail("unexpected }");
      if (f.state != FS_OBJ_FIRST_KEY_OR_END && f.state != FS_OBJ_COMMA_OR_END)
        return fail("unexpected }");

      _depth--;

      if (f.ctx == CTX_POINT) {
        applyPoint(_point, _activePointIndex);
        _pointsApplied++;
      }

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("object value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("object array state");
        if (parent.ctx == CTX_TIMESERIES && f.ctx != CTX_POINT) {
          MetNoPoint empty;
          memset(&empty, 0, sizeof(empty));
          applyPoint(empty, parent.index);
          _pointsApplied++;
        }
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleBeginArr() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("unexpected root array");
        _rootStarted = true;
        return pushFrame(CTX_SKIP, KIND_ARR);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("unexpected array");
        if (isArrayCtx(_pendingContainer)) ctx = _pendingContainer;
        else ctx = CTX_SKIP;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("unexpected array in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        ctx = CTX_SKIP;
      }

      return pushFrame(ctx, KIND_ARR);
    }

    bool handleEndArr() {
      if (_depth == 0) return fail("unexpected ]");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_ARR) return fail("unexpected ]");
      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_COMMA_OR_END)
        return fail("unexpected ]");

      _depth--;
      if (f.ctx == CTX_TIMESERIES) _timeseriesCount = f.index;

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("array value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("array array state");
        if (parent.ctx == CTX_TIMESERIES) {
          MetNoPoint empty;
          memset(&empty, 0, sizeof(empty));
          applyPoint(empty, parent.index);
          _pointsApplied++;
        }
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleColon() {
      if (_depth == 0) return fail("unexpected :");
      Frame& f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ || f.state != FS_OBJ_COLON) return fail("unexpected :");
      f.state = FS_OBJ_VALUE;
      return true;
    }

    bool handleComma() {
      if (_depth == 0) return fail("unexpected ,");
      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ && f.state == FS_OBJ_COMMA_OR_END) {
        f.state = FS_OBJ_KEY;
        return true;
      }
      if (f.kind == KIND_ARR && f.state == FS_ARR_COMMA_OR_END) {
        f.state = FS_ARR_VALUE;
        return true;
      }
      return fail("unexpected ,");
    }

    void classifyKey(uint8_t parentCtx, const char* key, size_t len, bool overflow) {
      _pendingScalar = TGT_SKIP;
      _pendingContainer = CTX_SKIP;
      if (overflow) return;
      if (strlen(key) != len) return;

      if (parentCtx == CTX_ROOT) {
        if (!strcmp(key, "geometry")) _pendingContainer = CTX_GEOMETRY;
        else if (!strcmp(key, "properties")) _pendingContainer = CTX_PROPERTIES;
      } else if (parentCtx == CTX_GEOMETRY) {
        if (!strcmp(key, "coordinates")) _pendingContainer = CTX_COORDS;
      } else if (parentCtx == CTX_PROPERTIES) {
        if (!strcmp(key, "timeseries")) _pendingContainer = CTX_TIMESERIES;
      } else if (parentCtx == CTX_POINT) {
        if (!strcmp(key, "time")) _pendingScalar = TGT_TIME;
        else if (!strcmp(key, "data")) _pendingContainer = CTX_DATA;
      } else if (parentCtx == CTX_DATA) {
        if (!strcmp(key, "instant")) _pendingContainer = CTX_INSTANT;
        else if (!strcmp(key, "next_1_hours")) _pendingContainer = CTX_NEXT1;
        else if (!strcmp(key, "next_6_hours")) _pendingContainer = CTX_NEXT6;
      } else if (parentCtx == CTX_INSTANT) {
        if (!strcmp(key, "details")) _pendingContainer = CTX_INSTANT_DETAILS;
      } else if (parentCtx == CTX_INSTANT_DETAILS) {
        if (!strcmp(key, "air_temperature")) _pendingScalar = TGT_AIR_TEMP;
        else if (!strcmp(key, "air_pressure_at_sea_level")) _pendingScalar = TGT_AIR_PRESSURE;
        else if (!strcmp(key, "dew_point_temperature")) _pendingScalar = TGT_DEW_POINT;
        else if (!strcmp(key, "relative_humidity")) _pendingScalar = TGT_HUMIDITY;
        else if (!strcmp(key, "cloud_area_fraction")) _pendingScalar = TGT_CLOUD_FRACTION;
        else if (!strcmp(key, "wind_speed")) _pendingScalar = TGT_WIND_SPEED;
        else if (!strcmp(key, "wind_from_direction")) _pendingScalar = TGT_WIND_DIRECTION;
      } else if (parentCtx == CTX_NEXT1) {
        if (!strcmp(key, "summary")) _pendingContainer = CTX_NEXT1_SUMMARY;
        else if (!strcmp(key, "details")) _pendingContainer = CTX_NEXT1_DETAILS;
      } else if (parentCtx == CTX_NEXT1_SUMMARY) {
        if (!strcmp(key, "symbol_code")) _pendingScalar = TGT_NEXT1_SYMBOL;
      } else if (parentCtx == CTX_NEXT1_DETAILS) {
        if (!strcmp(key, "precipitation_amount")) _pendingScalar = TGT_NEXT1_PRECIP;
      } else if (parentCtx == CTX_NEXT6) {
        if (!strcmp(key, "summary")) _pendingContainer = CTX_NEXT6_SUMMARY;
        else if (!strcmp(key, "details")) _pendingContainer = CTX_NEXT6_DETAILS;
      } else if (parentCtx == CTX_NEXT6_SUMMARY) {
        if (!strcmp(key, "symbol_code")) _pendingScalar = TGT_NEXT6_SYMBOL;
      } else if (parentCtx == CTX_NEXT6_DETAILS) {
        if (!strcmp(key, "precipitation_amount")) _pendingScalar = TGT_NEXT6_PRECIP;
      }
    }

    bool handleStringToken(const char* s, size_t len, bool overflow) {
      if (_depth > 0) {
        Frame& f = _frames[_depth - 1];
        if (f.kind == KIND_OBJ &&
            (f.state == FS_OBJ_FIRST_KEY_OR_END || f.state == FS_OBJ_KEY)) {
          f.state = FS_OBJ_COLON;
          classifyKey(f.ctx, s, len, overflow);
          return true;
        }
      }
      return handleScalar(SC_STRING, s, len, 0.0);
    }

    bool handleNumber(double v) {
      return handleScalar(SC_NUMBER, nullptr, 0, v);
    }

    bool handleLiteral(uint8_t kind) {
      return handleScalar(kind, nullptr, 0, 0.0);
    }

    bool handleScalar(uint8_t kind, const char* s, size_t len, double num) {
      if (_depth == 0) return fail("unexpected scalar");

      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ) {
        if (f.state != FS_OBJ_VALUE) return fail("unexpected value");
        uint8_t target = _pendingScalar;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (target != TGT_SKIP) applyScalarTarget(target, kind, s, len, num);
        f.state = FS_OBJ_COMMA_OR_END;
        return true;
      }

      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_VALUE)
        return fail("unexpected array value");

      if (kind == SC_NUMBER && f.ctx == CTX_COORDS) {
        if (f.index == 0) {
          _coordLon = (float)num;
          _hasLon = true;
        } else if (f.index == 1) {
          _coordLat = (float)num;
          _hasLat = true;
        } else if (f.index == 2) {
          _coordH = (float)num;
          _hasH = true;
        }
      } else if (f.ctx == CTX_TIMESERIES) {
        MetNoPoint empty;
        memset(&empty, 0, sizeof(empty));
        applyPoint(empty, f.index);
        _pointsApplied++;
      }

      f.state = FS_ARR_COMMA_OR_END;
      f.index++;
      return true;
    }

    void applyScalarTarget(uint8_t target, uint8_t kind, const char* s, size_t len, double num) {
      (void)len;
      if (kind == SC_STRING) {
        if (!s) return;
        switch (target) {
          case TGT_TIME: copyField(_point.time, sizeof(_point.time), s); break;
          case TGT_NEXT1_SYMBOL: copyField(_point.symbol1, sizeof(_point.symbol1), s); break;
          case TGT_NEXT6_SYMBOL: copyField(_point.symbol6, sizeof(_point.symbol6), s); break;
          default: break;
        }
        return;
      }
      if (kind != SC_NUMBER) return;

      switch (target) {
        case TGT_GEO_LAT: _coordLat = (float)num; _hasLat = true; break;
        case TGT_GEO_LON: _coordLon = (float)num; _hasLon = true; break;
        case TGT_GEO_H: _coordH = (float)num; _hasH = true; break;
        case TGT_AIR_TEMP: _point.airTemperature = (float)num; break;
        case TGT_AIR_PRESSURE: _point.airPressure = (float)num; break;
        case TGT_DEW_POINT: _point.dewPoint = (float)num; break;
        case TGT_HUMIDITY: _point.relativeHumidity = (float)num; break;
        case TGT_CLOUD_FRACTION: _point.cloudAreaFraction = (float)num; break;
        case TGT_WIND_SPEED: _point.windSpeed = (float)num; break;
        case TGT_WIND_DIRECTION: _point.windFromDirection = (float)num; break;
        case TGT_NEXT1_PRECIP: _point.precip1 = (float)num; break;
        case TGT_NEXT6_PRECIP: _point.precip6 = (float)num; break;
        default: break;
      }
    }

    static void symbolToIcon(const char* symbol, char out[4]) {
      const bool isNight = strstr(symbol, "_night") != nullptr;
      const char* code = "04";
      if (strstr(symbol, "thunder")) code = "11";
      else if (strstr(symbol, "snow")) code = "13";
      else if (strstr(symbol, "sleet")) code = "13";
      else if (strstr(symbol, "showers")) code = "09";
      else if (strstr(symbol, "rain")) code = "10";
      else if (strstr(symbol, "fog")) code = "50";
      else if (strstr(symbol, "clearsky")) code = "01";
      else if (strstr(symbol, "fair")) code = "02";
      else if (strstr(symbol, "partlycloudy")) code = "03";
      out[0] = code[0];
      out[1] = code[1];
      out[2] = isNight ? 'n' : 'd';
      out[3] = '\0';
    }

    static int dayNoonUnix(const char* day) {
      char buf[20];
      size_t n = 0;
      while (n < 10 && day[n]) {
        buf[n] = day[n];
        n++;
      }
      const char suffix[] = "T12:00:00";
      memcpy(buf + n, suffix, sizeof(suffix));
      return iso_to_unix(buf);
    }

    void printDayDebug(int idx) {
      if (!_print) return;
      DEBUG("=== DAY ", idx, " ===");
      char dateBuf[40];
      ConvertUnixTime(Daily[idx].Dt, dateBuf, sizeof(dateBuf));
      DEBUG("Date: ", dateBuf);
      DEBUG("High: ", Daily[idx].High);
      DEBUG("Low : ", Daily[idx].Low);
      DEBUG("Rain: ", Daily[idx].Rainfall);
      DEBUG("Snow: ", Daily[idx].Snowfall);
      DEBUG("Total Precip: ", Daily[idx].Precipitation);
      DEBUG("Icon: ", Daily[idx].Icon);
      DEBUG("--------------------------");
    }

    void finalizeDay() {
      if (_d_count >= max_dayly_readings) return;
      Daily[_d_count].Dt = dayNoonUnix(_prevDay);
      Daily[_d_count].High = _dayHigh;
      Daily[_d_count].Low = _dayLow;
      Daily[_d_count].Rainfall = _dayRain;
      Daily[_d_count].Snowfall = _daySnow;
      Daily[_d_count].Precipitation = _dayRain + _daySnow;
      strlcpy(Daily[_d_count].Icon, _dayIcon, sizeof(Daily[_d_count].Icon));
      if (_print) printDayDebug(_d_count);
      _d_count++;

      _dayHigh = -100;
      _dayLow = 100;
      _dayRain = 0;
      _daySnow = 0;
      _dayIcon[0] = '0';
      _dayIcon[1] = '4';
      _dayIcon[2] = 'd';
      _dayIcon[3] = '\0';
    }

    void applyPoint(const MetNoPoint& point, uint32_t index) {
      const float g = 9.81f;
      const float R = 287.0f;
      const float lat = _hasLat ? _coordLat : settings.latitude;
      const float lon = _hasLon ? _coordLon : settings.longitude;
      const float h = _hasH ? _coordH : 0.0f;
      const bool hasNext1 = (point.flags & FLAG_NEXT1) != 0;
      const bool hasNext6 = (point.flags & FLAG_NEXT6) != 0;

      // ==================== CURRENT ====================
      if (index == 0) {
        if (_print) DEBUG(SIMBOL_WAR, "=== CURRENT ===");

        float tC = point.airTemperature;
        float tK = tC + 273.15f;
        float p0 = point.airPressure;
        float p = p0 * expf(-(g * h) / (R * tK));

        WxConditions[0].Dt = iso_to_unix(point.time) + settings.timeZone * 3600;
        WxConditions[0].Timezone = settings.timeZone * 3600;
        WxConditions[0].lat = lat;
        WxConditions[0].lon = lon;

        WxConditions[0].Temperature = tC;
        WxConditions[0].FeelsLike = tC;
        WxConditions[0].DewPoint = point.dewPoint;
        WxConditions[0].Humidity = (int)point.relativeHumidity;
        WxConditions[0].Pressure = p;

        WxConditions[0].Cloudcover = (int)point.cloudAreaFraction;
        WxConditions[0].Windspeed = point.windSpeed;
        WxConditions[0].Winddir = point.windFromDirection;
        WxConditions[0].Visibility = 0;
        WxConditions[0].UVI = 0.0f;

        if (hasNext1) {
          float precip = point.precip1;
          const char* symbol = point.symbol1;

          WxConditions[0].Precipitation = precip;
          if (strstr(symbol, "snow")) {
            WxConditions[0].Snowfall = precip;
            WxConditions[0].Rainfall = 0.0f;
          } else if (strstr(symbol, "sleet")) {
            WxConditions[0].Snowfall = precip * 0.5f;
            WxConditions[0].Rainfall = precip * 0.5f;
          } else {
            WxConditions[0].Rainfall = precip;
            WxConditions[0].Snowfall = 0.0f;
          }

          char icon[4];
          symbolToIcon(symbol, icon);
          strlcpy(WxConditions[0].Icon, icon, sizeof(WxConditions[0].Icon));
        } else {
          WxConditions[0].Rainfall = 0;
          WxConditions[0].Snowfall = 0;
          WxConditions[0].Precipitation = 0;
          strlcpy(WxConditions[0].Icon, "04d", sizeof(WxConditions[0].Icon));
        }

        if (_print) {
          DEBUG("Temp: ", WxConditions[0].Temperature);
          DEBUG("Icon: ", WxConditions[0].Icon);
          DEBUG("Rain (1h): ", WxConditions[0].Rainfall);
          DEBUG("Snow (1h): ", WxConditions[0].Snowfall);
        }
      }

      // ==================== HOURLY ====================
      if (hasNext1 && _h_count < max_readings) {
        if (_print && !_hourlyHeaderPrinted) {
          DEBUG(SIMBOL_WAR, "=== HOURLY ===");
          _hourlyHeaderPrinted = true;
        }

        float tC = point.airTemperature;
        float tK = tC + 273.15f;
        float p0 = point.airPressure;
        float p = p0 * expf(-(g * h) / (R * tK));

        WxForecast[_h_count].Dt = iso_to_unix(point.time);
        WxForecast[_h_count].Temperature = tC;
        WxForecast[_h_count].FeelsLike = tC;
        WxForecast[_h_count].Humidity = (int)point.relativeHumidity;
        WxForecast[_h_count].Pressure = p;
        WxForecast[_h_count].Cloudcover = (int)point.cloudAreaFraction;
        WxForecast[_h_count].Windspeed = point.windSpeed;
        WxForecast[_h_count].Winddir = point.windFromDirection;

        float precip = point.precip1;
        const char* symbol = point.symbol1;

        WxForecast[_h_count].Precipitation = precip;
        if (strstr(symbol, "snow")) {
          WxForecast[_h_count].Snowfall = precip;
          WxForecast[_h_count].Rainfall = 0.0f;
        } else if (strstr(symbol, "sleet")) {
          WxForecast[_h_count].Snowfall = precip * 0.5f;
          WxForecast[_h_count].Rainfall = precip * 0.5f;
        } else {
          WxForecast[_h_count].Rainfall = precip;
          WxForecast[_h_count].Snowfall = 0.0f;
        }

        char icon[4];
        symbolToIcon(symbol, icon);
        strlcpy(WxForecast[_h_count].Icon, icon, sizeof(WxForecast[_h_count].Icon));
        _h_count++;
      }

      // ==================== DAILY ====================
      if (_d_count < max_dayly_readings) {
        if (_print && !_dailyHeaderPrinted) {
          DEBUG(SIMBOL_WAR, "=== DAILY ===");
          _dailyHeaderPrinted = true;
        }

        const int tzOffset = settings.timeZone * 3600;
        const int pointLocalDt = iso_to_unix(point.time) + tzOffset;
        if (pointLocalDt <= 0) return;

        if (_nowLocalDt <= 0) {
          _nowLocalDt = weatherPseudoLocalNow(tzOffset, pointLocalDt);
        }
        const int nowDayIdx = weatherLocalDayIndex(_nowLocalDt);
        const int pointDayIdx = weatherLocalDayIndex(pointLocalDt);
        if (pointDayIdx < nowDayIdx) return;

        char day[11];
        time_t localTime = (time_t)pointLocalDt;
        struct tm localTm;
        if (!gmtime_r(&localTime, &localTm)) return;
        strftime(day, sizeof(day), "%Y-%m-%d", &localTm);

        if (_prevDay[0] != '\0' && strcmp(day, _prevDay) != 0) {
          finalizeDay();
        }

        if (_d_count < max_dayly_readings) {
          copyField(_prevDay, sizeof(_prevDay), day);

          float t = point.airTemperature;
          if (t > _dayHigh) _dayHigh = t;
          if (t < _dayLow) _dayLow = t;

          float precip = 0;
          const char* symbol = "";
          // Для одного интервала берём только next_1_hours, если он есть:
          // next_6_hours на той же точке перекрывает следующие часы.
          if (hasNext1) {
            precip = point.precip1;
            symbol = point.symbol1;
          } else if (hasNext6) {
            precip = point.precip6;
            symbol = point.symbol6;
          }

          const int bucketHours = hasNext1 ? 1 : (hasNext6 ? 6 : 0);
          float includeRatio = 0.0f;
          if (bucketHours > 0) {
            if (pointDayIdx > nowDayIdx) {
              includeRatio = 1.0f;
            } else if (pointDayIdx == nowDayIdx) {
              // Для текущих локальных суток учитываем только пересечение
              // интервала точки с остатком дня начиная с текущего часа.
              const int bucketSec = bucketHours * 3600;
              const int bucketStart = pointLocalDt;
              const int bucketEnd = bucketStart + bucketSec;
              const int dayEnd = (nowDayIdx + 1) * 86400;
              const int cutoff = weatherLocalHourStart(_nowLocalDt);
              const int overlapStart = bucketStart > cutoff ? bucketStart : cutoff;
              const int overlapEnd = bucketEnd < dayEnd ? bucketEnd : dayEnd;
              if (overlapEnd > overlapStart) {
                includeRatio = (float)(overlapEnd - overlapStart) / (float)bucketSec;
              }
            }
          }
          if (includeRatio > 0.0f) {
            const float amount = precip * includeRatio;
            if (strstr(symbol, "snow")) {
              _daySnow += amount;
            } else {
              _dayRain += amount;
            }
          }

          if (strstr(point.time, "12:00") && symbol[0] != '\0') {
            char icon[4];
            symbolToIcon(symbol, icon);
            memcpy(_dayIcon, icon, 4);
          }
        }
      }
    }
};

class MetNoDecodeSink : public Stream {
   public:
    explicit MetNoDecodeSink(MetNoStreamDecoder& decoder) : _decoder(decoder) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
      if (_failed || _decoder.failed()) {
        _failed = true;
        return 0;
      }
      if (!_decoder.feed(data, size)) {
        _failed = true;
        return 0;
      }
      return size;
    }

    bool failed() const { return _failed; }

   private:
    MetNoStreamDecoder& _decoder;
    bool _failed = false;
};

bool ReceiveMetNoWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr) {
  errCode = WEATHER_ERR_NONE;
  errStr = "";
  printHeap("[MET.NO] запрос");
  client.stop();
  if(print) DEBUG(SIMBOL_WAR, "[MET.NO][Receive] FreeHeap: ", ESP.getFreeHeap(), " bytes");
  BoundedHTTPClient http;

  char url[192];
  snprintf(url, sizeof(url),
           "https://api.met.no/weatherapi/locationforecast/2.0/compact?lat=%.4f&lon=%.4f",
           settings.latitude, settings.longitude);

  if (!http.begin(url)) {   
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP begin failed");
    setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN);
    return false;
  }

  static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
  http.setUserAgent(userAgent);
  http.addHeader("Accept", "application/json");
  // Ответ MET.NO весит около 40 КБ, поэтому даём TLS/HTTP больше времени.
  http.setConnectTimeout(10000);
  http.setTimeout(15000);

  if(print) DEBUG(SIMBOL_INFO, "[MET.NO] Url: ", url);
  if(print) DEBUG(SIMBOL_INFO, "[MET.NO] User-Agent: ", userAgent);

  int httpCode = http.GET();
  printHeap("[MET.NO] HTTP-ответ получен");

  if (httpCode == HTTP_CODE_OK) {
    clearWeatherData();
    MetNoStreamDecoder decoder(print);
    MetNoDecodeSink sink(decoder);

    // Тело ответа разбирается по мере чтения: без GSON DOM и без
    // сохранения всего ответа в weather_payload.
    int streamed = http.writeToStream(&sink);

    // writeToStream уже разрывает соединение, но end/stop гарантируют
    // закрытие HTTP/TLS до финализации и возврата результата.
    http.end();
    client.stop();
    printHeap("[MET.NO] соединение закрыто");

    if (streamed < 0 || sink.failed() || decoder.failed()) {
      if (print) {
        DEBUG(SIMBOL_ERR, "[MET.NO] Stream read/decode failed");
        if (decoder.errorText()) DEBUG(SIMBOL_ERR, decoder.errorText());
        else if (streamed < 0) DEBUG(SIMBOL_ERR, http.errorToString(streamed));
        DEBUG(SIMBOL_ERR, "[MET.NO] Bytes received: ", decoder.bytesReceived());
      }
      if (decoder.errorText()) {
        String detail = decoder.errorText();
        bool badData = detail.indexOf("timeseries") >= 0 || detail.indexOf("current time") >= 0;
        setWeatherFetchError(&errCode, &errStr, badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                             detail.c_str());
      } else if (streamed < 0) {
        errCode = (int16_t)streamed;
        errStr = http.errorToString(streamed);
      } else if (sink.failed()) {
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_READ, "ошибка сохранения ответа");
      } else {
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_UNKNOWN);
      }
      return false;
    }

    if (print) DEBUG(SIMBOL_INFO, "[MET.NO] Payload size: ", decoder.bytesReceived(), " bytes");
    bool ok = decoder.finish();
    if (!ok) {
      if (decoder.errorText()) {
        String detail = decoder.errorText();
        bool badData = detail.indexOf("timeseries") >= 0 || detail.indexOf("current time") >= 0;
        setWeatherFetchError(&errCode, &errStr, badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                             detail.c_str());
      } else {
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_JSON_PARSE);
      }
    }
    printHeap("[MET.NO] после разбора JSON");
    return ok;
  } 
  else {
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP error code: ", httpCode, "");
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP error: ", http.errorToString(httpCode));
    DEBUG(SIMBOL_ERR, "[MET.NO] WiFi status: ", WiFi.status());
    DEBUG(SIMBOL_ERR, "[MET.NO] RSSI: ", WiFi.RSSI());
    errCode = (int16_t)httpCode;
    errStr = (httpCode < 0) ? http.errorToString(httpCode) : ("HTTP " + String(httpCode));
    http.end();
    client.stop();
    return false;
  }
}

bool DecodeMetNoWeather(const char* payload, size_t length, bool print) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from MET.NO =====");

  MetNoStreamDecoder decoder(print);
  if (!payload && length) {
    decoder.feed(nullptr, length);
  } else {
    static const size_t CHUNK_SIZE = 256;
    size_t offset = 0;
    while (offset < length && !decoder.failed()) {
      size_t chunk = length - offset;
      if (chunk > CHUNK_SIZE) chunk = CHUNK_SIZE;
      if (!decoder.feed((const uint8_t*)(payload + offset), chunk)) break;
      offset += chunk;
    }
  }
  return decoder.finish();
}

//7Timer.info #####################################################################################
// Сервис отдаёт прогноз CIVIL по модели GFS: шаг 3 часа, 8 суток.
// Часть полей (давление, УФ-индекс, видимость, восход/закат, ощущаемая
// температура) в CIVIL отсутствует — заполняем их заглушками или считаем
// приближённо, чтобы не ломать экран и веб-интерфейс.

void SevenTimerClearRecord(Forecast_record_type& rec) {
  memset(&rec, 0, sizeof(rec));
}

void clearWeatherData() {
  SevenTimerClearRecord(WxConditions[0]);
  for (int i = 0; i < max_readings; i++) SevenTimerClearRecord(WxForecast[i]);
  for (int i = 0; i < max_dayly_readings; i++) SevenTimerClearRecord(Daily[i]);
}

float SevenTimerPrecipRate(int level) {
  // prec_amount в 7Timer — категория интенсивности осадков (мм/ч).
  static const float rates[] = {0.0f, 0.125f, 0.625f, 2.5f, 7.0f, 13.0f, 23.0f, 40.0f, 62.5f, 85.0f};
  if (level < 0) level = 0;
  if (level > 9) level = 9;
  return rates[level];
}

float SevenTimerWindSpeed(int level) {
  // wind10m.speed в 7Timer — балл скорости ветра (1..8), переводим в м/с.
  static const float speeds[] = {0.0f, 0.15f, 1.85f, 5.7f, 9.4f, 14.0f, 20.85f, 28.55f, 36.0f};
  if (level < 0) level = 0;
  if (level > 8) level = 8;
  return speeds[level];
}

float SevenTimerWindDir(const char* dir) {
  if (!dir) return 0.0f;
  if (strcmp(dir, "N") == 0) return 0.0f;
  if (strcmp(dir, "NE") == 0) return 45.0f;
  if (strcmp(dir, "E") == 0) return 90.0f;
  if (strcmp(dir, "SE") == 0) return 135.0f;
  if (strcmp(dir, "S") == 0) return 180.0f;
  if (strcmp(dir, "SW") == 0) return 225.0f;
  if (strcmp(dir, "W") == 0) return 270.0f;
  if (strcmp(dir, "NW") == 0) return 315.0f;
  return 0.0f;
}

int SevenTimerCloudPercent(int cover) {
  // cloudcover 1..9 — доли облачности по таблице 7Timer.
  static const int percents[] = {0, 3, 12, 25, 38, 50, 63, 75, 88, 97};
  if (cover < 1) cover = 1;
  if (cover > 9) cover = 9;
  return percents[cover];
}

float SevenTimerDewPoint(float tempC, int humidity) {
  if (humidity <= 0) return tempC;
  if (humidity > 100) humidity = 100;
  const float a = 17.62f;
  const float b = 243.12f;
  float gamma = logf((humidity / 100.0f) * expf((a * tempC) / (b + tempC)));
  return (b * gamma) / (a - gamma);
}

bool SevenTimerCalcSun(int year, int month, int day, float lat, float lon, int tzOffsetSec, int& sunrise, int& sunset) {
  if (month < 1 || month > 12 || day < 1 || day > 31) return false;

  static const int daysBeforeMonth[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  int n = daysBeforeMonth[month - 1] + day;
  bool leap = (year % 4 == 0) && ((year % 100 != 0) || (year % 400 == 0));
  if (month > 2 && leap) n++;

  double gamma = 2.0 * PI / 365.0 * (n - 1);
  double eqtime = 229.18 * (0.000075 + 0.001868 * cos(gamma) - 0.032077 * sin(gamma)
                            - 0.014615 * cos(2.0 * gamma) - 0.040849 * sin(2.0 * gamma));
  double decl = 0.006918 - 0.399912 * cos(gamma) + 0.070257 * sin(gamma)
                - 0.006758 * cos(2.0 * gamma) + 0.000907 * sin(2.0 * gamma)
                - 0.002697 * cos(3.0 * gamma) + 0.00148 * sin(3.0 * gamma);

  double latRad = lat * PI / 180.0;
  double zenith = 90.833 * PI / 180.0;
  double cosH = (cos(zenith) / (cos(latRad) * cos(decl))) - tan(latRad) * tan(decl);

  char iso[32];
  snprintf(iso, sizeof(iso), "%04d-%02d-%02dT00:00:00", year, month, day);
  int midnight = iso_to_unix(iso);
  if (midnight <= 0) return false;

  if (cosH >= 1.0) {
    // Полярная ночь: солнце не восходит.
    sunrise = midnight;
    sunset = midnight;
    return true;
  }
  if (cosH <= -1.0) {
    // Полярный день: солнце не заходит.
    sunrise = midnight;
    sunset = midnight + 86399;
    return true;
  }

  double ha = acos(cosH) * 180.0 / PI;
  double tzMin = tzOffsetSec / 60.0;
  double riseLocalMin = 720.0 - 4.0 * (lon + ha) - eqtime + tzMin;
  double setLocalMin = 720.0 - 4.0 * (lon - ha) - eqtime + tzMin;
  sunrise = midnight + (int)(riseLocalMin * 60.0 + (riseLocalMin >= 0 ? 0.5 : -0.5));
  sunset = midnight + (int)(setLocalMin * 60.0 + (setLocalMin >= 0 ? 0.5 : -0.5));
  return true;
}

void SevenTimerWeatherToIcon(const char* weather, char out[4]) {
    const char* w = weather ? weather : "";
    int base = 4;

    if (strstr(w, "clear")) base = 1;
    else if (strstr(w, "pcloudy")) base = 2;
    else if (strstr(w, "mcloudy")) base = 3;
    else if (strstr(w, "cloudy")) base = 4;
    else if (strstr(w, "humid")) base = 50;
    else if (strncmp(w, "ts", 2) == 0) base = 11;
    else if (strstr(w, "lightsnow") || strstr(w, "snow") || strstr(w, "rainsnow")) base = 13;
    else if (strstr(w, "lightrain") || strstr(w, "oshower") || strstr(w, "ishower")) base = 9;
    else if (strstr(w, "rain")) base = 10;

    if (base >= 10) {
        out[0] = (char)('0' + base / 10);
        out[1] = (char)('0' + base % 10);
    } else {
        out[0] = '0';
        out[1] = (char)('0' + base);
    }
    out[2] = strstr(w, "night") ? 'n' : 'd';
    out[3] = '\0';
}

void SevenTimerParsePoint(JsonObject item, int initUnix, int tzOffset, Forecast_record_type& rec) {
  SevenTimerClearRecord(rec);

  int timepoint = item["timepoint"] | 0;
  rec.Dt = initUnix + timepoint * 3600 + tzOffset;
  rec.Timezone = tzOffset;
  rec.lat = settings.latitude;
  rec.lon = settings.longitude;

  float tempC = item["temp2m"] | 0.0f;
  rec.Temperature = tempC;
  rec.FeelsLike = tempC;

  JsonVariant rhVal = item["rh2m"];
  int humidity = 0;
  if (!rhVal.isNull()) {
    if (rhVal.is<const char*>()) {
      auto rhText = rhVal.entry.c_str();
      humidity = atoi(rhText);
    }
    else humidity = rhVal.as<int>();
  }
  if (humidity < 0) humidity = 0;
  if (humidity > 100) humidity = 100;
  rec.Humidity = humidity;
  rec.DewPoint = SevenTimerDewPoint(tempC, humidity);

  rec.Cloudcover = SevenTimerCloudPercent(item["cloudcover"] | 0);

  JsonObject wind = item["wind10m"].as<JsonObject>();
  rec.Windspeed = SevenTimerWindSpeed(wind["speed"] | 0);
  auto windDirection = wind["direction"].entry.c_str();
  rec.Winddir = SevenTimerWindDir(windDirection);

  float precip = SevenTimerPrecipRate(item["prec_amount"] | 0) * 3.0f;
  auto ptype = item["prec_type"].entry.c_str();
  if (strcmp(ptype, "none") == 0) {
    precip = 0.0f;
    rec.Rainfall = 0.0f;
    rec.Snowfall = 0.0f;
  } else if (strcmp(ptype, "snow") == 0) {
    rec.Rainfall = 0.0f;
    rec.Snowfall = precip;
  } else if (strcmp(ptype, "frzr") == 0 || strcmp(ptype, "icep") == 0) {
    rec.Rainfall = precip * 0.5f;
    rec.Snowfall = precip * 0.5f;
  } else {
    rec.Rainfall = precip;
    rec.Snowfall = 0.0f;
  }
  rec.Precipitation = precip;

  auto weather = item["weather"].entry.c_str();
  SevenTimerWeatherToIcon(weather, rec.Icon);
  strlcpy(rec.Description, weather, sizeof(rec.Description));
  rec.WeatherSource = 0;
  rec.IsDay = (strstr(weather, "night") == nullptr);

  // В CIVIL-прогнозе 7Timer этих полей нет.
  rec.Pressure = 0.0f;   // давление отсутствует
  rec.Trend[0] = '\0';   // тренд давления отсутствует
  rec.Visibility = 0;    // видимость отсутствует
  rec.UVI = 0.0f;        // УФ-индекс отсутствует
  rec.PoP = 0.0f;        // вероятность осадков отсутствует
}

bool Receive7TimerWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr) {
    errCode = WEATHER_ERR_NONE;
    errStr = "";
    printHeap("[7TIMER] запрос");
    client.stop();
    

    BoundedHTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    char url[192];
    // api.pl для части координат отвечает 302 на https://www.7timer.info/bin/civil.php;
    // HTTPClient не умеет следовать редиректу со сменой протокола (http -> https),
    // поэтому сразу обращаемся к конечному эндпоинту civil.php по HTTP.
    snprintf(url, sizeof(url),
             "http://www.7timer.info/bin/civil.php?lon=%.3f&lat=%.3f"
             "&ac=0&unit=metric&output=json&tzshift=0&points=24",
             settings.longitude, settings.latitude);

    // DNS-диагностика
    IPAddress ip;
    if (WiFi.hostByName("7timer.info", ip)) {
        DEBUG(SIMBOL_INFO, "[7TIMER] DNS IP: ", ip.toString());
    } else {
        DEBUG(SIMBOL_ERR, "[7TIMER] DNS resolution failed");
    }

    printHeap("[7TIMER] перед HTTP begin");

    if (!http.begin(url)) {
        DEBUG(SIMBOL_ERR, "[7TIMER] HTTP begin failed");
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN);
        return false;
    }

    DEBUG(SIMBOL_INFO, "[7TIMER] HTTP begin: OK");
    printHeap("[7TIMER] после HTTP begin");

    static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
    http.setUserAgent(userAgent);
    http.addHeader("Accept", "application/json");
    http.setConnectTimeout(10000);
    http.setTimeout(15000);

    if (print) DEBUG(SIMBOL_INFO, "[7TIMER] Url: ", url);

    if (!allocateWeatherPayload()) {
        DEBUG(SIMBOL_ERR, "[7TIMER] Payload buffer allocation failed");
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_NO_MEMORY);
        http.end();
        client.stop();
        return false;
    }

    int httpCode = http.GET();
    printHeap("[7TIMER] HTTP-ответ получен");

    if (httpCode == HTTP_CODE_OK) {
        size_t payloadSize = 0;
        int readError = 0;
        bool payloadOverflow = false;
        if (!weather_payload) {
            setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_NO_MEMORY);
            http.end();
            client.stop();
            releaseWeatherPayload();
            return false;
        }
        if (!receiveHttpPayload(http, weather_payload, WEATHER_PAYLOAD_CAPACITY, payloadSize, &readError, &payloadOverflow)) {
            DEBUG(SIMBOL_ERR, "[7TIMER] Payload read failed or buffer overflow");
            if (payloadOverflow) {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_TOO_LARGE, "ответ больше 48 КБ");
            } else if (readError < 0) {
                errCode = (int16_t)readError;
                errStr = http.errorToString(readError);
            } else if (payloadSize == 0) {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_BAD_DATA, "сервер вернул пустой ответ");
            } else {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_READ);
            }
            http.end();
            client.stop();
            releaseWeatherPayload();
            return false;
        }

        printHeap("[7TIMER] тело ответа прочитано");

        if (print) DEBUG(SIMBOL_INFO, "[7TIMER] SUCCESS! Payload size: ", payloadSize, " bytes");

        // Освобождаем HTTPS/TLS до разбора JSON
        http.end();
        client.stop();

        printHeap("[7TIMER] соединение закрыто");

        clearWeatherData();
        bool ok = Decode7TimerWeather(weather_payload, payloadSize, print, &errCode, &errStr);
        releaseWeatherPayload();

        printHeap("[7TIMER] после разбора JSON");
        return ok;
    }

    DEBUG(SIMBOL_ERR, "[7TIMER] HTTP error code: ", httpCode);
    DEBUG(SIMBOL_ERR, "[7TIMER] HTTP error: ", http.errorToString(httpCode));
    if (http.getLocation().length())
        DEBUG(SIMBOL_ERR, "[7TIMER] Location: ", http.getLocation());
    DEBUG(SIMBOL_ERR, "[7TIMER] WiFi status: ", WiFi.status());
    DEBUG(SIMBOL_ERR, "[7TIMER] RSSI: ", WiFi.RSSI());

    errCode = (int16_t)httpCode;
    errStr = (httpCode < 0) ? http.errorToString(httpCode) : ("HTTP " + String(httpCode));
    http.end();
    client.stop();
    releaseWeatherPayload();
    return false;
}


    bool  Decode7TimerWeather(const char* payload, size_t length, bool print,
                              int16_t* outErrCode, String* outErrStr) {
    if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from 7Timer =====");

    JsonDocument doc;
    doc.reserve(length / 24 + 64);

    // Убираем пробелы и переводы строк по краям JSON
    size_t start = 0;
    while (start < length && isspace((unsigned char)payload[start])) start++;

    while (length > start && isspace((unsigned char)payload[length - 1])) length--;

    if (start >= length) {
        DEBUG(SIMBOL_ERR, "[7TIMER] Empty JSON payload");
        setWeatherFetchError(outErrCode, outErrStr, WEATHER_ERR_BAD_DATA, "сервер вернул пустой ответ");
        return false;
    }

    DeserializationError error = deserializeJson(doc, payload + start, length - start);

    if (error) {
        DEBUG(SIMBOL_ERR, "deserializeJson() failed: ", error.c_str());
        if (outErrCode || outErrStr) {
            int16_t ec = (error == DeserializationError::NoMemory)
                             ? WEATHER_ERR_JSON_NO_MEMORY
                             : WEATHER_ERR_JSON_PARSE;
            if (outErrCode) *outErrCode = ec;
            if (outErrStr) {
                *outErrStr = (ec == WEATHER_ERR_JSON_NO_MEMORY)
                                 ? "недостаточно памяти для разбора JSON"
                                 : "ошибка разбора JSON: " + String(error.c_str());
            }
        }
        DEBUG(SIMBOL_ERR, "[7TIMER] Payload length: ", length, " bytes");
        char head[81];
        size_t headLen = length < 80 ? length : 80;
        memcpy(head, payload, headLen);
        head[headLen] = 0;
        DEBUG("Payload head: ", head);
        if (length > 80) {
            char tail[81];
            size_t tailLen = length < 80 ? length : 80;
            memcpy(tail, payload + length - tailLen, tailLen);
            tail[tailLen] = 0;
            DEBUG("Payload tail: ", tail);
        }
        return false;
    }

    JsonArray series = doc["dataseries"];
    if (series.size() == 0) {
        DEBUG(SIMBOL_ERR, "[7TIMER] No dataseries data");
        setWeatherFetchError(outErrCode, outErrStr, WEATHER_ERR_BAD_DATA,
                             "в ответе нет данных прогноза");
        return false;
    }

    auto initStr = doc["init"].entry.c_str();
    int initYear = 0, initMonth = 0, initDay = 0, initHour = 0;
    if (strlen(initStr) >= 10) {
        sscanf(initStr, "%4d%2d%2d%2d", &initYear, &initMonth, &initDay, &initHour);
    }
    char initIso[32];
    snprintf(initIso, sizeof(initIso), "%04d-%02d-%02dT%02d:00:00", initYear, initMonth, initDay, initHour);
    int initUnix = iso_to_unix(initIso);
    if (!isPlausibleWeatherUnix(initUnix)) {
        DEBUG(SIMBOL_ERR, "[7TIMER] Invalid init: ", initStr);
        setWeatherFetchError(outErrCode, outErrStr, WEATHER_ERR_BAD_DATA,
                             "в ответе некорректное время формирования прогноза");
        return false;
    }

    int tzOffset = settings.timeZone * 3600;

    // ==================== CURRENT ====================
    if (print) DEBUG(SIMBOL_WAR, "=== CURRENT ===");
    JsonObject first = series[0];
    SevenTimerParsePoint(first, initUnix, tzOffset, WxConditions[0]);
    WxConditions[0].Timezone = tzOffset;
    WxConditions[0].lat = settings.latitude;
    WxConditions[0].lon = settings.longitude;

    time_t nowDt = WxConditions[0].Dt;
    struct tm* nowTm = gmtime(&nowDt);
    if (nowTm) {
        int sunrise = 0, sunset = 0;
        if (SevenTimerCalcSun(nowTm->tm_year + 1900, nowTm->tm_mon + 1, nowTm->tm_mday,
                              settings.latitude, settings.longitude, tzOffset, sunrise, sunset)) {
            WxConditions[0].Sunrise = sunrise;
            WxConditions[0].Sunset = sunset;
            if (strstr(WxConditions[0].Description, "night"))
                WxConditions[0].IsDay = false;
            else if (strstr(WxConditions[0].Description, "day"))
                WxConditions[0].IsDay = true;
            else
                WxConditions[0].IsDay = (WxConditions[0].Dt >= sunrise && WxConditions[0].Dt < sunset);
        }
    }

    int nowLocalDt = weatherPseudoLocalNow(tzOffset, WxConditions[0].Dt);
    const int todayDayIdx = weatherLocalDayIndex(nowLocalDt);
    const int remainingCutoff = weatherLocalHourStart(nowLocalDt);

    if (print) {
        DEBUG("Init: ", static_cast<const char*>(initStr));
        DEBUG("Temp: ", WxConditions[0].Temperature);
        DEBUG("Hum: ", WxConditions[0].Humidity);
        DEBUG("Wind: ", WxConditions[0].Windspeed, " м/с, ", WxConditions[0].Winddir, "°");
        DEBUG("Icon: ", WxConditions[0].Icon);
        DEBUG("Rain (3h): ", WxConditions[0].Rainfall);
        DEBUG("Snow (3h): ", WxConditions[0].Snowfall);
        DEBUG("Sunrise: " + ConvertUnixTime(WxConditions[0].Sunrise));
        DEBUG("Sunset: " + ConvertUnixTime(WxConditions[0].Sunset));
    }

    // ==================== HOURLY (шаг 3 часа) ====================
    if (print) DEBUG(SIMBOL_WAR, "=== HOURLY ===");
    int h_count = min((int)series.size(), max_readings);
    for (int r = 0; r < h_count; r++) {
        JsonObject item = series[r];
        SevenTimerParsePoint(item, initUnix, tzOffset, WxForecast[r]);
    }
    for (int r = h_count; r < max_readings; r++) SevenTimerClearRecord(WxForecast[r]);

    // ==================== DAILY (агрегация по локальным суткам) ====================
    if (print) DEBUG(SIMBOL_WAR, "=== DAILY ===");
    int d_count = 0;
    char currentDay[11] = "";
    float dayHigh = -1000.0f;
    float dayLow = 1000.0f;
    float dayRain = 0.0f;
    float daySnow = 0.0f;
    char dayIcon[4] = "04d";
    char dayDesc[64] = "";
    int bestHourDiff = 999;
    Forecast_record_type point;

    // Если прогноз 7Timer начинается уже со следующих локальных суток,
    // оставляем Daily[0] за текущими сутками с нулевыми оставшимися осадками.
    if (weatherLocalDayIndex(WxConditions[0].Dt) > todayDayIdx && d_count < max_dayly_readings) {
        time_t nowT = (time_t)nowLocalDt;
        struct tm nowLocalTm;
        if (gmtime_r(&nowT, &nowLocalTm)) {
            char todayBuf[16];
            strftime(todayBuf, sizeof(todayBuf), "%Y-%m-%d", &nowLocalTm);
            char dateBuf[32];
            snprintf(dateBuf, sizeof(dateBuf), "%sT12:00:00", todayBuf);
            SevenTimerClearRecord(Daily[d_count]);
            Daily[d_count].Dt = iso_to_unix(dateBuf);
            Daily[d_count].Timezone = tzOffset;
            Daily[d_count].lat = settings.latitude;
            Daily[d_count].lon = settings.longitude;
            Daily[d_count].High = WxConditions[0].Temperature;
            Daily[d_count].Low = WxConditions[0].Temperature;
            Daily[d_count].Rainfall = 0.0f;
            Daily[d_count].Snowfall = 0.0f;
            Daily[d_count].Precipitation = 0.0f;
            strlcpy(Daily[d_count].Icon, WxConditions[0].Icon, sizeof(Daily[d_count].Icon));
            strlcpy(Daily[d_count].Description, WxConditions[0].Description, sizeof(Daily[d_count].Description));
            if (print) {
                DEBUG("Day ", d_count, ": ", todayBuf, " (нет точек на сегодня)");
                DEBUG("  High: ", WxConditions[0].Temperature, " Low: ", WxConditions[0].Temperature, " Precip: ", 0.0f);
                DEBUG("  Icon: ", WxConditions[0].Icon);
            }
            d_count++;
        }
    }

    for (size_t i = 0; i < series.size(); i++) {
        JsonObject item = series[i];
        SevenTimerParsePoint(item, initUnix, tzOffset, point);

        time_t tt = point.Dt;
        struct tm* tmv = gmtime(&tt);
        if (!tmv) continue;
        // Точки предыдущих локальных суток не должны попадать в Daily[0].
        if (weatherLocalDayIndex(point.Dt) < todayDayIdx) continue;
        char dayBuf[16];
        strftime(dayBuf, sizeof(dayBuf), "%Y-%m-%d", tmv);
        char day[11];
        strlcpy(day, dayBuf, sizeof(day));

        if (currentDay[0] && strcmp(day, currentDay) != 0) {
            if (d_count < max_dayly_readings) {
                SevenTimerClearRecord(Daily[d_count]);
                char dateBuf[32];
                snprintf(dateBuf, sizeof(dateBuf), "%sT12:00:00", currentDay);
                Daily[d_count].Dt = iso_to_unix(dateBuf);
                Daily[d_count].Timezone = tzOffset;
                Daily[d_count].lat = settings.latitude;
                Daily[d_count].lon = settings.longitude;
                Daily[d_count].High = dayHigh;
                Daily[d_count].Low = dayLow;
                Daily[d_count].Rainfall = dayRain;
                Daily[d_count].Snowfall = daySnow;
                Daily[d_count].Precipitation = dayRain + daySnow;
                strlcpy(Daily[d_count].Icon, dayIcon, sizeof(Daily[d_count].Icon));
                strlcpy(Daily[d_count].Description, dayDesc, sizeof(Daily[d_count].Description));
                if (print) {
                    DEBUG("Day ", d_count, ": ", currentDay);
                    DEBUG("  High: ", dayHigh, " Low: ", dayLow, " Precip: ", dayRain + daySnow);
                    DEBUG("  Icon: ", dayIcon);
                }
                d_count++;
            }
            strlcpy(currentDay, day, sizeof(currentDay));
            dayHigh = -1000.0f;
            dayLow = 1000.0f;
            dayRain = 0.0f;
            daySnow = 0.0f;
            strlcpy(dayIcon, "04d", sizeof(dayIcon));
            dayDesc[0] = '\0';
            bestHourDiff = 999;
        } else if (!currentDay[0]) {
            strlcpy(currentDay, day, sizeof(currentDay));
        }

        if (point.Temperature > dayHigh) dayHigh = point.Temperature;
        if (point.Temperature < dayLow) dayLow = point.Temperature;
        // Для текущих локальных суток учитываем только пересечение 3-часового
        // интервала точки с остатком дня начиная с текущего часа.
        float includeRatio = 1.0f;
        if (weatherLocalDayIndex(point.Dt) == todayDayIdx) {
            const int bucketSec = 3 * 3600;
            const int bucketEnd = point.Dt + bucketSec;
            const int dayEnd = (todayDayIdx + 1) * 86400;
            const int overlapStart = point.Dt > remainingCutoff ? point.Dt : remainingCutoff;
            const int overlapEnd = bucketEnd < dayEnd ? bucketEnd : dayEnd;
            includeRatio = (overlapEnd > overlapStart)
                               ? (float)(overlapEnd - overlapStart) / (float)bucketSec
                               : 0.0f;
        }
        if (includeRatio > 0.0f) {
            dayRain += point.Rainfall * includeRatio;
            daySnow += point.Snowfall * includeRatio;
        }

        int diff = abs(tmv->tm_hour - 12);
        if (diff < bestHourDiff && point.Icon[0]) {
            bestHourDiff = diff;
            strlcpy(dayIcon, point.Icon, sizeof(dayIcon));
            strlcpy(dayDesc, point.Description, sizeof(dayDesc));
        }
    }

    if (currentDay[0] && d_count < max_dayly_readings) {
        SevenTimerClearRecord(Daily[d_count]);
        char dateBuf[32];
        snprintf(dateBuf, sizeof(dateBuf), "%sT12:00:00", currentDay);
        Daily[d_count].Dt = iso_to_unix(dateBuf);
        Daily[d_count].Timezone = tzOffset;
        Daily[d_count].lat = settings.latitude;
        Daily[d_count].lon = settings.longitude;
        Daily[d_count].High = dayHigh;
        Daily[d_count].Low = dayLow;
        Daily[d_count].Rainfall = dayRain;
        Daily[d_count].Snowfall = daySnow;
        Daily[d_count].Precipitation = dayRain + daySnow;
        strlcpy(Daily[d_count].Icon, dayIcon, sizeof(Daily[d_count].Icon));
        strlcpy(Daily[d_count].Description, dayDesc, sizeof(Daily[d_count].Description));
        if (print) {
            DEBUG("Day ", d_count, ": ", currentDay);
            DEBUG("  High: ", dayHigh, " Low: ", dayLow, " Precip: ", dayRain + daySnow);
            DEBUG("  Icon: ", dayIcon);
        }
        d_count++;
    }

    for (int r = d_count; r < max_dayly_readings; r++) SevenTimerClearRecord(Daily[r]);

    if (print) DEBUG(SIMBOL_WAR, "[7TIMER][Decode] Done");
    return true;
}


//WeatherAPI.com #############################################################################
// Потоковый JSON-декодер WeatherAPI.com (по образцу MET.NO): разбирает ответ
// по мере чтения из HTTP-потока, без weather_payload и без GSON DOM. Полный
// 7-дневный ответ (~120 КБ) не помещается в кучу/буфер и в 16-битные смещения
// GSON, поэтому нужные поля сразу пишутся в WxConditions/WxForecast/Daily.

static int WeatherApiDateToEpoch(int year, int month, int day, int hour, int minute, int second) {
    if (year < 1970 || year > 2100) return 0;
    if (month < 1 || month > 12) return 0;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return 0;
    static const uint8_t mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int maxDay = mdays[month - 1];
    if (month == 2) {
        bool leap = (year % 4 == 0) && ((year % 100 != 0) || (year % 400 == 0));
        if (leap) maxDay = 29;
    }
    if (day < 1 || day > maxDay) return 0;

    int y = year - (month <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int days = era * 146097 + (int)doe - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

static int WeatherApiParseDateTime(const char* s) {
    if (!s || !s[0]) return 0;
    int y = 0, mo = 0, d = 0, hh = 0, mm = 0, ss = 0;
    int n = sscanf(s, "%d-%d-%d%*c%d:%d:%d", &y, &mo, &d, &hh, &mm, &ss);
    if (n < 5) return 0;
    return WeatherApiDateToEpoch(y, mo, d, hh, mm, ss);
}

static int WeatherApiParseDateNoon(const char* s) {
    if (!s || !s[0]) return 0;
    int y = 0, mo = 0, d = 0;
    if (sscanf(s, "%d-%d-%d", &y, &mo, &d) != 3) return 0;
    return WeatherApiDateToEpoch(y, mo, d, 12, 0, 0);
}

static int WeatherApiParseAstro(const char* date, const char* astroTime) {
    if (!date || !date[0] || !astroTime || !astroTime[0]) return 0;
    int y = 0, mo = 0, d = 0;
    if (sscanf(date, "%d-%d-%d", &y, &mo, &d) != 3) return 0;
    int hh = 0, mm = 0;
    char ap[4] = {0};
    int n = sscanf(astroTime, "%d:%d %3s", &hh, &mm, ap);
    if (n < 2) return 0;
    if (n >= 3 && ap[0]) {
        char c = (char)toupper((unsigned char)ap[0]);
        if (c == 'P' && hh < 12) hh += 12;
        else if (c == 'A' && hh == 12) hh = 0;
    }
    return WeatherApiDateToEpoch(y, mo, d, hh, mm, 0);
}

static int WeatherApiCodeToBase(int code) {
    switch (code) {
        case 1000:
            return 1;
        case 1003:
            return 2;
        case 1006:
            return 3;
        case 1009:
            return 4;
        case 1012:
        case 1015:
        case 1018:
        case 1021:
        case 1024:
        case 1027:
        case 1030:
        case 1033:
        case 1036:
        case 1039:
        case 1042:
        case 1045:
        case 1048:
        case 1135:
        case 1147:
            return 50;
        case 1063:
            return 10;
        case 1066:
        case 1069:
            return 13;
        case 1072:
            return 9;
        case 1087:
            return 11;
        case 1114:
        case 1117:
            return 13;
        case 1150:
        case 1153:
        case 1168:
        case 1171:
            return 9;
        case 1180:
        case 1183:
        case 1186:
        case 1189:
        case 1192:
        case 1195:
            return 10;
        case 1198:
        case 1201:
            return 13;
        case 1204:
        case 1207:
        case 1210:
        case 1213:
        case 1216:
        case 1219:
        case 1222:
        case 1225:
        case 1237:
            return 13;
        case 1240:
        case 1243:
        case 1246:
            return 9;
        case 1249:
        case 1252:
        case 1255:
        case 1258:
        case 1261:
        case 1264:
            return 13;
        case 1273:
        case 1276:
        case 1279:
        case 1282:
            return 11;
        default:
            return 0;
    }
}

static int WeatherApiTextToBase(const char* text) {
    if (!text || !text[0]) return 0;
    char lower[64];
    size_t i = 0;
    while (text[i] && i + 1 < sizeof(lower)) {
        lower[i] = (char)tolower((unsigned char)text[i]);
        i++;
    }
    lower[i] = 0;

    if (strstr(lower, "thunder") || strstr(lower, "гроз")) return 11;
    if (strstr(lower, "snow") || strstr(lower, "sleet") || strstr(lower, "blizzard") ||
        strstr(lower, "ice") || strstr(lower, "freezing rain") ||
        strstr(lower, "снег") || strstr(lower, "лёд") ||
        strstr(lower, "лед") || strstr(lower, "мокр"))
        return 13;
    if (strstr(lower, "shower") || strstr(lower, "ливн")) return 9;
    if (strstr(lower, "drizzle") || strstr(lower, "морос")) return 9;
    if (strstr(lower, "rain") || strstr(lower, "дожд"))
        return 10;
    if (strstr(lower, "fog") || strstr(lower, "mist") || strstr(lower, "haze") ||
        strstr(lower, "smog") || strstr(lower, "dust") || strstr(lower, "sand") ||
        strstr(lower, "туман") || strstr(lower, "дымк") || strstr(lower, "мгл") ||
        strstr(lower, "пыл"))
        return 50;
    if (strstr(lower, "overcast") || strstr(lower, "пасмур")) return 4;
    if (strstr(lower, "partly") || strstr(lower, "few") || strstr(lower, "scattered") ||
        strstr(lower, "малооб") || strstr(lower, "небольш"))
        return 2;
    if (strstr(lower, "cloud") || strstr(lower, "облач")) return 3;
    if (strstr(lower, "clear") || strstr(lower, "sunny") || strstr(lower, "ясно") ||
        strstr(lower, "солнеч"))
        return 1;
    return 0;
}

// iconDayMode: 0 — взять из isDay, 1 — /day/ в URL, 2 — /night/ в URL.
static void WeatherApiConditionToIcon(int code, const char* text, uint8_t iconDayMode,
                                      bool isDay, char out[4]) {
    int base = WeatherApiCodeToBase(code);
    if (!base) base = WeatherApiTextToBase(text);
    if (!base) base = 4;

    bool day = isDay;
    if (iconDayMode == 1) day = true;
    else if (iconDayMode == 2) day = false;

    if (base == 50) snprintf(out, 4, "50%c", day ? 'd' : 'n');
    else snprintf(out, 4, "%02d%c", base, day ? 'd' : 'n');
}

class WeatherApiStreamDecoder {
   public:
    WeatherApiStreamDecoder(bool print, int16_t& errCode, String& errStr)
        : _print(print), _errCode(errCode), _errStr(errStr) {
      memset(_frames, 0, sizeof(_frames));
      _locLat = settings.latitude;
      _locLon = settings.longitude;
      _day0Date[0] = '\0';
      _sunrise[0] = '\0';
      _sunset[0] = '\0';
      _apiMsg[0] = '\0';
      _tokBuf[0] = '\0';
    }

    bool feed(const uint8_t* data, size_t len) {
      if (_failed) return false;
      if (!len) return true;
      if (!data) return fail("WeatherAPI: null input");
      for (size_t i = 0; i < len; i++) {
        _bytes++;
        if (!feedByte((char)data[i])) return false;
      }
      return true;
    }

    bool finish() {
      if (_finished) return _result;
      _finished = true;

      if (!_failed) {
        if (_mode == MODE_STRING) fail("WeatherAPI: обрыв строки JSON");
        else if (_mode == MODE_LITERAL) fail("WeatherAPI: обрыв литерала JSON");
        else if (_mode == MODE_NUMBER || _numState != NUM_NONE) fail("WeatherAPI: обрыв числа JSON");
        else if (!_rootCompleted || _depth != 0) fail("WeatherAPI: некорректный JSON");
        else if (!_rootIsObject) fail("WeatherAPI: ответ не JSON-объект");
      }

      if (!_failed && _apiError) {
        applyApiError();
        _result = false;
        return false;
      }

      if (!_failed) {
        if (!_sawLocation) fail("WeatherAPI: отсутствует location");
        else if (!_sawCurrent || !_currentDone) fail("WeatherAPI: отсутствует current");
        else if (!_sawForecast || _daysTotal == 0 || _d_count == 0)
          fail("WeatherAPI: отсутствует прогноз forecastday");
        else if (!_sawHourArray || _hoursTotal == 0 || _h_count == 0)
          fail("WeatherAPI: отсутствует почасовой прогноз");
        else if (!(_updTimePseudo > 0 || _locTimePseudo > 0 ||
                   _updTimeEpoch > 0 || _locTimeEpoch > 0))
          fail("WeatherAPI: отсутствует время наблюдения");
      }

      if (_failed) {
        _result = false;
        if (_print) DEBUG(SIMBOL_ERR, "[WEATHERAPI] JSON decode failed: ",
                          _errorMsg ? _errorMsg : "unknown");
        return false;
      }

      int tzOffset = computeTzOffset();

      int curDt = _updTimePseudo;
      if (curDt <= 0) curDt = _locTimePseudo;
      if (curDt <= 0 && _updTimeEpoch > 0) curDt = _updTimeEpoch + tzOffset;
      if (curDt <= 0 && _locTimeEpoch > 0) curDt = _locTimeEpoch + tzOffset;
      if (curDt <= 0) curDt = _locTimeEpoch > 0 ? _locTimeEpoch : _updTimeEpoch;
      if (!isPlausibleWeatherUnix(curDt)) {
        _result = false;
        fail("WeatherAPI: invalid current time");
        return false;
      }

      Forecast_record_type& cur = WxConditions[0];
      cur.Timezone = tzOffset;
      cur.lat = _locLat;
      cur.lon = _locLon;
      cur.Dt = curDt;
      cur.Sunrise = WeatherApiParseAstro(_day0Date, _sunrise);
      cur.Sunset = WeatherApiParseAstro(_day0Date, _sunset);

      for (int i = 0; i < _h_count; i++) {
        Forecast_record_type& rec = WxForecast[i];
        rec.Timezone = tzOffset;
        rec.lat = _locLat;
        rec.lon = _locLon;
        if (!(_hourTimeMask & (1u << i)) && rec.Dt > 0) rec.Dt += tzOffset;
      }
      for (int i = _h_count; i < max_readings; i++) SevenTimerClearRecord(WxForecast[i]);

      for (int i = 0; i < _d_count; i++) {
        Forecast_record_type& rec = Daily[i];
        rec.Timezone = tzOffset;
        rec.lat = _locLat;
        rec.lon = _locLon;
      }
      for (int i = _d_count; i < max_dayly_readings; i++) SevenTimerClearRecord(Daily[i]);

      // Осадки на оставшуюся часть текущих локальных суток.
      int nowDt = _locTimePseudo;
      if (nowDt <= 0 && _locTimeEpoch > 0) nowDt = _locTimeEpoch + tzOffset;
      if (nowDt <= 0) nowDt = curDt;
      float remaining = 0.0f;
      float remainingRain = 0.0f;
      float remainingSnow = 0.0f;
      if (_d_count > 0 && weatherSumRemainingToday(WxForecast, _h_count, nowDt,
                                                   remaining, remainingRain, remainingSnow)) {
        Daily[0].Precipitation = remaining;
        Daily[0].Rainfall = remainingRain;
        Daily[0].Snowfall = remainingSnow;
        if (_print) DEBUG(SIMBOL_INFO, "[WEATHERAPI] Remaining today precipitation: ", remaining);
      }

      float pressure_trend = 0.0f;
      if (_h_count >= 3 && WxForecast[2].Dt != 0) {
        pressure_trend = WxForecast[0].Pressure - WxForecast[2].Pressure;
      } else if (_h_count >= 2 && WxForecast[1].Dt != 0) {
        pressure_trend = WxForecast[0].Pressure - WxForecast[1].Pressure;
      }
      pressure_trend = ((int)(pressure_trend * 10)) / 10.0f;
      strlcpy(cur.Trend, "=", sizeof(cur.Trend));
      if (pressure_trend > 0) strlcpy(cur.Trend, "+", sizeof(cur.Trend));
      if (pressure_trend < 0) strlcpy(cur.Trend, "-", sizeof(cur.Trend));
      if (pressure_trend == 0) strlcpy(cur.Trend, "0", sizeof(cur.Trend));

      if (_print) {
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Timezone: ", cur.Timezone);
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Dt: ", ConvertUnixTime(cur.Dt));
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Temp: ", cur.Temperature, "°C");
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Icon: ", cur.Icon);
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Hourly: ", _h_count);
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] Daily: ", _d_count);
      }

      if (_print) DEBUG(SIMBOL_WAR, "[WEATHERAPI][Decode] Done");
      _result = true;
      return true;
    }

    bool failed() const { return _failed; }
    const char* errorText() const { return _errorMsg; }
    size_t bytesReceived() const { return _bytes; }
    bool hasApiError() const { return _apiError; }

   private:
    static const uint8_t WAPI_MAX_DEPTH = 16;
    static const uint8_t TOKEN_CAP = 128;

    enum : uint8_t {
      CTX_ROOT = 0,
      CTX_LOCATION,
      CTX_CURRENT,
      CTX_CURRENT_CONDITION,
      CTX_FORECAST,
      CTX_FORECASTDAY,
      CTX_DAY_ITEM,
      CTX_DAY,
      CTX_DAY_CONDITION,
      CTX_ASTRO,
      CTX_HOUR_ARRAY,
      CTX_HOUR_ITEM,
      CTX_HOUR_CONDITION,
      CTX_ERROR,
      CTX_SKIP
    };

    enum : uint8_t {
      TGT_SKIP = 0,
      TGT_LOC_LAT,
      TGT_LOC_LON,
      TGT_LOC_TIME_EPOCH,
      TGT_LOC_TIME,
      TGT_CUR_LAST_TIME_EPOCH,
      TGT_CUR_LAST_TIME,
      TGT_CUR_TEMP,
      TGT_CUR_FEELS,
      TGT_CUR_DEW,
      TGT_CUR_HUMIDITY,
      TGT_CUR_PRESSURE,
      TGT_CUR_CLOUD,
      TGT_CUR_WIND_KPH,
      TGT_CUR_WIND_DEG,
      TGT_CUR_VIS_KM,
      TGT_CUR_UV,
      TGT_CUR_PRECIP_MM,
      TGT_CUR_CHANCE_RAIN,
      TGT_CUR_CHANCE_SNOW,
      TGT_CUR_IS_DAY,
      TGT_COND_TEXT,
      TGT_COND_ICON,
      TGT_COND_CODE,
      TGT_DAY_DATE,
      TGT_DAY_MAXTEMP,
      TGT_DAY_MINTEMP,
      TGT_DAY_AVGTEMP,
      TGT_DAY_AVGHUMIDITY,
      TGT_DAY_MAXWIND_KPH,
      TGT_DAY_AVGVIS_KM,
      TGT_DAY_TOTALPRECIP_MM,
      TGT_DAY_TOTALSNOW_CM,
      TGT_DAY_UV,
      TGT_DAY_CHANCE_RAIN,
      TGT_DAY_CHANCE_SNOW,
      TGT_ASTRO_SUNRISE,
      TGT_ASTRO_SUNSET,
      TGT_HOUR_TIME,
      TGT_HOUR_TIME_EPOCH,
      TGT_HOUR_TEMP,
      TGT_HOUR_FEELS,
      TGT_HOUR_DEW,
      TGT_HOUR_HUMIDITY,
      TGT_HOUR_PRESSURE,
      TGT_HOUR_CLOUD,
      TGT_HOUR_VIS_KM,
      TGT_HOUR_WIND_KPH,
      TGT_HOUR_WIND_DEG,
      TGT_HOUR_PRECIP_MM,
      TGT_HOUR_SNOW_CM,
      TGT_HOUR_UV,
      TGT_HOUR_CHANCE_RAIN,
      TGT_HOUR_CHANCE_SNOW,
      TGT_HOUR_IS_DAY,
      TGT_ERR_CODE,
      TGT_ERR_MESSAGE
    };

    enum : uint32_t {
      CUR_BIT_TEMP = 1u << 0,
      CUR_BIT_FEELS = 1u << 1,
      CUR_BIT_DEW = 1u << 2,
      CUR_BIT_HUM = 1u << 3,
      CUR_BIT_PRESS = 1u << 4,
      CUR_BIT_CLOUD = 1u << 5,
      CUR_BIT_WIND = 1u << 6,
      CUR_BIT_WIND_DEG = 1u << 7,
      CUR_BIT_VIS = 1u << 8,
      CUR_BIT_PRECIP = 1u << 9,
      CUR_BIT_UV = 1u << 10,
      CUR_BITS_ALL = (1u << 11) - 1,
      HOUR_BIT_TEMP = 1u << 0,
      HOUR_BIT_FEELS = 1u << 1,
      DAY_BIT_MAXTEMP = 1u << 0,
      DAY_BIT_MINTEMP = 1u << 1
    };

    enum : uint8_t { KIND_OBJ = 0, KIND_ARR = 1 };

    enum : uint8_t {
      FS_OBJ_FIRST_KEY_OR_END = 0,
      FS_OBJ_KEY,
      FS_OBJ_COLON,
      FS_OBJ_VALUE,
      FS_OBJ_COMMA_OR_END,
      FS_ARR_FIRST_VALUE_OR_END,
      FS_ARR_VALUE,
      FS_ARR_COMMA_OR_END
    };

    enum : uint8_t { SC_STRING = 0, SC_NUMBER, SC_TRUE, SC_FALSE, SC_NULL };

    enum : uint8_t { MODE_NORMAL = 0, MODE_STRING, MODE_NUMBER, MODE_LITERAL };

    enum : uint8_t {
      NUM_NONE = 0,
      NUM_SIGN,
      NUM_ZERO,
      NUM_INT,
      NUM_DOT,
      NUM_FRAC,
      NUM_EXP,
      NUM_EXP_SIGN,
      NUM_EXP_DIGITS
    };

    enum : uint8_t { STR_ESC_NONE = 0, STR_ESC_SLASH, STR_ESC_UHEX };

    struct Frame {
      uint8_t ctx;
      uint8_t kind;
      uint8_t state;
      uint16_t index;
    };

    bool _print;
    int16_t& _errCode;
    String& _errStr;

    bool _finished = false;
    bool _result = false;
    bool _failed = false;
    const char* _errorMsg = nullptr;
    size_t _bytes = 0;

    // JSON tokenizer / parser state
    uint8_t _mode = MODE_NORMAL;
    uint8_t _depth = 0;
    Frame _frames[WAPI_MAX_DEPTH];
    bool _rootStarted = false;
    bool _rootCompleted = false;
    bool _rootIsObject = false;
    uint8_t _pendingScalar = TGT_SKIP;
    uint8_t _pendingContainer = CTX_SKIP;

    // Текущий строковый токен (ключ, время, текст, URL иконки).
    char _tokBuf[TOKEN_CAP];
    uint8_t _tokLen = 0;
    bool _tokOverflow = false;
    uint8_t _strEsc = STR_ESC_NONE;
    uint8_t _strHexLeft = 0;
    uint16_t _strCode = 0;

    uint8_t _numState = NUM_NONE;
    bool _numNeg = false;
    double _numMantissa = 0;
    int _numFracDigits = 0;
    int _numExpValue = 0;
    bool _numExpNeg = false;

    uint8_t _litType = SC_TRUE;
    uint8_t _litPos = 0;

    // WeatherAPI data state
    float _locLat = 0.0f;
    float _locLon = 0.0f;
    int _locTimePseudo = 0;
    int _locTimeEpoch = 0;
    int _updTimePseudo = 0;
    int _updTimeEpoch = 0;
    bool _sawLocation = false;
    bool _sawCurrent = false;
    bool _sawForecast = false;
    bool _sawForecastDay = false;
    bool _sawHourArray = false;
    bool _currentDone = false;

    uint32_t _curSeen = 0;
    bool _curCondValid = false;
    int _curCr = 0;
    int _curCs = 0;
    bool _curIsDay = true;

    int _hourIndex = 0;
    int _hourStartHour = 0;
    uint32_t _hourSeen = 0;
    bool _hourCondValid = false;
    int _hourCr = 0;
    int _hourCs = 0;
    bool _hourIsDay = true;
    bool _hourTimeOk = false;
    uint32_t _hourTimeMask = 0;
    int _h_count = 0;
    uint16_t _hoursTotal = 0;

    int _dayIndex = 0;
    uint32_t _daySeen = 0;
    bool _dayCondValid = false;
    int _dayCr = 0;
    int _dayCs = 0;
    bool _dayDateOk = false;
    bool _dayObjDone = false;
    int _d_count = 0;
    uint16_t _daysTotal = 0;

    char _day0Date[16];
    char _sunrise[24];
    char _sunset[24];

    int _condCode = -1;
    uint8_t _condIconMode = 0;
    bool _condCodeSeen = false;
    bool _condTextSeen = false;
    bool _condAny = false;

    bool _apiError = false;
    int _apiCode = 0;
    char _apiMsg[128];

    bool fail(const char* msg) {
      if (!_failed) {
        _failed = true;
        _errorMsg = msg;
        _errCode = -1;
        _errStr = msg;
      }
      return false;
    }

    void applyApiError() {
      if (_apiCode > 0) _errCode = (int16_t)_apiCode;
      if (_apiMsg[0]) {
        _errStr = _apiMsg;
      } else if (_apiCode > 0) {
        _errStr = "WeatherAPI error ";
        _errStr += _apiCode;
      } else {
        if (_errCode == 0) _errCode = -1;
        if (!_errStr.length()) _errStr = "WeatherAPI error";
      }
      DEBUG(SIMBOL_ERR, "[WEATHERAPI] API error code=", _apiCode, "");
      DEBUG(SIMBOL_ERR, "[WEATHERAPI] API error message: ", _apiMsg);
    }

    int computeTzOffset() const {
      int tzOffset = settings.timeZone * 3600;
      int tzDiff = 0;
      bool hasTzDiff = false;
      if (_locTimePseudo > 0 && _locTimeEpoch > 0) {
        tzDiff = _locTimePseudo - _locTimeEpoch;
        hasTzDiff = true;
      } else if (_updTimePseudo > 0 && _updTimeEpoch > 0) {
        tzDiff = _updTimePseudo - _updTimeEpoch;
        hasTzDiff = true;
      }
      if (hasTzDiff && tzDiff >= -14 * 3600 && tzDiff <= 14 * 3600) {
        int q = (tzDiff + (tzDiff >= 0 ? 450 : -450)) / 900;
        tzOffset = q * 900;
      }
      return tzOffset;
    }

    static int toIntValue(double v) {
      if (v > 2147483647.0) return 2147483647;
      if (v < -2147483648.0) return -2147483647 - 1;
      return (int)(v >= 0 ? v + 0.5 : v - 0.5);
    }

    static int roundToInt(float v) {
      return (int)(v >= 0 ? v + 0.5f : v - 0.5f);
    }

    static bool isObjectCtx(uint8_t ctx) {
      return ctx == CTX_LOCATION || ctx == CTX_CURRENT ||
             ctx == CTX_CURRENT_CONDITION || ctx == CTX_FORECAST ||
             ctx == CTX_DAY_ITEM || ctx == CTX_DAY || ctx == CTX_DAY_CONDITION ||
             ctx == CTX_ASTRO || ctx == CTX_HOUR_ITEM || ctx == CTX_HOUR_CONDITION ||
             ctx == CTX_ERROR;
    }

    static bool isArrayCtx(uint8_t ctx) {
      return ctx == CTX_FORECASTDAY || ctx == CTX_HOUR_ARRAY;
    }

    static void copyField(char* dst, size_t cap, const char* src) {
      if (!dst || !cap) return;
      size_t i = 0;
      if (src) {
        while (i + 1 < cap && src[i]) {
          dst[i] = src[i];
          i++;
        }
      }
      dst[i] = '\0';
    }

    void appendTok(char c) {
      if (_tokLen + 1 < TOKEN_CAP) {
        _tokBuf[_tokLen++] = c;
        _tokBuf[_tokLen] = '\0';
      } else {
        _tokOverflow = true;
      }
    }

    void appendTokUtf8(uint16_t cp) {
      size_t len = _tokLen;
      if (cp <= 0x7F) {
        appendTok((char)cp);
        return;
      } else if (cp <= 0x7FF) {
        if (len + 2 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xC0 | (cp >> 6));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      } else {
        if (len + 3 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xE0 | (cp >> 12));
          _tokBuf[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      }
    }

    static int hexVal(char c) {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    }

    void startString() {
      _mode = MODE_STRING;
      _tokLen = 0;
      _tokBuf[0] = '\0';
      _tokOverflow = false;
      _strEsc = STR_ESC_NONE;
      _strHexLeft = 0;
      _strCode = 0;
    }

    void startLiteral(uint8_t type, char first) {
      (void)first;
      _mode = MODE_LITERAL;
      _litType = type;
      _litPos = 1;
    }

    void startNumber(char c) {
      _mode = MODE_NUMBER;
      _numNeg = false;
      _numMantissa = 0;
      _numFracDigits = 0;
      _numExpValue = 0;
      _numExpNeg = false;
      if (c == '-') {
        _numNeg = true;
        _numState = NUM_SIGN;
      } else if (c == '0') {
        _numState = NUM_ZERO;
      } else {
        _numState = NUM_INT;
        _numMantissa = (double)(c - '0');
      }
    }

    bool consumeStringByte(char c) {
      if (_strEsc == STR_ESC_NONE) {
        if (c == '"') {
          _mode = MODE_NORMAL;
          handleStringToken(_tokBuf, _tokLen, _tokOverflow);
          return !_failed;
        }
        if (c == '\\') {
          _strEsc = STR_ESC_SLASH;
          return true;
        }
        if ((unsigned char)c < 0x20) return fail("WeatherAPI: control char in string");
        appendTok(c);
        return true;
      }

      if (_strEsc == STR_ESC_SLASH) {
        switch (c) {
          case '"': appendTok('"'); break;
          case '\\': appendTok('\\'); break;
          case '/': appendTok('/'); break;
          case 'b': appendTok('\b'); break;
          case 'f': appendTok('\f'); break;
          case 'n': appendTok('\n'); break;
          case 'r': appendTok('\r'); break;
          case 't': appendTok('\t'); break;
          case 'u':
            _strEsc = STR_ESC_UHEX;
            _strHexLeft = 4;
            _strCode = 0;
            return true;
          default:
            return fail("WeatherAPI: bad string escape");
        }
        _strEsc = STR_ESC_NONE;
        return true;
      }

      int hv = hexVal(c);
      if (hv < 0) return fail("WeatherAPI: bad unicode escape");
      _strCode = (uint16_t)((_strCode << 4) | (uint16_t)hv);
      _strHexLeft--;
      if (_strHexLeft == 0) {
        appendTokUtf8(_strCode);
        _strEsc = STR_ESC_NONE;
      }
      return true;
    }

    bool consumeLiteralByte(char c) {
      const char* want = "null";
      if (_litType == SC_TRUE) want = "true";
      else if (_litType == SC_FALSE) want = "false";
      if (want[_litPos] == '\0' || c != want[_litPos]) return fail("WeatherAPI: invalid literal");
      _litPos++;
      if (want[_litPos] == '\0') {
        _mode = MODE_NORMAL;
        handleLiteral(_litType);
        return !_failed;
      }
      return true;
    }

    int consumeNumberByte(char c) {
      if (c >= '0' && c <= '9') {
        int d = c - '0';
        switch (_numState) {
          case NUM_SIGN:
            _numMantissa = (double)d;
            _numState = (d == 0) ? NUM_ZERO : NUM_INT;
            return 0;
          case NUM_ZERO:
            return fail("WeatherAPI: leading zero in number") ? 0 : -1;
          case NUM_INT:
            _numMantissa = _numMantissa * 10.0 + d;
            return 0;
          case NUM_DOT:
            _numMantissa = _numMantissa * 10.0 + d;
            _numFracDigits = 1;
            _numState = NUM_FRAC;
            return 0;
          case NUM_FRAC:
            if (_numFracDigits < 350) {
              _numMantissa = _numMantissa * 10.0 + d;
              _numFracDigits++;
            }
            return 0;
          case NUM_EXP:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_SIGN:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_DIGITS:
            if (_numExpValue < 10000) _numExpValue = _numExpValue * 10 + d;
            return 0;
          default:
            return -1;
        }
      }

      if (c == '.') {
        if (_numState == NUM_ZERO || _numState == NUM_INT) {
          _numState = NUM_DOT;
          return 0;
        }
        return fail("WeatherAPI: bad decimal point") ? 0 : -1;
      }

      if (c == 'e' || c == 'E') {
        if (_numState == NUM_ZERO || _numState == NUM_INT || _numState == NUM_FRAC) {
          _numState = NUM_EXP;
          _numExpValue = 0;
          _numExpNeg = false;
          return 0;
        }
        return fail("WeatherAPI: bad exponent") ? 0 : -1;
      }

      if (c == '+' || c == '-') {
        if (_numState == NUM_EXP) {
          if (c == '-') _numExpNeg = true;
          _numState = NUM_EXP_SIGN;
          return 0;
        }
        return fail("WeatherAPI: bad number sign") ? 0 : -1;
      }

      if (_numState != NUM_ZERO && _numState != NUM_INT &&
          _numState != NUM_FRAC && _numState != NUM_EXP_DIGITS) {
        return fail("WeatherAPI: incomplete number") ? 0 : -1;
      }

      finalizeNumber();
      if (_failed) return -1;
      return 1;
    }

    void finalizeNumber() {
      int exp = (_numExpNeg ? -_numExpValue : _numExpValue) - _numFracDigits;
      double v;
      if (_numMantissa == 0.0) {
        v = 0.0;
      } else {
        v = _numMantissa;
        if (exp != 0) v *= pow(10.0, (double)exp);
      }
      if (_numNeg) v = -v;
      _numState = NUM_NONE;
      _mode = MODE_NORMAL;
      handleNumber(v);
    }

    bool feedByte(char c) {
      for (;;) {
        if (_failed) return false;

        if (_mode == MODE_STRING) return consumeStringByte(c);
        if (_mode == MODE_LITERAL) return consumeLiteralByte(c);
        if (_mode == MODE_NUMBER) {
          int r = consumeNumberByte(c);
          if (r < 0) return false;
          if (r == 0) return true;
          continue;
        }

        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') return true;
        if (_rootCompleted) return fail("WeatherAPI: trailing data after JSON");
        switch (c) {
          case '{': return handleBeginObj();
          case '}': return handleEndObj();
          case '[': return handleBeginArr();
          case ']': return handleEndArr();
          case ':': return handleColon();
          case ',': return handleComma();
          case '"': startString(); return true;
          case 't': startLiteral(SC_TRUE, c); return true;
          case 'f': startLiteral(SC_FALSE, c); return true;
          case 'n': startLiteral(SC_NULL, c); return true;
          default:
            if (c == '-' || (c >= '0' && c <= '9')) {
              startNumber(c);
              return true;
            }
            return fail("WeatherAPI: unexpected character");
        }
      }
    }

    bool pushFrame(uint8_t ctx, uint8_t kind) {
      if (_depth >= WAPI_MAX_DEPTH) return fail("WeatherAPI: depth exceeded");
      Frame& f = _frames[_depth++];
      f.ctx = ctx;
      f.kind = kind;
      f.state = (kind == KIND_OBJ) ? FS_OBJ_FIRST_KEY_OR_END : FS_ARR_FIRST_VALUE_OR_END;
      f.index = 0;
      return true;
    }

    bool handleBeginObj() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("WeatherAPI: unexpected root object");
        _rootStarted = true;
        _rootIsObject = true;
        return pushFrame(CTX_ROOT, KIND_OBJ);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("WeatherAPI: unexpected object");
        if (isObjectCtx(_pendingContainer)) ctx = _pendingContainer;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("WeatherAPI: unexpected object in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (parent.ctx == CTX_FORECASTDAY) {
          if (parent.index < max_dayly_readings) {
            _dayIndex = parent.index;
            _dayDateOk = false;
            _dayObjDone = false;
            _daySeen = 0;
            _dayCondValid = false;
            _dayCr = 0;
            _dayCs = 0;
            if (_dayIndex == 0) _day0Date[0] = '\0';
            SevenTimerClearRecord(Daily[_dayIndex]);
            ctx = CTX_DAY_ITEM;
          }
        } else if (parent.ctx == CTX_HOUR_ARRAY) {
          // Сдвигаем 24-часовое окно так, чтобы WxForecast[0] был текущим
          // локальным часом: хвост сегодняшнего дня + начало следующего.
          int slot = -1;
          if (_dayIndex == 0) slot = (int)parent.index - _hourStartHour;
          else if (_dayIndex == 1)
            slot = max_readings - _hourStartHour + (int)parent.index;
          if (slot >= 0 && slot < max_readings) {
            _hourIndex = slot;
            _hourSeen = 0;
            _hourCondValid = false;
            _hourCr = 0;
            _hourCs = 0;
            _hourIsDay = true;
            _hourTimeOk = false;
            SevenTimerClearRecord(WxForecast[_hourIndex]);
            ctx = CTX_HOUR_ITEM;
          }
        }
      }

      if (ctx == CTX_LOCATION) {
        _sawLocation = true;
      } else if (ctx == CTX_CURRENT) {
        _sawCurrent = true;
        _currentDone = false;
        _curSeen = 0;
        _curCondValid = false;
        _curCr = 0;
        _curCs = 0;
        _curIsDay = true;
        SevenTimerClearRecord(WxConditions[0]);
      } else if (ctx == CTX_FORECAST) {
        _sawForecast = true;
      } else if (ctx == CTX_DAY) {
        _daySeen = 0;
        _dayCondValid = false;
        _dayCr = 0;
        _dayCs = 0;
        _dayObjDone = false;
      } else if (ctx == CTX_CURRENT_CONDITION || ctx == CTX_HOUR_CONDITION ||
                 ctx == CTX_DAY_CONDITION) {
        _condCode = -1;
        _condIconMode = 0;
        _condCodeSeen = false;
        _condTextSeen = false;
        _condAny = false;
      } else if (ctx == CTX_ASTRO) {
        _sunrise[0] = '\0';
        _sunset[0] = '\0';
      } else if (ctx == CTX_ERROR) {
        _apiCode = 0;
        _apiMsg[0] = '\0';
      }

      return pushFrame(ctx, KIND_OBJ);
    }

    bool handleEndObj() {
      if (_depth == 0) return fail("WeatherAPI: unexpected }");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ) return fail("WeatherAPI: unexpected }");
      if (f.state != FS_OBJ_FIRST_KEY_OR_END && f.state != FS_OBJ_COMMA_OR_END)
        return fail("WeatherAPI: unexpected }");

      _depth--;

      if (f.ctx == CTX_CURRENT) {
        if ((_curSeen & CUR_BITS_ALL) != CUR_BITS_ALL || !_curCondValid)
          return fail("WeatherAPI: неполные данные current");
        Forecast_record_type& cur = WxConditions[0];
        cur.PoP = (_curCr > _curCs ? _curCr : _curCs) / 100.0f;
        char icon[4];
        WeatherApiConditionToIcon(_condCode, cur.Description, _condIconMode,
                                  _curIsDay, icon);
        strlcpy(cur.Icon, icon, sizeof(cur.Icon));
        cur.IsDay = (icon[2] == 'd');
        _currentDone = true;
      } else if (f.ctx == CTX_HOUR_ITEM) {
        if (!(_hourSeen & HOUR_BIT_TEMP) || !_hourCondValid || !_hourTimeOk)
          return fail("WeatherAPI: неполные данные почасового прогноза");
        Forecast_record_type& rec = WxForecast[_hourIndex];
        if (!(_hourSeen & HOUR_BIT_FEELS)) rec.FeelsLike = rec.Temperature;
        rec.PoP = (_hourCr > _hourCs ? _hourCr : _hourCs) / 100.0f;
        char icon[4];
        WeatherApiConditionToIcon(_condCode, rec.Description, _condIconMode,
                                  _hourIsDay, icon);
        strlcpy(rec.Icon, icon, sizeof(rec.Icon));
        rec.IsDay = (icon[2] == 'd');
        if (_hourIndex + 1 > _h_count) _h_count = _hourIndex + 1;
      } else if (f.ctx == CTX_DAY) {
        if ((_daySeen & (DAY_BIT_MAXTEMP | DAY_BIT_MINTEMP)) !=
                (DAY_BIT_MAXTEMP | DAY_BIT_MINTEMP) ||
            !_dayCondValid)
          return fail("WeatherAPI: неполные данные дня прогноза");
        Forecast_record_type& rec = Daily[_dayIndex];
        rec.PoP = (_dayCr > _dayCs ? _dayCr : _dayCs) / 100.0f;
        char icon[4];
        WeatherApiConditionToIcon(_condCode, rec.Description, _condIconMode,
                                  true, icon);
        strlcpy(rec.Icon, icon, sizeof(rec.Icon));
        rec.IsDay = (icon[2] == 'd');
        _dayObjDone = true;
      } else if (f.ctx == CTX_DAY_ITEM) {
        if (!_dayDateOk) return fail("WeatherAPI: отсутствует дата дня прогноза");
        if (!_dayObjDone) return fail("WeatherAPI: неполные данные дня прогноза");
        if (_dayIndex + 1 > _d_count) _d_count = _dayIndex + 1;
      } else if (f.ctx == CTX_CURRENT_CONDITION) {
        _curCondValid = _condAny;
      } else if (f.ctx == CTX_HOUR_CONDITION) {
        _hourCondValid = _condAny;
      } else if (f.ctx == CTX_DAY_CONDITION) {
        _dayCondValid = _condAny;
      } else if (f.ctx == CTX_ERROR) {
        _apiError = true;
      }

      if (_failed) return false;

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("WeatherAPI: object value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("WeatherAPI: object array state");
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleBeginArr() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("WeatherAPI: unexpected root array");
        _rootStarted = true;
        return pushFrame(CTX_SKIP, KIND_ARR);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("WeatherAPI: unexpected array");
        if (isArrayCtx(_pendingContainer)) ctx = _pendingContainer;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("WeatherAPI: unexpected array in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      }

      if (ctx == CTX_FORECASTDAY) {
        _sawForecastDay = true;
        _daysTotal = 0;
        _d_count = 0;
      } else if (ctx == CTX_HOUR_ARRAY) {
        if (!_sawHourArray) {
          _sawHourArray = true;
          _hourTimeMask = 0;
          _h_count = 0;
          int nowPseudo = _locTimePseudo > 0 ? _locTimePseudo : _updTimePseudo;
          _hourStartHour = nowPseudo > 0 ? (int)((nowPseudo / 3600) % 24) : 0;
        }
        _hoursTotal = 0;
      }

      return pushFrame(ctx, KIND_ARR);
    }

    bool handleEndArr() {
      if (_depth == 0) return fail("WeatherAPI: unexpected ]");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_ARR) return fail("WeatherAPI: unexpected ]");
      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_COMMA_OR_END)
        return fail("WeatherAPI: unexpected ]");

      _depth--;
      if (f.ctx == CTX_FORECASTDAY) {
        _daysTotal = f.index;
      } else if (f.ctx == CTX_HOUR_ARRAY) {
        _hoursTotal = f.index;
        if (_hoursTotal == 0) return fail("WeatherAPI: отсутствует почасовой прогноз");
      }

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("WeatherAPI: array value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("WeatherAPI: array array state");
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleColon() {
      if (_depth == 0) return fail("WeatherAPI: unexpected :");
      Frame& f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ || f.state != FS_OBJ_COLON) return fail("WeatherAPI: unexpected :");
      f.state = FS_OBJ_VALUE;
      return true;
    }

    bool handleComma() {
      if (_depth == 0) return fail("WeatherAPI: unexpected ,");
      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ && f.state == FS_OBJ_COMMA_OR_END) {
        f.state = FS_OBJ_KEY;
        return true;
      }
      if (f.kind == KIND_ARR && f.state == FS_ARR_COMMA_OR_END) {
        f.state = FS_ARR_VALUE;
        return true;
      }
      return fail("WeatherAPI: unexpected ,");
    }

    void classifyKey(uint8_t parentCtx, const char* key, size_t len, bool overflow) {
      _pendingScalar = TGT_SKIP;
      _pendingContainer = CTX_SKIP;
      if (overflow) return;
      if (strlen(key) != len) return;

      if (parentCtx == CTX_ROOT) {
        if (!strcmp(key, "location")) _pendingContainer = CTX_LOCATION;
        else if (!strcmp(key, "current")) _pendingContainer = CTX_CURRENT;
        else if (!strcmp(key, "forecast")) _pendingContainer = CTX_FORECAST;
        else if (!strcmp(key, "error")) _pendingContainer = CTX_ERROR;
      } else if (parentCtx == CTX_LOCATION) {
        if (!strcmp(key, "lat")) _pendingScalar = TGT_LOC_LAT;
        else if (!strcmp(key, "lon")) _pendingScalar = TGT_LOC_LON;
        else if (!strcmp(key, "localtime_epoch")) _pendingScalar = TGT_LOC_TIME_EPOCH;
        else if (!strcmp(key, "localtime")) _pendingScalar = TGT_LOC_TIME;
      } else if (parentCtx == CTX_CURRENT) {
        if (!strcmp(key, "last_updated_epoch")) _pendingScalar = TGT_CUR_LAST_TIME_EPOCH;
        else if (!strcmp(key, "last_updated")) _pendingScalar = TGT_CUR_LAST_TIME;
        else if (!strcmp(key, "temp_c")) _pendingScalar = TGT_CUR_TEMP;
        else if (!strcmp(key, "feelslike_c")) _pendingScalar = TGT_CUR_FEELS;
        else if (!strcmp(key, "dewpoint_c")) _pendingScalar = TGT_CUR_DEW;
        else if (!strcmp(key, "humidity")) _pendingScalar = TGT_CUR_HUMIDITY;
        else if (!strcmp(key, "pressure_mb")) _pendingScalar = TGT_CUR_PRESSURE;
        else if (!strcmp(key, "cloud")) _pendingScalar = TGT_CUR_CLOUD;
        else if (!strcmp(key, "wind_kph")) _pendingScalar = TGT_CUR_WIND_KPH;
        else if (!strcmp(key, "wind_degree")) _pendingScalar = TGT_CUR_WIND_DEG;
        else if (!strcmp(key, "vis_km")) _pendingScalar = TGT_CUR_VIS_KM;
        else if (!strcmp(key, "uv")) _pendingScalar = TGT_CUR_UV;
        else if (!strcmp(key, "precip_mm")) _pendingScalar = TGT_CUR_PRECIP_MM;
        else if (!strcmp(key, "chance_of_rain")) _pendingScalar = TGT_CUR_CHANCE_RAIN;
        else if (!strcmp(key, "chance_of_snow")) _pendingScalar = TGT_CUR_CHANCE_SNOW;
        else if (!strcmp(key, "is_day")) _pendingScalar = TGT_CUR_IS_DAY;
        else if (!strcmp(key, "condition")) _pendingContainer = CTX_CURRENT_CONDITION;
      } else if (parentCtx == CTX_CURRENT_CONDITION) {
        if (!strcmp(key, "text")) _pendingScalar = TGT_COND_TEXT;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_COND_ICON;
        else if (!strcmp(key, "code")) _pendingScalar = TGT_COND_CODE;
      } else if (parentCtx == CTX_FORECAST) {
        if (!strcmp(key, "forecastday")) _pendingContainer = CTX_FORECASTDAY;
      } else if (parentCtx == CTX_DAY_ITEM) {
        if (!strcmp(key, "date")) _pendingScalar = TGT_DAY_DATE;
        else if (!strcmp(key, "day")) _pendingContainer = CTX_DAY;
        else if (!strcmp(key, "astro")) {
          if (_dayIndex == 0) _pendingContainer = CTX_ASTRO;
        } else if (!strcmp(key, "hour")) {
          if (_dayIndex <= 1) _pendingContainer = CTX_HOUR_ARRAY;
        }
      } else if (parentCtx == CTX_DAY) {
        if (!strcmp(key, "maxtemp_c")) _pendingScalar = TGT_DAY_MAXTEMP;
        else if (!strcmp(key, "mintemp_c")) _pendingScalar = TGT_DAY_MINTEMP;
        else if (!strcmp(key, "avgtemp_c")) _pendingScalar = TGT_DAY_AVGTEMP;
        else if (!strcmp(key, "avghumidity")) _pendingScalar = TGT_DAY_AVGHUMIDITY;
        else if (!strcmp(key, "maxwind_kph")) _pendingScalar = TGT_DAY_MAXWIND_KPH;
        else if (!strcmp(key, "avgvis_km")) _pendingScalar = TGT_DAY_AVGVIS_KM;
        else if (!strcmp(key, "totalprecip_mm")) _pendingScalar = TGT_DAY_TOTALPRECIP_MM;
        else if (!strcmp(key, "totalsnow_cm")) _pendingScalar = TGT_DAY_TOTALSNOW_CM;
        else if (!strcmp(key, "uv")) _pendingScalar = TGT_DAY_UV;
        else if (!strcmp(key, "daily_chance_of_rain")) _pendingScalar = TGT_DAY_CHANCE_RAIN;
        else if (!strcmp(key, "daily_chance_of_snow")) _pendingScalar = TGT_DAY_CHANCE_SNOW;
        else if (!strcmp(key, "condition")) _pendingContainer = CTX_DAY_CONDITION;
      } else if (parentCtx == CTX_DAY_CONDITION) {
        if (!strcmp(key, "text")) _pendingScalar = TGT_COND_TEXT;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_COND_ICON;
        else if (!strcmp(key, "code")) _pendingScalar = TGT_COND_CODE;
      } else if (parentCtx == CTX_ASTRO) {
        if (!strcmp(key, "sunrise")) _pendingScalar = TGT_ASTRO_SUNRISE;
        else if (!strcmp(key, "sunset")) _pendingScalar = TGT_ASTRO_SUNSET;
      } else if (parentCtx == CTX_HOUR_ITEM) {
        if (!strcmp(key, "time")) _pendingScalar = TGT_HOUR_TIME;
        else if (!strcmp(key, "time_epoch")) _pendingScalar = TGT_HOUR_TIME_EPOCH;
        else if (!strcmp(key, "temp_c")) _pendingScalar = TGT_HOUR_TEMP;
        else if (!strcmp(key, "feelslike_c")) _pendingScalar = TGT_HOUR_FEELS;
        else if (!strcmp(key, "dewpoint_c")) _pendingScalar = TGT_HOUR_DEW;
        else if (!strcmp(key, "humidity")) _pendingScalar = TGT_HOUR_HUMIDITY;
        else if (!strcmp(key, "pressure_mb")) _pendingScalar = TGT_HOUR_PRESSURE;
        else if (!strcmp(key, "cloud")) _pendingScalar = TGT_HOUR_CLOUD;
        else if (!strcmp(key, "vis_km")) _pendingScalar = TGT_HOUR_VIS_KM;
        else if (!strcmp(key, "wind_kph")) _pendingScalar = TGT_HOUR_WIND_KPH;
        else if (!strcmp(key, "wind_degree")) _pendingScalar = TGT_HOUR_WIND_DEG;
        else if (!strcmp(key, "precip_mm")) _pendingScalar = TGT_HOUR_PRECIP_MM;
        else if (!strcmp(key, "snow_cm")) _pendingScalar = TGT_HOUR_SNOW_CM;
        else if (!strcmp(key, "uv")) _pendingScalar = TGT_HOUR_UV;
        else if (!strcmp(key, "chance_of_rain")) _pendingScalar = TGT_HOUR_CHANCE_RAIN;
        else if (!strcmp(key, "chance_of_snow")) _pendingScalar = TGT_HOUR_CHANCE_SNOW;
        else if (!strcmp(key, "is_day")) _pendingScalar = TGT_HOUR_IS_DAY;
        else if (!strcmp(key, "condition")) _pendingContainer = CTX_HOUR_CONDITION;
      } else if (parentCtx == CTX_HOUR_CONDITION) {
        if (!strcmp(key, "text")) _pendingScalar = TGT_COND_TEXT;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_COND_ICON;
        else if (!strcmp(key, "code")) _pendingScalar = TGT_COND_CODE;
      } else if (parentCtx == CTX_ERROR) {
        if (!strcmp(key, "code")) _pendingScalar = TGT_ERR_CODE;
        else if (!strcmp(key, "message")) _pendingScalar = TGT_ERR_MESSAGE;
      }
    }

    bool handleStringToken(const char* s, size_t len, bool overflow) {
      if (_depth > 0) {
        Frame& f = _frames[_depth - 1];
        if (f.kind == KIND_OBJ &&
            (f.state == FS_OBJ_FIRST_KEY_OR_END || f.state == FS_OBJ_KEY)) {
          f.state = FS_OBJ_COLON;
          classifyKey(f.ctx, s, len, overflow);
          return true;
        }
      }
      return handleScalar(SC_STRING, s, len, 0.0);
    }

    bool handleNumber(double v) {
      return handleScalar(SC_NUMBER, nullptr, 0, v);
    }

    bool handleLiteral(uint8_t kind) {
      return handleScalar(kind, nullptr, 0, 0.0);
    }

    bool handleScalar(uint8_t kind, const char* s, size_t len, double num) {
      if (_depth == 0) return fail("WeatherAPI: unexpected scalar");

      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ) {
        if (f.state != FS_OBJ_VALUE) return fail("WeatherAPI: unexpected value");
        uint8_t target = _pendingScalar;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (target != TGT_SKIP) applyScalar(target, kind, s, len, num);
        f.state = FS_OBJ_COMMA_OR_END;
        return !_failed;
      }

      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_VALUE)
        return fail("WeatherAPI: unexpected array value");

      if (f.ctx == CTX_FORECASTDAY || f.ctx == CTX_HOUR_ARRAY)
        return fail("WeatherAPI: некорректный элемент массива");

      f.state = FS_ARR_COMMA_OR_END;
      f.index++;
      return true;
    }

    void applyScalar(uint8_t target, uint8_t kind, const char* s, size_t len, double num) {
      (void)len;
      const bool isStr = (kind == SC_STRING);
      const bool isNum = (kind == SC_NUMBER);
      float fval = (float)num;

      switch (target) {
        case TGT_COND_TEXT:
          if (!isStr) break;
          switch (_frames[_depth - 1].ctx) {
            case CTX_CURRENT_CONDITION:
              strlcpy(WxConditions[0].Description, s, sizeof(WxConditions[0].Description));
              break;
            case CTX_HOUR_CONDITION:
              strlcpy(WxForecast[_hourIndex].Description, s, sizeof(WxForecast[_hourIndex].Description));
              break;
            case CTX_DAY_CONDITION:
              strlcpy(Daily[_dayIndex].Description, s, sizeof(Daily[_dayIndex].Description));
              break;
            default:
              break;
          }
          _condTextSeen = true;
          _condAny = true;
          break;

        case TGT_COND_ICON:
          if (!isStr) break;
          if (strstr(s, "/night/")) _condIconMode = 2;
          else if (strstr(s, "/day/")) _condIconMode = 1;
          else _condIconMode = 0;
          break;

        case TGT_COND_CODE:
          if (!isNum) break;
          _condCode = toIntValue(num);
          _condCodeSeen = true;
          _condAny = true;
          break;

        case TGT_LOC_LAT:
          if (isNum) _locLat = fval;
          break;
        case TGT_LOC_LON:
          if (isNum) _locLon = fval;
          break;
        case TGT_LOC_TIME_EPOCH:
          if (isNum) _locTimeEpoch = toIntValue(num);
          break;
        case TGT_LOC_TIME:
          if (isStr) _locTimePseudo = WeatherApiParseDateTime(s);
          break;

        case TGT_CUR_LAST_TIME_EPOCH:
          if (isNum) _updTimeEpoch = toIntValue(num);
          break;
        case TGT_CUR_LAST_TIME:
          if (isStr) _updTimePseudo = WeatherApiParseDateTime(s);
          break;
        case TGT_CUR_TEMP:
          if (isNum) {
            WxConditions[0].Temperature = fval;
            _curSeen |= CUR_BIT_TEMP;
          }
          break;
        case TGT_CUR_FEELS:
          if (isNum) {
            WxConditions[0].FeelsLike = fval;
            _curSeen |= CUR_BIT_FEELS;
          }
          break;
        case TGT_CUR_DEW:
          if (isNum) {
            WxConditions[0].DewPoint = fval;
            _curSeen |= CUR_BIT_DEW;
          }
          break;
        case TGT_CUR_HUMIDITY:
          if (isNum) {
            WxConditions[0].Humidity = fval;
            _curSeen |= CUR_BIT_HUM;
          }
          break;
        case TGT_CUR_PRESSURE:
          if (isNum) {
            WxConditions[0].Pressure = fval;
            _curSeen |= CUR_BIT_PRESS;
          }
          break;
        case TGT_CUR_CLOUD:
          if (isNum) {
            WxConditions[0].Cloudcover = roundToInt(fval);
            _curSeen |= CUR_BIT_CLOUD;
          }
          break;
        case TGT_CUR_WIND_KPH:
          if (isNum) {
            WxConditions[0].Windspeed = fval / 3.6f;
            _curSeen |= CUR_BIT_WIND;
          }
          break;
        case TGT_CUR_WIND_DEG:
          if (isNum) {
            WxConditions[0].Winddir = fval;
            _curSeen |= CUR_BIT_WIND_DEG;
          }
          break;
        case TGT_CUR_VIS_KM:
          if (isNum) {
            WxConditions[0].Visibility = roundToInt(fval * 1000.0f);
            _curSeen |= CUR_BIT_VIS;
          }
          break;
        case TGT_CUR_UV:
          if (isNum) {
            WxConditions[0].UVI = fval;
            _curSeen |= CUR_BIT_UV;
          }
          break;
        case TGT_CUR_PRECIP_MM:
          if (isNum) {
            WxConditions[0].Rainfall = fval;
            WxConditions[0].Precipitation = fval;
            _curSeen |= CUR_BIT_PRECIP;
          }
          break;
        case TGT_CUR_CHANCE_RAIN:
          if (isNum) _curCr = toIntValue(num);
          break;
        case TGT_CUR_CHANCE_SNOW:
          if (isNum) _curCs = toIntValue(num);
          break;
        case TGT_CUR_IS_DAY:
          if (isNum) _curIsDay = (toIntValue(num) != 0);
          break;

        case TGT_DAY_DATE:
          if (isStr) {
            if (_dayIndex == 0) copyField(_day0Date, sizeof(_day0Date), s);
            int dt = WeatherApiParseDateNoon(s);
            if (dt > 0) {
              Daily[_dayIndex].Dt = dt;
              _dayDateOk = true;
            }
          }
          break;
        case TGT_DAY_MAXTEMP:
          if (isNum) {
            Daily[_dayIndex].High = fval;
            _daySeen |= DAY_BIT_MAXTEMP;
          }
          break;
        case TGT_DAY_MINTEMP:
          if (isNum) {
            Daily[_dayIndex].Low = fval;
            _daySeen |= DAY_BIT_MINTEMP;
          }
          break;
        case TGT_DAY_AVGTEMP:
          if (isNum) Daily[_dayIndex].Temperature = fval;
          break;
        case TGT_DAY_AVGHUMIDITY:
          if (isNum) Daily[_dayIndex].Humidity = fval;
          break;
        case TGT_DAY_MAXWIND_KPH:
          if (isNum) Daily[_dayIndex].Windspeed = fval / 3.6f;
          break;
        case TGT_DAY_AVGVIS_KM:
          if (isNum) Daily[_dayIndex].Visibility = roundToInt(fval * 1000.0f);
          break;
        case TGT_DAY_TOTALPRECIP_MM:
          if (isNum) {
            Daily[_dayIndex].Precipitation = fval;
            Daily[_dayIndex].Rainfall = fval;
          }
          break;
        case TGT_DAY_TOTALSNOW_CM:
          if (isNum) Daily[_dayIndex].Snowfall = fval * 10.0f;
          break;
        case TGT_DAY_UV:
          if (isNum) Daily[_dayIndex].UVI = fval;
          break;
        case TGT_DAY_CHANCE_RAIN:
          if (isNum) _dayCr = toIntValue(num);
          break;
        case TGT_DAY_CHANCE_SNOW:
          if (isNum) _dayCs = toIntValue(num);
          break;

        case TGT_ASTRO_SUNRISE:
          if (isStr) copyField(_sunrise, sizeof(_sunrise), s);
          break;
        case TGT_ASTRO_SUNSET:
          if (isStr) copyField(_sunset, sizeof(_sunset), s);
          break;

        case TGT_HOUR_TIME:
          if (isStr) {
            int dt = WeatherApiParseDateTime(s);
            if (dt > 0) {
              WxForecast[_hourIndex].Dt = dt;
              _hourTimeOk = true;
              _hourTimeMask |= (1u << _hourIndex);
            }
          }
          break;
        case TGT_HOUR_TIME_EPOCH:
          if (isNum) {
            int ep = toIntValue(num);
            if (ep > 0) {
              if (WxForecast[_hourIndex].Dt <= 0) WxForecast[_hourIndex].Dt = ep;
              _hourTimeOk = true;
            }
          }
          break;
        case TGT_HOUR_TEMP:
          if (isNum) {
            WxForecast[_hourIndex].Temperature = fval;
            _hourSeen |= HOUR_BIT_TEMP;
          }
          break;
        case TGT_HOUR_FEELS:
          if (isNum) {
            WxForecast[_hourIndex].FeelsLike = fval;
            _hourSeen |= HOUR_BIT_FEELS;
          }
          break;
        case TGT_HOUR_DEW:
          if (isNum) WxForecast[_hourIndex].DewPoint = fval;
          break;
        case TGT_HOUR_HUMIDITY:
          if (isNum) WxForecast[_hourIndex].Humidity = fval;
          break;
        case TGT_HOUR_PRESSURE:
          if (isNum) WxForecast[_hourIndex].Pressure = fval;
          break;
        case TGT_HOUR_CLOUD:
          if (isNum) WxForecast[_hourIndex].Cloudcover = roundToInt(fval);
          break;
        case TGT_HOUR_VIS_KM:
          if (isNum) WxForecast[_hourIndex].Visibility = roundToInt(fval * 1000.0f);
          break;
        case TGT_HOUR_WIND_KPH:
          if (isNum) WxForecast[_hourIndex].Windspeed = fval / 3.6f;
          break;
        case TGT_HOUR_WIND_DEG:
          if (isNum) WxForecast[_hourIndex].Winddir = fval;
          break;
        case TGT_HOUR_PRECIP_MM:
          if (isNum) {
            WxForecast[_hourIndex].Precipitation = fval;
            WxForecast[_hourIndex].Rainfall = fval;
          }
          break;
        case TGT_HOUR_SNOW_CM:
          if (isNum) WxForecast[_hourIndex].Snowfall = fval * 10.0f;
          break;
        case TGT_HOUR_UV:
          if (isNum) WxForecast[_hourIndex].UVI = fval;
          break;
        case TGT_HOUR_CHANCE_RAIN:
          if (isNum) _hourCr = toIntValue(num);
          break;
        case TGT_HOUR_CHANCE_SNOW:
          if (isNum) _hourCs = toIntValue(num);
          break;
        case TGT_HOUR_IS_DAY:
          if (isNum) _hourIsDay = (toIntValue(num) != 0);
          break;

        case TGT_ERR_CODE:
          if (isNum) _apiCode = toIntValue(num);
          break;
        case TGT_ERR_MESSAGE:
          if (isStr) copyField(_apiMsg, sizeof(_apiMsg), s);
          break;

        default:
          break;
      }
    }
};

class WeatherApiDecodeSink : public Stream {
   public:
    explicit WeatherApiDecodeSink(WeatherApiStreamDecoder& decoder) : _decoder(decoder) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
      if (_failed || _decoder.failed()) {
        _failed = true;
        return 0;
      }
      if (!_decoder.feed(data, size)) {
        _failed = true;
        return 0;
      }
      return size;
    }

    bool failed() const { return _failed; }

   private:
    WeatherApiStreamDecoder& _decoder;
    bool _failed = false;
};

bool ReceiveWeatherApiWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr) {
    errCode = 0;
    errStr = "";
    printHeap("[WEATHERAPI] запрос");
    if (print) DEBUG(SIMBOL_WAR, "[WEATHERAPI][Receive] FreeHeap before request: ", ESP.getFreeHeap(), " bytes");

    bool hasKey = false;
    for (const char* p = settings.weatherapi_api_key; p && *p; p++) {
        if (!isspace((unsigned char)*p)) {
            hasKey = true;
            break;
        }
    }
    if (!hasKey) {
        errCode = 401;
        errStr = "WeatherAPI API key не задан";
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] API key не задан");
        return false;
    }

    client.stop();
    BoundedHTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    char url[256];
    snprintf(url, sizeof(url),
             "https://api.weatherapi.com/v1/forecast.json?key=%s&q=%.5f,%.5f"
             "&days=7&aqi=no&alerts=no",
             settings.weatherapi_api_key, settings.latitude, settings.longitude);

    if (!http.begin(url)) {
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN,
                             "WeatherAPI: ошибка подготовки HTTP-соединения");
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP begin failed");
        return false;
    }
    static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
    http.setUserAgent(userAgent);
    http.addHeader("Accept", "application/json");
    http.setConnectTimeout(15000);
    http.setTimeout(20000);

    if (print) {
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] lat: ", settings.latitude);
        DEBUG(SIMBOL_INFO, "[WEATHERAPI] lon: ", settings.longitude);
    }

    int httpCode = http.GET();
    printHeap("[WEATHERAPI] HTTP-ответ получен");
    if (httpCode <= 0) {
        errCode = (int16_t)httpCode;
        errStr = http.errorToString(httpCode);
        if (!errStr.length()) errStr = "WeatherAPI: ошибка соединения";
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP GET failed code=", httpCode, "");
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP GET error: ", http.errorToString(httpCode));
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] WiFi status: ", WiFi.status());
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] RSSI: ", WiFi.RSSI());
        http.end();
        client.stop();
        return false;
    }

    if (httpCode != HTTP_CODE_OK) {
        errCode = (int16_t)httpCode;
        errStr = "";
        WeatherApiStreamDecoder errDecoder(print, errCode, errStr);
        WeatherApiDecodeSink errSink(errDecoder);
        int streamed = http.writeToStream(&errSink);
        http.end();
        client.stop();
        if (streamed > 0 && !errSink.failed() && !errDecoder.failed()) {
            errDecoder.finish();
        }
        String httpErr = http.errorToString(httpCode);
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP error code=", httpCode, "");
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP error text: ", httpErr);
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] WiFi status: ", WiFi.status());
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] RSSI: ", WiFi.RSSI());
        if (!errDecoder.hasApiError()) {
            errCode = (int16_t)httpCode;
            errStr = "WeatherAPI HTTP ";
            errStr += httpCode;
            if (httpErr.length()) {
                errStr += ": ";
                errStr += httpErr;
            }
        }
        if (errStr.length()) DEBUG(SIMBOL_ERR, "[WEATHERAPI] ", errStr);
        return false;
    }

    // Тело ответа разбирается по мере чтения напрямую в глобальные структуры:
    // без weather_payload, без GSON DOM и без копии всего ответа в куче.
    clearWeatherData();
    WeatherApiStreamDecoder decoder(print, errCode, errStr);
    WeatherApiDecodeSink sink(decoder);
    int bodyTotal = http.writeToStream(&sink);

    // Закрываем HTTPS/TLS до финализации и любых String/Debug.
    http.end();
    client.stop();
    printHeap("[WEATHERAPI] соединение закрыто");
    String streamErr = (bodyTotal <= 0) ? http.errorToString(bodyTotal) : String("");

    if (bodyTotal <= 0 || sink.failed() || decoder.failed()) {
        if (decoder.failed() && errCode == -1) {
            String detail = decoder.errorText() ? String(decoder.errorText()) : errStr;
            bool badData = detail.indexOf("отсутствует") >= 0 ||
                           detail.indexOf("invalid current time") >= 0 ||
                           detail.indexOf("не JSON") >= 0;
            setWeatherFetchError(&errCode, &errStr,
                                 badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                                 detail.c_str());
        } else if (!errStr.length()) {
            if (bodyTotal < 0) {
                errCode = (int16_t)bodyTotal;
                errStr = streamErr;
            } else if (decoder.errorText()) {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_JSON_PARSE,
                                     decoder.errorText());
            } else if (sink.failed()) {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_READ,
                                     "ошибка сохранения ответа");
            } else {
                setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_BAD_DATA,
                                     "сервер вернул пустой ответ");
            }
        }
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] Stream decode failed: ", errStr);
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] HTTP body total: ", bodyTotal, " bytes");
        return false;
    }

    if (print) DEBUG(SIMBOL_INFO, "[WEATHERAPI] Payload size: ", decoder.bytesReceived(), " bytes");

    bool ok = decoder.finish();
    printHeap("[WEATHERAPI] после разбора JSON");
    if (!ok) {
        if (decoder.failed() && errCode == -1) {
            String detail = decoder.errorText() ? String(decoder.errorText()) : errStr;
            bool badData = detail.indexOf("отсутствует") >= 0 ||
                           detail.indexOf("invalid current time") >= 0 ||
                           detail.indexOf("не JSON") >= 0;
            setWeatherFetchError(&errCode, &errStr,
                                 badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                                 detail.c_str());
        } else if (errCode == 0) {
            setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_JSON_PARSE,
                                 decoder.errorText() ? decoder.errorText()
                                                     : "WeatherAPI: ошибка разбора ответа");
        }
        DEBUG(SIMBOL_ERR, "[WEATHERAPI] Decode failed: ", errStr);
    }
    return ok;
}


// -----------------------------------------------------------------------------------------
// Visual Crossing: общие вспомогательные функции.
static int VisualCrossingParseTimeOfDay(const char* s) {
  if (!s || !s[0]) return -1;
  int hh = 0, mm = 0, ss = 0;
  int n = sscanf(s, "%d:%d:%d", &hh, &mm, &ss);
  if (n < 2) return -1;
  if (hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59) return -1;
  return hh * 3600 + mm * 60 + ss;
}

static int VisualCrossingCombineDateAndTime(const char* dateYmd, int secOfDay) {
  if (!dateYmd || !dateYmd[0] || secOfDay < 0 || secOfDay > 86399) return 0;
  int y = 0, mo = 0, d = 0;
  if (sscanf(dateYmd, "%d-%d-%d", &y, &mo, &d) != 3) return 0;
  return WeatherApiDateToEpoch(y, mo, d, secOfDay / 3600, (secOfDay / 60) % 60, secOfDay % 60);
}

static int VisualCrossingPseudoHour(int pseudoEpoch) {
  if (pseudoEpoch <= 0) return -1;
  time_t t = pseudoEpoch;
  struct tm tmv;
  gmtime_r(&t, &tmv);
  return tmv.tm_hour;
}

static int VisualCrossingParseHmsOnPseudoDate(int pseudoEpoch, const char* hms) {
  int sec = VisualCrossingParseTimeOfDay(hms);
  if (sec < 0 || pseudoEpoch <= 0) return 0;
  time_t t = pseudoEpoch;
  struct tm tmv;
  gmtime_r(&t, &tmv);
  return WeatherApiDateToEpoch(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                               sec / 3600, (sec / 60) % 60, sec % 60);
}

static int VisualCrossingParseHmsOnDateStr(const char* dateYmd, const char* hms) {
  int sec = VisualCrossingParseTimeOfDay(hms);
  if (sec < 0) return 0;
  return VisualCrossingCombineDateAndTime(dateYmd, sec);
}

static float VisualCrossingPercentToRatio(float v) {
  if (v <= 0.0f) return 0.0f;
  if (v >= 100.0f) return 1.0f;
  return v / 100.0f;
}

static void VisualCrossingLowerCopy(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  size_t i = 0;
  if (src) {
    while (i + 1 < cap && src[i]) {
      dst[i] = (char)tolower((unsigned char)src[i]);
      i++;
    }
  }
  dst[i] = '\0';
}

static uint8_t VisualCrossingIconBase(const char* rawIcon, const char* text) {
  char lower[32];
  VisualCrossingLowerCopy(lower, sizeof(lower), rawIcon);
  int base = 0;
  if (lower[0]) {
    if (strstr(lower, "thunder")) base = 11;
    else if (strstr(lower, "sleet") || strstr(lower, "snow") ||
             strstr(lower, "ice") || strstr(lower, "freez"))
      base = 13;
    else if (strstr(lower, "shower")) base = 9;
    else if (strstr(lower, "rain") || strstr(lower, "drizzle")) base = 10;
    else if (strstr(lower, "fog") || strstr(lower, "mist") || strstr(lower, "haze")) base = 50;
    else if (strstr(lower, "partly")) base = 2;
    else if (strstr(lower, "clear") || strstr(lower, "sunny")) base = 1;
    else if (strstr(lower, "cloud") || strstr(lower, "overcast")) base = 4;
  }
  if (!base) base = WeatherApiTextToBase(text);
  if (!base) base = 4;
  return (uint8_t)base;
}

// 0 — без суффикса, 1 — дневной вариант, 2 — ночной вариант.
static uint8_t VisualCrossingIconVariant(const char* rawIcon) {
  if (!rawIcon || !rawIcon[0]) return 0;
  char lower[32];
  VisualCrossingLowerCopy(lower, sizeof(lower), rawIcon);
  if (strstr(lower, "night")) return 2;
  if (strstr(lower, "day")) return 1;
  return 0;
}

static void VisualCrossingParseIconKind(const char* rawIcon, const char* text, uint8_t& base, uint8_t& variant) {
  base = VisualCrossingIconBase(rawIcon, text);
  variant = VisualCrossingIconVariant(rawIcon);
}

static void VisualCrossingBuildIcon(uint8_t base, uint8_t variant, int localHour, bool forceDay, char out[4]) {
  bool day;
  if (forceDay) day = true;
  else if (variant == 1) day = true;
  else if (variant == 2) day = false;
  else if (localHour >= 0 && localHour <= 23) day = (localHour >= 6 && localHour < 18);
  else day = true;
  unsigned b = (base > 99) ? 99u : (unsigned)base;
  if (b == 50) {
    out[0] = '5';
    out[1] = '0';
  } else if (b >= 10) {
    out[0] = (char)('0' + (b / 10));
    out[1] = (char)('0' + (b % 10));
  } else {
    out[0] = '0';
    out[1] = (char)('0' + b);
  }
  out[2] = day ? 'd' : 'n';
  out[3] = '\0';
}


// -----------------------------------------------------------------------------------------
// Потоковый JSON-декодер Visual Crossing Timeline Weather API.
// Ответ разбирается по мере чтения в WxConditions/WxForecast/Daily без DOM/GSON.
class VisualCrossingStreamDecoder {
   public:
    VisualCrossingStreamDecoder(bool print, int16_t& errCode, String& errStr,
                                bool clearHourly = true, bool requireHours = true)
        : _print(print), _errCode(errCode), _errStr(errStr),
          _clearHourly(clearHourly), _requireHours(requireHours) {
      memset(_frames, 0, sizeof(_frames));
      _locLat = settings.latitude;
      _locLon = settings.longitude;
      _day0Date[0] = '\0';
      _day1Date[0] = '\0';
      _day0Sunrise[0] = '\0';
      _day0Sunset[0] = '\0';
      _tzName[0] = '\0';
      _curSunrise[0] = '\0';
      _curSunset[0] = '\0';
      _curIconRaw[0] = '\0';
      _dayIconRaw[0] = '\0';
      _hourIconRaw[0] = '\0';
      _tokBuf[0] = '\0';
    }

    bool feed(const uint8_t* data, size_t len) {
      if (_failed) return false;
      if (!len) return true;
      if (!data) return fail("Visual Crossing: null input");
      for (size_t i = 0; i < len; i++) {
        _bytes++;
        if (!feedByte((char)data[i])) return false;
      }
      return true;
    }

    bool finish() {
      if (_finished) return _result;
      _finished = true;

      if (!_failed) {
        if (_mode == MODE_STRING) fail("Visual Crossing: обрыв строки JSON");
        else if (_mode == MODE_LITERAL) fail("Visual Crossing: обрыв литерала JSON");
        else if (_mode == MODE_NUMBER || _numState != NUM_NONE) fail("Visual Crossing: обрыв числа JSON");
        else if (!_rootCompleted || _depth != 0) fail("Visual Crossing: некорректный JSON");
        else if (!_rootIsObject) fail("Visual Crossing: ответ не JSON-объект");
      }

      if (!_failed) {
        if (!_sawCurrent || !_currentDone)
          fail("Visual Crossing: отсутствует currentConditions");
        else if (!_sawDays || _d_count == 0)
          fail("Visual Crossing: отсутствует прогноз days");
        else if (_requireHours && (!_sawHourArray || _hoursTotal == 0 || _h_count == 0))
          fail("Visual Crossing: отсутствует почасовой прогноз");
      }

      if (_failed) {
        _result = false;
        if (_print) DEBUG(SIMBOL_ERR, "[VISUALCROSSING] JSON decode failed: ",
                          _errorMsg ? _errorMsg : "unknown");
        return false;
      }

      int tzOffset = settings.timeZone * 3600;
      if (_tzOffsetSeen && _tzOffsetHours >= -14.0f && _tzOffsetHours <= 14.0f) {
        float v = _tzOffsetHours * 3600.0f;
        tzOffset = (int)(v >= 0 ? v + 0.5f : v - 0.5f);
      }
      float lat = (_locLatSeen && _locLat >= -90.0f && _locLat <= 90.0f) ? _locLat : settings.latitude;
      float lon = (_locLonSeen && _locLon >= -180.0f && _locLon <= 180.0f) ? _locLon : settings.longitude;

      int curDt = 0;
      if (_curEpoch > 0) curDt = _curEpoch + tzOffset;
      else if (_curTimeOfDay >= 0) curDt = VisualCrossingCombineDateAndTime(_day0Date, _curTimeOfDay);
      if (!isPlausibleWeatherUnix(curDt)) {
        fail("Visual Crossing: отсутствует время currentConditions");
        return false;
      }
      Forecast_record_type& cur = WxConditions[0];
      cur.Timezone = tzOffset;
      cur.lat = lat;
      cur.lon = lon;
      cur.Dt = curDt;
      int curLocalHour = VisualCrossingPseudoHour(curDt);
      char icon[4];
      VisualCrossingBuildIcon(_curBase, _curVariant, curLocalHour, false, icon);
      strlcpy(cur.Icon, icon, sizeof(cur.Icon));
      cur.IsDay = (icon[2] == 'd');

      cur.Sunrise = _curSunrise[0] ? VisualCrossingParseHmsOnPseudoDate(curDt, _curSunrise) : 0;
      if (!cur.Sunrise && _day0Sunrise[0]) cur.Sunrise = VisualCrossingParseHmsOnDateStr(_day0Date, _day0Sunrise);
      cur.Sunset = _curSunset[0] ? VisualCrossingParseHmsOnPseudoDate(curDt, _curSunset) : 0;
      if (!cur.Sunset && _day0Sunset[0]) cur.Sunset = VisualCrossingParseHmsOnDateStr(_day0Date, _day0Sunset);

      for (int i = 0; i < _h_count; i++) {
        Forecast_record_type& rec = WxForecast[i];
        rec.Timezone = tzOffset;
        rec.lat = lat;
        rec.lon = lon;
        int dt = 0;
        if (_hourEpochArr[i] > 0) dt = _hourEpochArr[i] + tzOffset;
        else if (_hourTimeSec[i] >= 0) {
          const char* dateYmd = (_hourDay[i] == 1 && _day1Date[0]) ? _day1Date : _day0Date;
          dt = VisualCrossingCombineDateAndTime(dateYmd, _hourTimeSec[i]);
        }
        if (dt <= 0) {
          fail("Visual Crossing: отсутствует время почасового прогноза");
          return false;
        }
        rec.Dt = dt;
        int hour = (_hourTimeSec[i] >= 0) ? (_hourTimeSec[i] / 3600) : VisualCrossingPseudoHour(dt);
        VisualCrossingBuildIcon(_hourBase[i], _hourVariant[i], hour, false, icon);
        strlcpy(rec.Icon, icon, sizeof(rec.Icon));
        rec.IsDay = (icon[2] == 'd');
      }
      if (_clearHourly) {
        for (int i = _h_count; i < max_readings; i++) SevenTimerClearRecord(WxForecast[i]);
      }

      for (int i = 0; i < _d_count; i++) {
        Forecast_record_type& rec = Daily[i];
        rec.Timezone = tzOffset;
        rec.lat = lat;
        rec.lon = lon;
      }
      for (int i = _d_count; i < max_dayly_readings; i++) SevenTimerClearRecord(Daily[i]);

      // Осадки на оставшуюся часть текущих локальных суток. Для второго
      // запроса используются почасовые записи, сохранённые после первого.
      float remaining = 0.0f;
      float remainingRain = 0.0f;
      float remainingSnow = 0.0f;
      if (_d_count > 0 && weatherSumRemainingToday(WxForecast, max_readings, curDt,
                                                   remaining, remainingRain, remainingSnow)) {
        Daily[0].Precipitation = remaining;
        Daily[0].Rainfall = remainingRain;
        Daily[0].Snowfall = remainingSnow;
        if (_print) DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Remaining today precipitation: ", remaining);
      }

      // Почасовой прогноз сохраняется между первым и вторым запросами.
      float pressure_trend = 0.0f;
      if (WxForecast[2].Dt != 0) {
        pressure_trend = cur.Pressure - WxForecast[2].Pressure;
      } else if (WxForecast[1].Dt != 0) {
        pressure_trend = cur.Pressure - WxForecast[1].Pressure;
      }
      pressure_trend = ((int)(pressure_trend * 10)) / 10.0f;
      strlcpy(cur.Trend, "=", sizeof(cur.Trend));
      if (pressure_trend > 0) strlcpy(cur.Trend, "+", sizeof(cur.Trend));
      if (pressure_trend < 0) strlcpy(cur.Trend, "-", sizeof(cur.Trend));
      if (pressure_trend == 0) strlcpy(cur.Trend, "0", sizeof(cur.Trend));

      if (_print) {
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Timezone: ", cur.Timezone);
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Dt: ", ConvertUnixTime(cur.Dt));
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Temp: ", cur.Temperature, "°C");
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Icon: ", cur.Icon);
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Hourly: ", String(_h_count));
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Daily: ", String(_d_count));
        DEBUG(SIMBOL_INFO, "[VISUALCROSSING] TimezoneName: ", _tzName);
        DEBUG(SIMBOL_WAR, "[VISUALCROSSING][Decode] Done");
      }
      _result = true;
      return true;
    }

    bool failed() const { return _failed; }
    const char* errorText() const { return _errorMsg; }
    size_t bytesReceived() const { return _bytes; }

   private:
    static const uint8_t VC_MAX_DEPTH = 16;
    static const uint8_t TOKEN_CAP = 128;
    static const int VC_HOUR_CAP = 24;
    static const int VC_DAY_CAP = 7;

    enum : uint8_t {
      CTX_ROOT = 0,
      CTX_CURRENT,
      CTX_DAYS,
      CTX_DAY_ITEM,
      CTX_DAY_HOURS,
      CTX_HOUR_ITEM,
      CTX_SKIP
    };

    enum : uint8_t {
      TGT_SKIP = 0,
      TGT_ROOT_LAT,
      TGT_ROOT_LON,
      TGT_ROOT_TIMEZONE,
      TGT_ROOT_TZOFFSET,

      TGT_CUR_DATETIME,
      TGT_CUR_EPOCH,
      TGT_CUR_TEMP,
      TGT_CUR_FEELS,
      TGT_CUR_DEW,
      TGT_CUR_HUMIDITY,
      TGT_CUR_PRECIP,
      TGT_CUR_PRECIPPROB,
      TGT_CUR_SNOW,
      TGT_CUR_WINDSPEED,
      TGT_CUR_WINDDIR,
      TGT_CUR_PRESSURE,
      TGT_CUR_VISIBILITY,
      TGT_CUR_CLOUDCOVER,
      TGT_CUR_UVINDEX,
      TGT_CUR_CONDITIONS,
      TGT_CUR_ICON,
      TGT_CUR_SUNRISE,
      TGT_CUR_SUNSET,

      TGT_DAY_DATETIME,
      TGT_DAY_MAXTEMP,
      TGT_DAY_MINTEMP,
      TGT_DAY_TEMP,
      TGT_DAY_HUMIDITY,
      TGT_DAY_WINDSPEED,
      TGT_DAY_WINDDIR,
      TGT_DAY_PRESSURE,
      TGT_DAY_VISIBILITY,
      TGT_DAY_PRECIP,
      TGT_DAY_PRECIPPROB,
      TGT_DAY_SNOW,
      TGT_DAY_CLOUDCOVER,
      TGT_DAY_UVINDEX,
      TGT_DAY_CONDITIONS,
      TGT_DAY_ICON,
      TGT_DAY_SUNRISE,
      TGT_DAY_SUNSET,

      TGT_HOUR_DATETIME,
      TGT_HOUR_EPOCH,
      TGT_HOUR_TEMP,
      TGT_HOUR_FEELS,
      TGT_HOUR_DEW,
      TGT_HOUR_HUMIDITY,
      TGT_HOUR_PRECIP,
      TGT_HOUR_PRECIPPROB,
      TGT_HOUR_SNOW,
      TGT_HOUR_WINDSPEED,
      TGT_HOUR_WINDDIR,
      TGT_HOUR_PRESSURE,
      TGT_HOUR_VISIBILITY,
      TGT_HOUR_CLOUDCOVER,
      TGT_HOUR_UVINDEX,
      TGT_HOUR_CONDITIONS,
      TGT_HOUR_ICON
    };

    enum : uint32_t {
      CUR_BIT_TEMP = 1u << 0,
      CUR_BIT_FEELS = 1u << 1,
      DAY_BIT_DATE = 1u << 0,
      DAY_BIT_MAXTEMP = 1u << 1,
      DAY_BIT_MINTEMP = 1u << 2,
      HOUR_BIT_TEMP = 1u << 0,
      HOUR_BIT_FEELS = 1u << 1
    };

    enum : uint8_t { KIND_OBJ = 0, KIND_ARR = 1 };

    enum : uint8_t {
      FS_OBJ_FIRST_KEY_OR_END = 0,
      FS_OBJ_KEY,
      FS_OBJ_COLON,
      FS_OBJ_VALUE,
      FS_OBJ_COMMA_OR_END,
      FS_ARR_FIRST_VALUE_OR_END,
      FS_ARR_VALUE,
      FS_ARR_COMMA_OR_END
    };

    enum : uint8_t { SC_STRING = 0, SC_NUMBER, SC_TRUE, SC_FALSE, SC_NULL };
    enum : uint8_t { MODE_NORMAL = 0, MODE_STRING, MODE_NUMBER, MODE_LITERAL };

    enum : uint8_t {
      NUM_NONE = 0,
      NUM_SIGN,
      NUM_ZERO,
      NUM_INT,
      NUM_DOT,
      NUM_FRAC,
      NUM_EXP,
      NUM_EXP_SIGN,
      NUM_EXP_DIGITS
    };

    enum : uint8_t { STR_ESC_NONE = 0, STR_ESC_SLASH, STR_ESC_UHEX };

    struct Frame {
      uint8_t ctx;
      uint8_t kind;
      uint8_t state;
      uint16_t index;
    };

    bool _print;
    int16_t& _errCode;
    String& _errStr;
    bool _clearHourly;
    bool _requireHours;

    bool _finished = false;
    bool _result = false;
    bool _failed = false;
    const char* _errorMsg = nullptr;
    size_t _bytes = 0;

    uint8_t _mode = MODE_NORMAL;
    uint8_t _depth = 0;
    Frame _frames[VC_MAX_DEPTH];
    bool _rootStarted = false;
    bool _rootCompleted = false;
    bool _rootIsObject = false;
    uint8_t _pendingScalar = TGT_SKIP;
    uint8_t _pendingContainer = CTX_SKIP;

    char _tokBuf[TOKEN_CAP];
    uint8_t _tokLen = 0;
    bool _tokOverflow = false;
    uint8_t _strEsc = STR_ESC_NONE;
    uint8_t _strHexLeft = 0;
    uint16_t _strCode = 0;

    uint8_t _numState = NUM_NONE;
    bool _numNeg = false;
    double _numMantissa = 0;
    int _numFracDigits = 0;
    int _numExpValue = 0;
    bool _numExpNeg = false;

    uint8_t _litType = SC_TRUE;
    uint8_t _litPos = 0;

    float _locLat = 0.0f;
    float _locLon = 0.0f;
    bool _locLatSeen = false;
    bool _locLonSeen = false;
    float _tzOffsetHours = 0.0f;
    bool _tzOffsetSeen = false;
    char _tzName[32];

    bool _sawCurrent = false;
    bool _currentDone = false;
    uint32_t _curSeen = 0;
    int _curEpoch = 0;
    int _curTimeOfDay = -1;
    float _curPop = 0.0f;
    bool _curCondAny = false;
    uint8_t _curBase = 0;
    uint8_t _curVariant = 0;
    char _curIconRaw[32];
    char _curSunrise[16];
    char _curSunset[16];

    bool _sawDays = false;
    uint16_t _daysTotal = 0;
    int _d_count = 0;

    int _dayIndex = 0;
    uint32_t _daySeen = 0;
    float _dayPop = 0.0f;
    bool _dayCondAny = false;
    bool _dayHoursStarted = false;
    char _dayIconRaw[32];
    char _day0Date[16];
    char _day1Date[16];
    char _day0Sunrise[16];
    char _day0Sunset[16];
    char _daySunrise[16];
    char _daySunset[16];

    bool _sawHourArray = false;
    uint16_t _hoursTotal = 0;
    int _h_count = 0;
    int _hourIndex = 0;
    int _hourStartHour = 0;
    uint32_t _hourSeen = 0;
    int _hourEpoch = 0;
    int _hourTimeOfDay = -1;
    float _hourPop = 0.0f;
    bool _hourCondAny = false;
    char _hourIconRaw[32];
    uint8_t _hourBase[VC_HOUR_CAP];
    uint8_t _hourVariant[VC_HOUR_CAP];
    int _hourEpochArr[VC_HOUR_CAP];
    int16_t _hourTimeSec[VC_HOUR_CAP];
    uint8_t _hourDay[VC_HOUR_CAP];

    bool fail(const char* msg) {
      if (!_failed) {
        _failed = true;
        _errorMsg = msg;
        _errCode = -1;
        _errStr = msg;
        
      }
      return false;
    }

    static int toIntValue(double v) {
      if (v > 2147483647.0) return 2147483647;
      if (v < -2147483648.0) return -2147483647 - 1;
      return (int)(v >= 0 ? v + 0.5 : v - 0.5);
    }

    static int roundToInt(float v) {
      return (int)(v >= 0 ? v + 0.5f : v - 0.5f);
    }

    static void copyField(char* dst, size_t cap, const char* src) {
      if (!dst || !cap) return;
      size_t i = 0;
      if (src) {
        while (i + 1 < cap && src[i]) {
          dst[i] = src[i];
          i++;
        }
      }
      dst[i] = '\0';
    }

    void appendTok(char c) {
      if (_tokLen + 1 < TOKEN_CAP) {
        _tokBuf[_tokLen++] = c;
        _tokBuf[_tokLen] = '\0';
      } else {
        _tokOverflow = true;
      }
    }

    void appendTokUtf8(uint16_t cp) {
      size_t len = _tokLen;
      if (cp <= 0x7F) {
        appendTok((char)cp);
        return;
      } else if (cp <= 0x7FF) {
        if (len + 2 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xC0 | (cp >> 6));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      } else {
        if (len + 3 < TOKEN_CAP) {
          _tokBuf[len++] = (char)(0xE0 | (cp >> 12));
          _tokBuf[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
          _tokBuf[len++] = (char)(0x80 | (cp & 0x3F));
          _tokLen = (uint8_t)len;
          _tokBuf[_tokLen] = '\0';
        } else {
          _tokOverflow = true;
        }
      }
    }

    static int hexVal(char c) {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    }

    void startString() {
      _mode = MODE_STRING;
      _tokLen = 0;
      _tokBuf[0] = '\0';
      _tokOverflow = false;
      _strEsc = STR_ESC_NONE;
      _strHexLeft = 0;
      _strCode = 0;
    }

    void startLiteral(uint8_t type, char first) {
      (void)first;
      _mode = MODE_LITERAL;
      _litType = type;
      _litPos = 1;
    }

    void startNumber(char c) {
      _mode = MODE_NUMBER;
      _numNeg = false;
      _numMantissa = 0;
      _numFracDigits = 0;
      _numExpValue = 0;
      _numExpNeg = false;
      if (c == '-') {
        _numNeg = true;
        _numState = NUM_SIGN;
      } else if (c == '0') {
        _numState = NUM_ZERO;
      } else {
        _numState = NUM_INT;
        _numMantissa = (double)(c - '0');
      }
    }

    bool consumeStringByte(char c) {
      if (_strEsc == STR_ESC_NONE) {
        if (c == '"') {
          _mode = MODE_NORMAL;
          handleStringToken(_tokBuf, _tokLen, _tokOverflow);
          return !_failed;
        }
        if (c == '\\') {
          _strEsc = STR_ESC_SLASH;
          return true;
        }
        if ((unsigned char)c < 0x20) return fail("Visual Crossing: control char in string");
        appendTok(c);
        return true;
      }

      if (_strEsc == STR_ESC_SLASH) {
        switch (c) {
          case '"': appendTok('"'); break;
          case '\\': appendTok('\\'); break;
          case '/': appendTok('/'); break;
          case 'b': appendTok('\b'); break;
          case 'f': appendTok('\f'); break;
          case 'n': appendTok('\n'); break;
          case 'r': appendTok('\r'); break;
          case 't': appendTok('\t'); break;
          case 'u':
            _strEsc = STR_ESC_UHEX;
            _strHexLeft = 4;
            _strCode = 0;
            return true;
          default:
            return fail("Visual Crossing: bad string escape");
        }
        _strEsc = STR_ESC_NONE;
        return true;
      }

      int hv = hexVal(c);
      if (hv < 0) return fail("Visual Crossing: bad unicode escape");
      _strCode = (uint16_t)((_strCode << 4) | (uint16_t)hv);
      _strHexLeft--;
      if (_strHexLeft == 0) {
        appendTokUtf8(_strCode);
        _strEsc = STR_ESC_NONE;
      }
      return true;
    }

    bool consumeLiteralByte(char c) {
      const char* want = "null";
      if (_litType == SC_TRUE) want = "true";
      else if (_litType == SC_FALSE) want = "false";
      if (want[_litPos] == '\0' || c != want[_litPos]) return fail("Visual Crossing: invalid literal");
      _litPos++;
      if (want[_litPos] == '\0') {
        _mode = MODE_NORMAL;
        handleLiteral(_litType);
        return !_failed;
      }
      return true;
    }

    int consumeNumberByte(char c) {
      if (c >= '0' && c <= '9') {
        int d = c - '0';
        switch (_numState) {
          case NUM_SIGN:
            _numMantissa = (double)d;
            _numState = (d == 0) ? NUM_ZERO : NUM_INT;
            return 0;
          case NUM_ZERO:
            return fail("Visual Crossing: leading zero in number") ? 0 : -1;
          case NUM_INT:
            _numMantissa = _numMantissa * 10.0 + d;
            return 0;
          case NUM_DOT:
            _numMantissa = _numMantissa * 10.0 + d;
            _numFracDigits = 1;
            _numState = NUM_FRAC;
            return 0;
          case NUM_FRAC:
            if (_numFracDigits < 350) {
              _numMantissa = _numMantissa * 10.0 + d;
              _numFracDigits++;
            }
            return 0;
          case NUM_EXP:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_SIGN:
            _numExpValue = d;
            _numState = NUM_EXP_DIGITS;
            return 0;
          case NUM_EXP_DIGITS:
            if (_numExpValue < 10000) _numExpValue = _numExpValue * 10 + d;
            return 0;
          default:
            return -1;
        }
      }

      if (c == '.') {
        if (_numState == NUM_ZERO || _numState == NUM_INT) {
          _numState = NUM_DOT;
          return 0;
        }
        return fail("Visual Crossing: bad decimal point") ? 0 : -1;
      }

      if (c == 'e' || c == 'E') {
        if (_numState == NUM_ZERO || _numState == NUM_INT || _numState == NUM_FRAC) {
          _numState = NUM_EXP;
          _numExpValue = 0;
          _numExpNeg = false;
          return 0;
        }
        return fail("Visual Crossing: bad exponent") ? 0 : -1;
      }

      if (c == '+' || c == '-') {
        if (_numState == NUM_EXP) {
          if (c == '-') _numExpNeg = true;
          _numState = NUM_EXP_SIGN;
          return 0;
        }
        return fail("Visual Crossing: bad number sign") ? 0 : -1;
      }

      if (_numState != NUM_ZERO && _numState != NUM_INT &&
          _numState != NUM_FRAC && _numState != NUM_EXP_DIGITS) {
        return fail("Visual Crossing: incomplete number") ? 0 : -1;
      }

      finalizeNumber();
      if (_failed) return -1;
      return 1;
    }

    void finalizeNumber() {
      int exp = (_numExpNeg ? -_numExpValue : _numExpValue) - _numFracDigits;
      double v;
      if (_numMantissa == 0.0) {
        v = 0.0;
      } else {
        v = _numMantissa;
        if (exp != 0) v *= pow(10.0, (double)exp);
      }
      if (_numNeg) v = -v;
      _numState = NUM_NONE;
      _mode = MODE_NORMAL;
      handleNumber(v);
    }

    bool feedByte(char c) {
      for (;;) {
        if (_failed) return false;
        if (_mode == MODE_STRING) return consumeStringByte(c);
        if (_mode == MODE_LITERAL) return consumeLiteralByte(c);
        if (_mode == MODE_NUMBER) {
          int r = consumeNumberByte(c);
          if (r < 0) return false;
          if (r == 0) return true;
          continue;
        }

        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') return true;
        if (_rootCompleted) return fail("Visual Crossing: trailing data after JSON");
        switch (c) {
          case '{': return handleBeginObj();
          case '}': return handleEndObj();
          case '[': return handleBeginArr();
          case ']': return handleEndArr();
          case ':': return handleColon();
          case ',': return handleComma();
          case '"': startString(); return true;
          case 't': startLiteral(SC_TRUE, c); return true;
          case 'f': startLiteral(SC_FALSE, c); return true;
          case 'n': startLiteral(SC_NULL, c); return true;
          default:
            if (c == '-' || (c >= '0' && c <= '9')) {
              startNumber(c);
              return true;
            }
            return fail("Visual Crossing: unexpected character");
        }
      }
    }

    bool pushFrame(uint8_t ctx, uint8_t kind) {
      if (_depth >= VC_MAX_DEPTH) return fail("Visual Crossing: depth exceeded");
      Frame& f = _frames[_depth++];
      f.ctx = ctx;
      f.kind = kind;
      f.state = (kind == KIND_OBJ) ? FS_OBJ_FIRST_KEY_OR_END : FS_ARR_FIRST_VALUE_OR_END;
      f.index = 0;
      return true;
    }

    bool handleBeginObj() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("Visual Crossing: unexpected root object");
        _rootStarted = true;
        _rootIsObject = true;
        return pushFrame(CTX_ROOT, KIND_OBJ);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("Visual Crossing: unexpected object");
        ctx = _pendingContainer;
        if (ctx != CTX_CURRENT && ctx != CTX_SKIP)
          return fail("Visual Crossing: неожиданный объект");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("Visual Crossing: unexpected object in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (parent.ctx == CTX_DAYS) {
          if (parent.index < max_dayly_readings && parent.index < VC_DAY_CAP) {
            _dayIndex = parent.index;
            _daySeen = 0;
            _dayPop = 0.0f;
            _dayCondAny = false;
            _dayHoursStarted = false;
            _dayIconRaw[0] = '\0';
            _daySunrise[0] = '\0';
            _daySunset[0] = '\0';
            if (_dayIndex == 0) {
              _day0Date[0] = '\0';
              _day0Sunrise[0] = '\0';
              _day0Sunset[0] = '\0';
            } else if (_dayIndex == 1) {
              _day1Date[0] = '\0';
            }
            SevenTimerClearRecord(Daily[_dayIndex]);
            ctx = CTX_DAY_ITEM;
          }
        } else if (parent.ctx == CTX_DAY_HOURS) {
          // 24-часовое окно с текущего локального часа: остаток сегодняшнего
          // дня и начало следующего.
          int slot = -1;
          if (_dayIndex == 0) slot = (int)parent.index - _hourStartHour;
          else if (_dayIndex == 1)
            slot = VC_HOUR_CAP - _hourStartHour + (int)parent.index;
          if (slot >= 0 && slot < max_readings && slot < VC_HOUR_CAP) {
            _hourIndex = slot;
            _hourSeen = 0;
            _hourEpoch = 0;
            _hourTimeOfDay = -1;
            _hourPop = 0.0f;
            _hourCondAny = false;
            _hourIconRaw[0] = '\0';
            _hourDay[_hourIndex] = (uint8_t)_dayIndex;
            SevenTimerClearRecord(WxForecast[_hourIndex]);
            ctx = CTX_HOUR_ITEM;
          }
        }
      }

      if (ctx == CTX_CURRENT) {
        _sawCurrent = true;
        _currentDone = false;
        _curSeen = 0;
        _curEpoch = 0;
        _curTimeOfDay = -1;
        _curPop = 0.0f;
        _curCondAny = false;
        _curBase = 0;
        _curVariant = 0;
        _curIconRaw[0] = '\0';
        _curSunrise[0] = '\0';
        _curSunset[0] = '\0';
        SevenTimerClearRecord(WxConditions[0]);
      }

      return pushFrame(ctx, KIND_OBJ);
    }

    bool handleEndObj() {
      if (_depth == 0) return fail("Visual Crossing: unexpected }");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ) return fail("Visual Crossing: unexpected }");
      if (f.state != FS_OBJ_FIRST_KEY_OR_END && f.state != FS_OBJ_COMMA_OR_END)
        return fail("Visual Crossing: unexpected }");

      _depth--;

      if (f.ctx == CTX_CURRENT) {
        if (!(_curSeen & CUR_BIT_TEMP))
          return fail("Visual Crossing: неполные данные currentConditions");
        if (!_curCondAny)
          return fail("Visual Crossing: отсутствуют условия currentConditions");
        if (!(_curEpoch > 0 || _curTimeOfDay >= 0))
          return fail("Visual Crossing: отсутствует время currentConditions");
        Forecast_record_type& cur = WxConditions[0];
        if (!(_curSeen & CUR_BIT_FEELS)) cur.FeelsLike = cur.Temperature;
        cur.PoP = VisualCrossingPercentToRatio(_curPop);
        VisualCrossingParseIconKind(_curIconRaw, cur.Description, _curBase, _curVariant);
        _currentDone = true;
      } else if (f.ctx == CTX_HOUR_ITEM) {
        if (!(_hourSeen & HOUR_BIT_TEMP))
          return fail("Visual Crossing: неполные данные почасового прогноза");
        if (!_hourCondAny)
          return fail("Visual Crossing: отсутствуют условия почасового прогноза");
        if (!(_hourEpoch > 0 || _hourTimeOfDay >= 0))
          return fail("Visual Crossing: отсутствует время почасового прогноза");
        Forecast_record_type& rec = WxForecast[_hourIndex];
        if (!(_hourSeen & HOUR_BIT_FEELS)) rec.FeelsLike = rec.Temperature;
        rec.PoP = VisualCrossingPercentToRatio(_hourPop);
        uint8_t base = 0, variant = 0;
        VisualCrossingParseIconKind(_hourIconRaw, rec.Description, base, variant);
        _hourBase[_hourIndex] = base;
        _hourVariant[_hourIndex] = variant;
        _hourEpochArr[_hourIndex] = _hourEpoch;
        _hourTimeSec[_hourIndex] = (int16_t)_hourTimeOfDay;
        if (_hourIndex + 1 > _h_count) _h_count = _hourIndex + 1;
      } else if (f.ctx == CTX_DAY_ITEM) {
        if ((_daySeen & (DAY_BIT_DATE | DAY_BIT_MAXTEMP | DAY_BIT_MINTEMP)) !=
            (DAY_BIT_DATE | DAY_BIT_MAXTEMP | DAY_BIT_MINTEMP))
          return fail("Visual Crossing: неполные данные дня прогноза");
        if (!_dayCondAny)
          return fail("Visual Crossing: отсутствуют условия дня прогноза");
        Forecast_record_type& rec = Daily[_dayIndex];
        rec.PoP = VisualCrossingPercentToRatio(_dayPop);
        char icon[4];
        VisualCrossingBuildIcon(VisualCrossingIconBase(_dayIconRaw, rec.Description),
                                VisualCrossingIconVariant(_dayIconRaw), 12, true, icon);
        strlcpy(rec.Icon, icon, sizeof(rec.Icon));
        rec.IsDay = true;
        if (_daySunrise[0]) rec.Sunrise = VisualCrossingParseHmsOnPseudoDate(rec.Dt, _daySunrise);
        if (_daySunset[0]) rec.Sunset = VisualCrossingParseHmsOnPseudoDate(rec.Dt, _daySunset);
        if (_dayIndex == 0) {
          copyField(_day0Sunrise, sizeof(_day0Sunrise), _daySunrise);
          copyField(_day0Sunset, sizeof(_day0Sunset), _daySunset);
        }
        if (_dayIndex + 1 > _d_count) _d_count = _dayIndex + 1;
      }

      if (_failed) return false;

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("Visual Crossing: object value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("Visual Crossing: object array state");
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleBeginArr() {
      if (_depth == 0) {
        if (_rootStarted || _rootCompleted) return fail("Visual Crossing: unexpected root array");
        _rootStarted = true;
        return pushFrame(CTX_SKIP, KIND_ARR);
      }

      Frame& parent = _frames[_depth - 1];
      uint8_t ctx = CTX_SKIP;

      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("Visual Crossing: unexpected array");
        ctx = _pendingContainer;
        if (ctx != CTX_DAYS && ctx != CTX_DAY_HOURS && ctx != CTX_SKIP)
          return fail("Visual Crossing: неожиданный массив");
        // Во втором запросе почасовые массивы не разбираем и не очищаем WxForecast.
        if (ctx == CTX_DAY_HOURS && !_clearHourly) ctx = CTX_SKIP;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("Visual Crossing: unexpected array in array");
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
      }

      if (ctx == CTX_DAYS) {
        _sawDays = true;
        _daysTotal = 0;
        _d_count = 0;
      } else if (ctx == CTX_DAY_HOURS) {
        if (!_sawHourArray) {
          _sawHourArray = true;
          _h_count = 0;
          int tzOffset = settings.timeZone * 3600;
          if (_tzOffsetSeen && _tzOffsetHours >= -14.0f && _tzOffsetHours <= 14.0f) {
            float v = _tzOffsetHours * 3600.0f;
            tzOffset = (int)(v >= 0 ? v + 0.5f : v - 0.5f);
          }
          int nowLocal = weatherPseudoLocalNow(tzOffset, 0);
          _hourStartHour = nowLocal > 0 ? (int)((nowLocal / 3600) % 24) : 0;
        }
        _hoursTotal = 0;
        _dayHoursStarted = true;
      }

      return pushFrame(ctx, KIND_ARR);
    }

    bool handleEndArr() {
      if (_depth == 0) return fail("Visual Crossing: unexpected ]");
      Frame f = _frames[_depth - 1];
      if (f.kind != KIND_ARR) return fail("Visual Crossing: unexpected ]");
      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_COMMA_OR_END)
        return fail("Visual Crossing: unexpected ]");

      _depth--;
      if (f.ctx == CTX_DAYS) {
        _daysTotal = f.index;
      } else if (f.ctx == CTX_DAY_HOURS) {
        _hoursTotal = f.index;
        if (_requireHours && _hoursTotal == 0) return fail("Visual Crossing: отсутствует почасовой прогноз");
      }

      if (_depth == 0) {
        _rootCompleted = true;
        return true;
      }

      Frame& parent = _frames[_depth - 1];
      if (parent.kind == KIND_OBJ) {
        if (parent.state != FS_OBJ_VALUE) return fail("Visual Crossing: array value state");
        parent.state = FS_OBJ_COMMA_OR_END;
      } else {
        if (parent.state != FS_ARR_FIRST_VALUE_OR_END && parent.state != FS_ARR_VALUE)
          return fail("Visual Crossing: array array state");
        parent.state = FS_ARR_COMMA_OR_END;
        parent.index++;
      }
      return true;
    }

    bool handleColon() {
      if (_depth == 0) return fail("Visual Crossing: unexpected :");
      Frame& f = _frames[_depth - 1];
      if (f.kind != KIND_OBJ || f.state != FS_OBJ_COLON) return fail("Visual Crossing: unexpected :");
      f.state = FS_OBJ_VALUE;
      return true;
    }

    bool handleComma() {
      if (_depth == 0) return fail("Visual Crossing: unexpected ,");
      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ && f.state == FS_OBJ_COMMA_OR_END) {
        f.state = FS_OBJ_KEY;
        return true;
      }
      if (f.kind == KIND_ARR && f.state == FS_ARR_COMMA_OR_END) {
        f.state = FS_ARR_VALUE;
        return true;
      }
      return fail("Visual Crossing: unexpected ,");
    }

    void classifyKey(uint8_t parentCtx, const char* key, size_t len, bool overflow) {
      _pendingScalar = TGT_SKIP;
      _pendingContainer = CTX_SKIP;
      if (overflow) return;
      if (strlen(key) != len) return;

      if (parentCtx == CTX_ROOT) {
        if (!strcmp(key, "latitude")) _pendingScalar = TGT_ROOT_LAT;
        else if (!strcmp(key, "longitude")) _pendingScalar = TGT_ROOT_LON;
        else if (!strcmp(key, "timezone")) _pendingScalar = TGT_ROOT_TIMEZONE;
        else if (!strcmp(key, "tzoffset")) _pendingScalar = TGT_ROOT_TZOFFSET;
        else if (!strcmp(key, "days")) _pendingContainer = CTX_DAYS;
        else if (!strcmp(key, "currentConditions")) _pendingContainer = CTX_CURRENT;
      } else if (parentCtx == CTX_CURRENT) {
        if (!strcmp(key, "datetime")) _pendingScalar = TGT_CUR_DATETIME;
        else if (!strcmp(key, "datetimeEpoch")) _pendingScalar = TGT_CUR_EPOCH;
        else if (!strcmp(key, "temp")) _pendingScalar = TGT_CUR_TEMP;
        else if (!strcmp(key, "feelslike")) _pendingScalar = TGT_CUR_FEELS;
        else if (!strcmp(key, "dew")) _pendingScalar = TGT_CUR_DEW;
        else if (!strcmp(key, "humidity")) _pendingScalar = TGT_CUR_HUMIDITY;
        else if (!strcmp(key, "precip")) _pendingScalar = TGT_CUR_PRECIP;
        else if (!strcmp(key, "precipprob")) _pendingScalar = TGT_CUR_PRECIPPROB;
        else if (!strcmp(key, "snow")) _pendingScalar = TGT_CUR_SNOW;
        else if (!strcmp(key, "windspeed")) _pendingScalar = TGT_CUR_WINDSPEED;
        else if (!strcmp(key, "winddir")) _pendingScalar = TGT_CUR_WINDDIR;
        else if (!strcmp(key, "pressure")) _pendingScalar = TGT_CUR_PRESSURE;
        else if (!strcmp(key, "visibility")) _pendingScalar = TGT_CUR_VISIBILITY;
        else if (!strcmp(key, "cloudcover")) _pendingScalar = TGT_CUR_CLOUDCOVER;
        else if (!strcmp(key, "uvindex")) _pendingScalar = TGT_CUR_UVINDEX;
        else if (!strcmp(key, "conditions")) _pendingScalar = TGT_CUR_CONDITIONS;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_CUR_ICON;
        else if (!strcmp(key, "sunrise")) _pendingScalar = TGT_CUR_SUNRISE;
        else if (!strcmp(key, "sunset")) _pendingScalar = TGT_CUR_SUNSET;
      } else if (parentCtx == CTX_DAY_ITEM) {
        if (!strcmp(key, "datetime")) _pendingScalar = TGT_DAY_DATETIME;
        else if (!strcmp(key, "tempmax")) _pendingScalar = TGT_DAY_MAXTEMP;
        else if (!strcmp(key, "tempmin")) _pendingScalar = TGT_DAY_MINTEMP;
        else if (!strcmp(key, "temp")) _pendingScalar = TGT_DAY_TEMP;
        else if (!strcmp(key, "humidity")) _pendingScalar = TGT_DAY_HUMIDITY;
        else if (!strcmp(key, "windspeed")) _pendingScalar = TGT_DAY_WINDSPEED;
        else if (!strcmp(key, "winddir")) _pendingScalar = TGT_DAY_WINDDIR;
        else if (!strcmp(key, "pressure")) _pendingScalar = TGT_DAY_PRESSURE;
        else if (!strcmp(key, "visibility")) _pendingScalar = TGT_DAY_VISIBILITY;
        else if (!strcmp(key, "precip")) _pendingScalar = TGT_DAY_PRECIP;
        else if (!strcmp(key, "precipprob")) _pendingScalar = TGT_DAY_PRECIPPROB;
        else if (!strcmp(key, "snow")) _pendingScalar = TGT_DAY_SNOW;
        else if (!strcmp(key, "cloudcover")) _pendingScalar = TGT_DAY_CLOUDCOVER;
        else if (!strcmp(key, "uvindex")) _pendingScalar = TGT_DAY_UVINDEX;
        else if (!strcmp(key, "conditions")) _pendingScalar = TGT_DAY_CONDITIONS;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_DAY_ICON;
        else if (!strcmp(key, "sunrise")) _pendingScalar = TGT_DAY_SUNRISE;
        else if (!strcmp(key, "sunset")) _pendingScalar = TGT_DAY_SUNSET;
        else if (!strcmp(key, "hours")) {
          if (_dayIndex <= 1 && !_dayHoursStarted) _pendingContainer = CTX_DAY_HOURS;
        }
      } else if (parentCtx == CTX_HOUR_ITEM) {
        if (!strcmp(key, "datetime")) _pendingScalar = TGT_HOUR_DATETIME;
        else if (!strcmp(key, "datetimeEpoch")) _pendingScalar = TGT_HOUR_EPOCH;
        else if (!strcmp(key, "temp")) _pendingScalar = TGT_HOUR_TEMP;
        else if (!strcmp(key, "feelslike")) _pendingScalar = TGT_HOUR_FEELS;
        else if (!strcmp(key, "dew")) _pendingScalar = TGT_HOUR_DEW;
        else if (!strcmp(key, "humidity")) _pendingScalar = TGT_HOUR_HUMIDITY;
        else if (!strcmp(key, "precip")) _pendingScalar = TGT_HOUR_PRECIP;
        else if (!strcmp(key, "precipprob")) _pendingScalar = TGT_HOUR_PRECIPPROB;
        else if (!strcmp(key, "snow")) _pendingScalar = TGT_HOUR_SNOW;
        else if (!strcmp(key, "windspeed")) _pendingScalar = TGT_HOUR_WINDSPEED;
        else if (!strcmp(key, "winddir")) _pendingScalar = TGT_HOUR_WINDDIR;
        else if (!strcmp(key, "pressure")) _pendingScalar = TGT_HOUR_PRESSURE;
        else if (!strcmp(key, "visibility")) _pendingScalar = TGT_HOUR_VISIBILITY;
        else if (!strcmp(key, "cloudcover")) _pendingScalar = TGT_HOUR_CLOUDCOVER;
        else if (!strcmp(key, "uvindex")) _pendingScalar = TGT_HOUR_UVINDEX;
        else if (!strcmp(key, "conditions")) _pendingScalar = TGT_HOUR_CONDITIONS;
        else if (!strcmp(key, "icon")) _pendingScalar = TGT_HOUR_ICON;
      }
    }

    bool handleStringToken(const char* s, size_t len, bool overflow) {
      if (_depth > 0) {
        Frame& f = _frames[_depth - 1];
        if (f.kind == KIND_OBJ &&
            (f.state == FS_OBJ_FIRST_KEY_OR_END || f.state == FS_OBJ_KEY)) {
          f.state = FS_OBJ_COLON;
          classifyKey(f.ctx, s, len, overflow);
          return true;
        }
      }
      return handleScalar(SC_STRING, s, len, 0.0);
    }

    bool handleNumber(double v) { return handleScalar(SC_NUMBER, nullptr, 0, v); }
    bool handleLiteral(uint8_t kind) { return handleScalar(kind, nullptr, 0, 0.0); }

    bool handleScalar(uint8_t kind, const char* s, size_t len, double num) {
      if (_depth == 0) return fail("Visual Crossing: unexpected scalar");

      Frame& f = _frames[_depth - 1];
      if (f.kind == KIND_OBJ) {
        if (f.state != FS_OBJ_VALUE) return fail("Visual Crossing: unexpected value");
        uint8_t target = _pendingScalar;
        _pendingScalar = TGT_SKIP;
        _pendingContainer = CTX_SKIP;
        if (target != TGT_SKIP) applyScalar(target, f.ctx, kind, s, len, num);
        f.state = FS_OBJ_COMMA_OR_END;
        return !_failed;
      }

      if (f.state != FS_ARR_FIRST_VALUE_OR_END && f.state != FS_ARR_VALUE)
        return fail("Visual Crossing: unexpected array value");
      if (f.ctx == CTX_DAYS || f.ctx == CTX_DAY_HOURS)
        return fail("Visual Crossing: некорректный элемент массива");
      f.state = FS_ARR_COMMA_OR_END;
      f.index++;
      return true;
    }

    void applyScalar(uint8_t target, uint8_t ctx, uint8_t kind, const char* s, size_t len, double num) {
      (void)len;
      const bool isStr = (kind == SC_STRING);
      const bool isNum = (kind == SC_NUMBER);
      const float fval = (float)num;
      const char* str = s ? s : "";

      switch (target) {
        case TGT_ROOT_LAT:
          if (isNum) {
            _locLat = fval;
            _locLatSeen = true;
          }
          break;
        case TGT_ROOT_LON:
          if (isNum) {
            _locLon = fval;
            _locLonSeen = true;
          }
          break;
        case TGT_ROOT_TIMEZONE:
          if (isStr) copyField(_tzName, sizeof(_tzName), str);
          break;
        case TGT_ROOT_TZOFFSET:
          if (isNum) {
            _tzOffsetHours = fval;
            _tzOffsetSeen = true;
          }
          break;

        case TGT_CUR_DATETIME:
          if (isStr) _curTimeOfDay = VisualCrossingParseTimeOfDay(str);
          break;
        case TGT_CUR_EPOCH:
          if (isNum) {
            int ep = toIntValue(num);
            if (ep > 0) _curEpoch = ep;
          }
          break;
        case TGT_CUR_TEMP:
          if (isNum) {
            WxConditions[0].Temperature = fval;
            _curSeen |= CUR_BIT_TEMP;
          }
          break;
        case TGT_CUR_FEELS:
          if (isNum) {
            WxConditions[0].FeelsLike = fval;
            _curSeen |= CUR_BIT_FEELS;
          }
          break;
        case TGT_CUR_DEW:
          if (isNum) WxConditions[0].DewPoint = fval;
          break;
        case TGT_CUR_HUMIDITY:
          if (isNum) WxConditions[0].Humidity = fval;
          break;
        case TGT_CUR_PRECIP:
          if (isNum) {
            WxConditions[0].Rainfall = fval;
            WxConditions[0].Precipitation = fval;
          }
          break;
        case TGT_CUR_PRECIPPROB:
          if (isNum) _curPop = fval;
          break;
        case TGT_CUR_SNOW:
          if (isNum) WxConditions[0].Snowfall = fval * 10.0f;
          break;
        case TGT_CUR_WINDSPEED:
          if (isNum) WxConditions[0].Windspeed = fval / 3.6f;
          break;
        case TGT_CUR_WINDDIR:
          if (isNum) WxConditions[0].Winddir = fval;
          break;
        case TGT_CUR_PRESSURE:
          if (isNum) WxConditions[0].Pressure = fval;
          break;
        case TGT_CUR_VISIBILITY:
          if (isNum) WxConditions[0].Visibility = roundToInt(fval * 1000.0f);
          break;
        case TGT_CUR_CLOUDCOVER:
          if (isNum) WxConditions[0].Cloudcover = roundToInt(fval);
          break;
        case TGT_CUR_UVINDEX:
          if (isNum) WxConditions[0].UVI = fval;
          break;
        case TGT_CUR_CONDITIONS:
          if (isStr) {
            strlcpy(WxConditions[0].Description, str, sizeof(WxConditions[0].Description));
            if (str[0]) _curCondAny = true;
          }
          break;
        case TGT_CUR_ICON:
          if (isStr) {
            copyField(_curIconRaw, sizeof(_curIconRaw), str);
            if (str[0]) _curCondAny = true;
          }
          break;
        case TGT_CUR_SUNRISE:
          if (isStr) copyField(_curSunrise, sizeof(_curSunrise), str);
          break;
        case TGT_CUR_SUNSET:
          if (isStr) copyField(_curSunset, sizeof(_curSunset), str);
          break;

        case TGT_DAY_DATETIME:
          if (isStr) {
            int dt = WeatherApiParseDateNoon(str);
            if (dt > 0) {
              Daily[_dayIndex].Dt = dt;
              _daySeen |= DAY_BIT_DATE;
              if (_dayIndex == 0) copyField(_day0Date, sizeof(_day0Date), str);
              else if (_dayIndex == 1) copyField(_day1Date, sizeof(_day1Date), str);
            }
          }
          break;
        case TGT_DAY_MAXTEMP:
          if (isNum) {
            Daily[_dayIndex].High = fval;
            _daySeen |= DAY_BIT_MAXTEMP;
          }
          break;
        case TGT_DAY_MINTEMP:
          if (isNum) {
            Daily[_dayIndex].Low = fval;
            _daySeen |= DAY_BIT_MINTEMP;
          }
          break;
        case TGT_DAY_TEMP:
          if (isNum) Daily[_dayIndex].Temperature = fval;
          break;
        case TGT_DAY_HUMIDITY:
          if (isNum) Daily[_dayIndex].Humidity = fval;
          break;
        case TGT_DAY_WINDSPEED:
          if (isNum) Daily[_dayIndex].Windspeed = fval / 3.6f;
          break;
        case TGT_DAY_WINDDIR:
          if (isNum) Daily[_dayIndex].Winddir = fval;
          break;
        case TGT_DAY_PRESSURE:
          if (isNum) Daily[_dayIndex].Pressure = fval;
          break;
        case TGT_DAY_VISIBILITY:
          if (isNum) Daily[_dayIndex].Visibility = roundToInt(fval * 1000.0f);
          break;
        case TGT_DAY_PRECIP:
          if (isNum) {
            Daily[_dayIndex].Precipitation = fval;
            Daily[_dayIndex].Rainfall = fval;
          }
          break;
        case TGT_DAY_PRECIPPROB:
          if (isNum) _dayPop = fval;
          break;
        case TGT_DAY_SNOW:
          if (isNum) Daily[_dayIndex].Snowfall = fval * 10.0f;
          break;
        case TGT_DAY_CLOUDCOVER:
          if (isNum) Daily[_dayIndex].Cloudcover = roundToInt(fval);
          break;
        case TGT_DAY_UVINDEX:
          if (isNum) Daily[_dayIndex].UVI = fval;
          break;
        case TGT_DAY_CONDITIONS:
          if (isStr) {
            strlcpy(Daily[_dayIndex].Description, str, sizeof(Daily[_dayIndex].Description));
            if (str[0]) _dayCondAny = true;
          }
          break;
        case TGT_DAY_ICON:
          if (isStr) {
            copyField(_dayIconRaw, sizeof(_dayIconRaw), str);
            if (str[0]) _dayCondAny = true;
          }
          break;
        case TGT_DAY_SUNRISE:
          if (isStr) copyField(_daySunrise, sizeof(_daySunrise), str);
          break;
        case TGT_DAY_SUNSET:
          if (isStr) copyField(_daySunset, sizeof(_daySunset), str);
          break;

        case TGT_HOUR_DATETIME:
          if (isStr) _hourTimeOfDay = VisualCrossingParseTimeOfDay(str);
          break;
        case TGT_HOUR_EPOCH:
          if (isNum) {
            int ep = toIntValue(num);
            if (ep > 0) _hourEpoch = ep;
          }
          break;
        case TGT_HOUR_TEMP:
          if (isNum) {
            WxForecast[_hourIndex].Temperature = fval;
            _hourSeen |= HOUR_BIT_TEMP;
          }
          break;
        case TGT_HOUR_FEELS:
          if (isNum) {
            WxForecast[_hourIndex].FeelsLike = fval;
            _hourSeen |= HOUR_BIT_FEELS;
          }
          break;
        case TGT_HOUR_DEW:
          if (isNum) WxForecast[_hourIndex].DewPoint = fval;
          break;
        case TGT_HOUR_HUMIDITY:
          if (isNum) WxForecast[_hourIndex].Humidity = fval;
          break;
        case TGT_HOUR_PRECIP:
          if (isNum) {
            WxForecast[_hourIndex].Precipitation = fval;
            WxForecast[_hourIndex].Rainfall = fval;
          }
          break;
        case TGT_HOUR_PRECIPPROB:
          if (isNum) _hourPop = fval;
          break;
        case TGT_HOUR_SNOW:
          if (isNum) WxForecast[_hourIndex].Snowfall = fval * 10.0f;
          break;
        case TGT_HOUR_WINDSPEED:
          if (isNum) WxForecast[_hourIndex].Windspeed = fval / 3.6f;
          break;
        case TGT_HOUR_WINDDIR:
          if (isNum) WxForecast[_hourIndex].Winddir = fval;
          break;
        case TGT_HOUR_PRESSURE:
          if (isNum) WxForecast[_hourIndex].Pressure = fval;
          break;
        case TGT_HOUR_VISIBILITY:
          if (isNum) WxForecast[_hourIndex].Visibility = roundToInt(fval * 1000.0f);
          break;
        case TGT_HOUR_CLOUDCOVER:
          if (isNum) WxForecast[_hourIndex].Cloudcover = roundToInt(fval);
          break;
        case TGT_HOUR_UVINDEX:
          if (isNum) WxForecast[_hourIndex].UVI = fval;
          break;
        case TGT_HOUR_CONDITIONS:
          if (isStr) {
            strlcpy(WxForecast[_hourIndex].Description, str, sizeof(WxForecast[_hourIndex].Description));
            if (str[0]) _hourCondAny = true;
          }
          break;
        case TGT_HOUR_ICON:
          if (isStr) {
            copyField(_hourIconRaw, sizeof(_hourIconRaw), str);
            if (str[0]) _hourCondAny = true;
          }
          break;
        default:
          break;
      }
    }
};

class VisualCrossingDecodeSink : public Stream {
   public:
    explicit VisualCrossingDecodeSink(VisualCrossingStreamDecoder& decoder) : _decoder(decoder) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
      if (_failed || _decoder.failed()) {
        _failed = true;
        return 0;
      }
      if (!_decoder.feed(data, size)) {
        _failed = true;
        return 0;
      }
      return size;
    }

    bool failed() const { return _failed; }

   private:
    VisualCrossingStreamDecoder& _decoder;
    bool _failed = false;
};

class VisualCrossingErrorSink : public Stream {
   public:
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
      if (_failed) return 0;
      if (!data && size) {
        _failed = true;
        return 0;
      }
      for (size_t i = 0; i < size && _len + 1 < sizeof(_buf); i++) {
        _buf[_len++] = (char)data[i];
      }
      _buf[_len] = '\0';
      return size;
    }

    bool failed() const { return _failed; }
    const char* text() const { return _buf; }

   private:
    char _buf[256];
    size_t _len = 0;
    bool _failed = false;
};

static String VisualCrossingExtractErrorMessage(const char* raw) {
  if (!raw) return String("");
  String s(raw);
  s.trim();
  if (!s.length()) return String("");

  if (s.startsWith("{")) {
    int k = s.indexOf("\"message\"");
    if (k < 0) k = s.indexOf("\"error\"");
    if (k >= 0) {
      int colon = s.indexOf(':', k + 7);
      int q1 = (colon >= 0) ? s.indexOf('"', colon + 1) : -1;
      if (q1 >= 0) {
        int q2 = s.indexOf('"', q1 + 1);
        if (q2 > q1) {
          String msg = s.substring(q1 + 1, q2);
          msg.trim();
          if (msg.length()) return msg;
        }
      }
    }
  }

  String out = "";
  for (size_t i = 0; i < s.length() && out.length() < 160; i++) {
    char c = s[i];
    if (c == '\r' || c == '\n' || c == '\t') {
      if (out.length() && out[out.length() - 1] != ' ') out += ' ';
    } else if ((unsigned char)c >= 0x20) {
      out += c;
    }
  }
  out.trim();
  return out;
}

static void VisualCrossingCopyKey(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  size_t n = 0;
  if (src) {
    for (const char* p = src; *p && n + 1 < cap; p++) {
      if (!isspace((unsigned char)*p)) dst[n++] = *p;
    }
  }
  dst[n] = '\0';
}

static bool VisualCrossingAppendKeyToUrl(char* url, size_t urlCap, const char* key) {
  size_t len = strlen(url);
  if (len + 6 >= urlCap) return false;
  memcpy(url + len, "&key=", 5);
  len += 5;
  for (const char* p = key; p && *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      if (len + 1 >= urlCap) return false;
      url[len++] = (char)c;
    } else {
      if (len + 3 >= urlCap) return false;
      static const char hex[] = "0123456789ABCDEF";
      url[len++] = '%';
      url[len++] = hex[c >> 4];
      url[len++] = hex[c & 0x0F];
    }
  }
  url[len] = '\0';
  return true;
}

bool ReceiveVisualCrossingWeather(WiFiClient& client, bool print, int16_t& errCode, String& errStr) {
  errCode = 0;
  errStr = "";
  (void)client;  // Сигнатура оставлена для совместимости с общим интерфейсом источников.

  printHeap("[VISUALCROSSING] запрос");
  if (print) DEBUG(SIMBOL_WAR, "[VISUALCROSSING][Receive] FreeHeap before request: ", ESP.getFreeHeap(), " bytes");

  bool useKey = settings.use_visualcrossing_api_key;
  char keyBuf[40] = {0};
  if (useKey) {
    VisualCrossingCopyKey(keyBuf, sizeof(keyBuf), settings.visualcrossing_api_key);
    if (!keyBuf[0]) {
      errCode = 401;
      errStr = "Visual Crossing API key не задан";
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] API key не задан");
      return false;
    }
  }

  static const char elements[] =
      "datetime,datetimeEpoch,temp,feelslike,tempmax,tempmin,dew,humidity,"
      "precip,precipprob,snow,windspeed,winddir,pressure,visibility,cloudcover,uvindex,"
      "conditions,icon,sunrise,sunset";

  // Каждый запрос разбирается потоково. Первый заполняет current + 24 часа,
  // второй — семь дневных записей, не затрагивая уже заполненный WxForecast.
  auto performRequest = [&](const char* dateRange, const char* include,
                            bool clearHourly, bool requireHours) -> bool {
    char url[768];
    int n = snprintf(url, sizeof(url),
                     "https://weather.visualcrossing.com/VisualCrossingWebServices/rest/services/timeline/"
                     "%.5f,%.5f/%s?unitGroup=metric&include=%s&elements=%s&contentType=json",
                     settings.latitude, settings.longitude, dateRange, include, elements);
    if (n < 0 || n >= (int)sizeof(url)) {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN,
                           "Visual Crossing: слишком длинный URL запроса");
      return false;
    }
    if (useKey && !VisualCrossingAppendKeyToUrl(url, sizeof(url), keyBuf)) {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN,
                           "Visual Crossing: не удалось добавить API key в запрос");
      return false;
    }

    WiFiClientSecure secureClient;
    secureClient.setInsecure();
    secureClient.setTimeout(20000);

    BoundedHTTPClient http;
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setConnectTimeout(15000);
    http.setTimeout(20000);

    if (print) {
      DEBUG(SIMBOL_INFO, "[VISUALCROSSING] URL range: ", dateRange);
      DEBUG(SIMBOL_INFO, "[VISUALCROSSING] include: ", include);
      DEBUG(SIMBOL_INFO, "[VISUALCROSSING] FreeHeap before HTTPS: ", ESP.getFreeHeap());
    }

    if (!http.begin(secureClient, url)) {
      setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_HTTP_BEGIN,
                           "Visual Crossing: ошибка подготовки HTTPS-соединения");
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP begin failed");
      http.end();
      secureClient.stop();
      return false;
    }

    static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
    http.setUserAgent(userAgent);
    http.addHeader("Accept", "application/json");
    http.addHeader("Accept-Encoding", "identity");

    DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Начало HTTPS GET");
    int httpCode = http.GET();
    printHeap("[VISUALCROSSING] HTTP-ответ получен");

    if (httpCode <= 0) {
      String httpError = http.errorToString(httpCode);
      errCode = (int16_t)httpCode;
      errStr = httpError.length() ? httpError : "Visual Crossing: ошибка соединения";
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP GET failed code=", httpCode);
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP GET error: ", errStr);
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] WiFi status: ", WiFi.status());
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] RSSI: ", WiFi.RSSI());
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] FreeHeap: ", ESP.getFreeHeap());
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] Largest block: ", ESP.getMaxAllocHeap());
      http.end();
      secureClient.stop();
      printHeap("[VISUALCROSSING] после ошибки соединения");
      return false;
    }

    DEBUG(SIMBOL_INFO, "[VISUALCROSSING] HTTP status: ", httpCode);
    if (httpCode != HTTP_CODE_OK) {
      errCode = (int16_t)httpCode;
      VisualCrossingErrorSink errBody;
      http.writeToStream(&errBody);
      http.end();
      secureClient.stop();

      String msg = VisualCrossingExtractErrorMessage(errBody.text());
      if (msg.length()) errStr = msg;
      else if (httpCode == 401) errStr = "Visual Crossing: неверный API key (HTTP 401)";
      else if (httpCode == 429) errStr = "Visual Crossing: превышен лимит запросов (HTTP 429)";
      else {
        errStr = "Visual Crossing HTTP ";
        errStr += httpCode;
      }
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP error code=", httpCode);
      if (msg.length()) DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP error text: ", msg);
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] ", errStr);
      return false;
    }

    if (clearHourly) clearWeatherData();
    VisualCrossingStreamDecoder decoder(print, errCode, errStr, clearHourly, requireHours);
    VisualCrossingDecodeSink sink(decoder);
    int bodyTotal = http.writeToStream(&sink);
    String streamErr = (bodyTotal <= 0) ? http.errorToString(bodyTotal) : String("");

    http.end();
    secureClient.stop();
    printHeap("[VISUALCROSSING] соединение закрыто");

    if (bodyTotal <= 0 || sink.failed() || decoder.failed()) {
      if (decoder.failed() && errCode == -1) {
        String detail = decoder.errorText() ? String(decoder.errorText()) : errStr;
        bool badData = detail.indexOf("отсутствует") >= 0 ||
                       detail.indexOf("нет ") >= 0 ||
                       detail.indexOf("invalid") >= 0;
        setWeatherFetchError(&errCode, &errStr,
                             badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                             detail.c_str());
      } else if (!errStr.length()) {
        if (bodyTotal < 0) {
          errCode = (int16_t)bodyTotal;
          errStr = streamErr;
        } else if (decoder.errorText()) {
          setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_JSON_PARSE,
                               decoder.errorText());
        } else if (sink.failed()) {
          setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_PAYLOAD_READ,
                               "ошибка сохранения ответа");
        } else {
          setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_BAD_DATA,
                               "сервер вернул пустой ответ");
        }
      }
      if (errCode == 0) errCode = WEATHER_ERR_UNKNOWN;
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] Stream decode failed: ", errStr);
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] HTTP body total: ", bodyTotal, " bytes");
      return false;
    }

    if (print) DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Payload size: ", decoder.bytesReceived(), " bytes");
    bool ok = decoder.finish();
    printHeap("[VISUALCROSSING] после разбора JSON");
    if (!ok) {
      if (decoder.failed() && errCode == -1) {
        String detail = decoder.errorText() ? String(decoder.errorText()) : errStr;
        bool badData = detail.indexOf("отсутствует") >= 0 ||
                       detail.indexOf("нет ") >= 0 ||
                       detail.indexOf("invalid") >= 0;
        setWeatherFetchError(&errCode, &errStr,
                             badData ? WEATHER_ERR_BAD_DATA : WEATHER_ERR_JSON_PARSE,
                             detail.c_str());
      } else if (errCode == 0) {
        setWeatherFetchError(&errCode, &errStr, WEATHER_ERR_JSON_PARSE,
                             decoder.errorText() ? decoder.errorText()
                                                 : "Visual Crossing: ошибка разбора ответа");
      }
      DEBUG(SIMBOL_ERR, "[VISUALCROSSING] Decode failed: ", errStr);
      return false;
    }
    return true;
  };

  // Запрос №1: сегодня и завтра с почасовым массивом, чтобы окно
  // «текущий час + 24 часа» могло перейти через полночь.
  DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Запрос 1/2: current + hourly today/tomorrow");
  if (!performRequest("today/tomorrow", "current,hours,days", true, true)) return false;

  // Запрос №2: семь дней. Почасовые записи сохраняются без очистки и повторного разбора.
  DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Запрос 2/2: 7-day daily forecast");
  if (!performRequest("today/next6days", "current,days", false, false)) return false;

  DEBUG(SIMBOL_INFO, "[VISUALCROSSING] Оба запроса успешно обработаны");
  printHeap("[VISUALCROSSING] завершено");
  return true;
}

// #########################################################################################
const char* IconToEmoji(const char* icon) {
  if (!icon) return "❓";
  if (strcmp(icon, "01d") == 0) return "☀️";   // ясно день
  if (strcmp(icon, "01n") == 0) return "🌙";   // ясно ночь

  if (strcmp(icon, "02d") == 0) return "🌤️";  // малооблачно день
  if (strcmp(icon, "02n") == 0) return "🌤️";  // малооблачно ночь

  if (strcmp(icon, "03d") == 0 || strcmp(icon, "03n") == 0) return "⛅"; // переменная облачность

  if (strcmp(icon, "04d") == 0 || strcmp(icon, "04n") == 0) return "☁️"; // облачно

  if (strcmp(icon, "09d") == 0 || strcmp(icon, "09n") == 0) return "🌧️"; // дождь

  if (strcmp(icon, "10d") == 0) return "🌦️"; // дождь с солнцем
  if (strcmp(icon, "10n") == 0) return "🌧️"; // дождь ночью

  if (strcmp(icon, "11d") == 0 || strcmp(icon, "11n") == 0) return "⛈️"; // гроза

  if (strcmp(icon, "13d") == 0 || strcmp(icon, "13n") == 0) return "❄️"; // снег

  if (strcmp(icon, "50d") == 0 || strcmp(icon, "50n") == 0) return "🌫️"; // туман

  return "❓"; // неизвестно
}

int iso_to_unix(const char* iso) {
  if (!iso || strlen(iso) < 10) return 0;
  struct tm tm = {0};
  int year = 1970, mon = 1, mday = 1, hour = 0, min = 0, sec = 0;
  int parsed = sscanf(iso, "%d-%d-%dT%d:%d:%d", &year, &mon, &mday, &hour, &min, &sec);
  if (parsed < 3) return 0;
  if (year < 1970 || year > 2100 || mon < 1 || mon > 12 || mday < 1 || mday > 31) return 0;
  if (hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 60) return 0;
  tm.tm_year = year - 1900;
  tm.tm_mon  = mon - 1;
  tm.tm_mday = mday;
  tm.tm_hour = hour;
  tm.tm_min  = min;
  tm.tm_sec  = sec;
  tm.tm_isdst = -1;
  time_t t = mktime(&tm);
  return t > 0 ? (int)t : 0;
}


// #########################################################################################
String ConvertUnixTime(int unix_time) {
  char output[40];
  ConvertUnixTime(unix_time, output, sizeof(output));
  return output;
}

void ConvertUnixTime(int unix_time, char* output, size_t output_size) {
  time_t tm = unix_time;
  struct tm *now_tm = gmtime(&tm);
  if (!output || output_size == 0) return;
  output[0] = '\0';
  if (!now_tm) return;
  strftime(output, output_size, "%H:%M %d/%m/%y", now_tm);
}

// 13:22:33
String ConvertTime_HMS(time_t unix_time) {
    struct tm timeinfo;
    gmtime_r(&unix_time, &timeinfo);

    char buffer[10];
    strftime(buffer, sizeof(buffer), "%H:%M:%S", &timeinfo);

    return String(buffer);
}
// 13:22
String ConvertTime_HM(time_t unix_time) {
    struct tm timeinfo;
    gmtime_r(&unix_time, &timeinfo);

    char buffer[6];
    strftime(buffer, sizeof(buffer), "%H:%M", &timeinfo);

    return String(buffer);
}

// 21 АПРЕЛЯ 2026
String ConvertDate_Full(time_t unix_time) {
    struct tm timeinfo;
    gmtime_r(&unix_time, &timeinfo);

    const char* months[] = {
        "ЯНВАРЯ", "ФЕВРАЛЯ", "МАРТА", "АПРЕЛЯ",
        "МАЯ", "ИЮНЯ", "ИЮЛЯ", "АВГУСТА",
        "СЕНТЯБРЯ", "ОКТЯБРЯ", "НОЯБРЯ", "ДЕКАБРЯ"
    };

    char buffer[40];
    snprintf(buffer, sizeof(buffer), "%d %s %d",
             timeinfo.tm_mday,
             months[timeinfo.tm_mon],
             timeinfo.tm_year + 1900);

    return String(buffer);
}

// ВТОРНИК
String ConvertWeekDay(time_t unix_time) {
    struct tm timeinfo;
    gmtime_r(&unix_time, &timeinfo);

    const char* days[] = {
        "ВОСКРЕСЕНЬЕ", "ПОНЕДЕЛЬНИК", "ВТОРНИК",
        "СРЕДА", "ЧЕТВЕРГ", "ПЯТНИЦА", "СУББОТА"
    };

    return String(days[timeinfo.tm_wday]);
}

float mm_to_inches(float value_mm){
  return 0.0393701 * value_mm;
}

float hPa_to_inHg(float value_hPa){
  return 0.02953 * value_hPa;
}

int JulianDate(int d, int m, int y) {
  int mm, yy, k1, k2, k3, j;
  yy = y - (int)((12 - m) / 10);
  mm = m + 9;
  if (mm >= 12) mm = mm - 12;
  k1 = (int)(365.25 * (yy + 4712));
  k2 = (int)(30.6001 * mm + 0.5);
  k3 = (int)((int)((yy / 100) + 49) * 0.75) - 38;
  j = k1 + k2 + d + 59 + 1;
  if (j > 2299160) j = j - k3;
  return j;
}

float SumOfPrecip(float DataArray[], int readings) {
  float sum = 0;
  for (int i = 0; i < readings; i++) {
    sum += DataArray[i];
  }
  return sum;
}

String TitleCase(const String& text){
  if (text.length() > 0) {
    String temp_text = text.substring(0,1);
    temp_text.toUpperCase();
    return temp_text + text.substring(1);
  }
  else return text;
}

double NormalizedMoonPhase(int d, int m, int y) {
  int j = JulianDate(d, m, y);
  double Phase = (j + 4.867) / 29.53059;
  return (Phase - (int) Phase);
}