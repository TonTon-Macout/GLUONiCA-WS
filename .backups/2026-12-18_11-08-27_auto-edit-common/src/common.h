#include <Arduino.h>
#include <HTTPClient.h>
#include <ctype.h>
#include <time.h>

#include "GSONCompat.h"
extern const int max_readings;
extern const int max_dayly_readings;

// Структуры 
typedef struct { // For current Day and Day 1, 2, 3, etc
  String Time;
  float  High;
  float  Low;
} HL_record_type;

HL_record_type  HLReadings[max_dayly_readings];

typedef struct {
  int      Dt;
  String   Period;
  String   Icon;
  String   Trend;
  String   Main0;
  String   Forecast0;
  String   Forecast1;
  String   Forecast2;
  String   Description;
  String   Time;
  String   Country;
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

// Прототипы
String ConvertUnixTime(int unix_time);
float mm_to_inches(float value_mm);
float hPa_to_inHg(float value_hPa);
int JulianDate(int d, int m, int y);
float SumOfPrecip(float DataArray[], int readings);
String TitleCase(String text);
double NormalizedMoonPhase(int d, int m, int y);

bool ReceiveOpenMeteoWeather(WiFiClient& client, bool print);
bool DecodeOpenMeteoWeather(const char* payload, size_t length, bool print);

bool ReceiveMetNoWeather(WiFiClient& client, bool print);
bool DecodeMetNoWeather(const char* payload, size_t length, bool print);
String MetNoSymbolToIcon(const String& symbol_code);

bool Receive7TimerWeather(WiFiClient& client, bool print);
bool Decode7TimerWeather(const char* payload, size_t length, bool print);
String SevenTimerWeatherToIcon(const char* weather);

String WMO_to_Icon(int code, bool is_day = true);
int iso_to_unix(const char* iso);

// Один общий буфер под ответ погоды. 48 КБ резервируются в куче один раз
// при старте (пока она не фрагментирована), поэтому большой непрерывный
// блок не ищется во время HTTPS-запроса.
static const size_t WEATHER_PAYLOAD_CAPACITY = 48 * 1024;
static char* weather_payload = nullptr;

static bool reserveWeatherPayload() {
  if (weather_payload) return true;
  weather_payload = (char*)malloc(WEATHER_PAYLOAD_CAPACITY);
  return weather_payload != nullptr;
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

// Читает тело HTTP-ответа в готовый буфер, не создавая String.
// HTTPClient::writeToStream сам разбирает Content-Length и chunked.
static bool receiveHttpPayload(HTTPClient& http, char* buf, size_t cap, size_t& outLen) {
    WeatherPayloadStream sink(buf, cap - 1);  // оставляем место под '\0'
    int total = http.writeToStream(&sink);
    outLen = sink.length();
    if (total < 0 || sink.overflow() || outLen == 0) return false;
    buf[outLen] = 0;
    return true;
}


//Open-Meteo.com #################################################################################
bool ReceiveOpenMeteoWeather(WiFiClient& client, bool print) {
  printHeap("[OPEN-METEO] запрос");
  if (print) DEBUG(SIMBOL_WAR, "[OPEN-METEO][Receive] FreeHeap before request: ", ESP.getFreeHeap(), " bytes");

  client.stop();
  HTTPClient http;

  // Нужны все используемые на экране параметры: текущая погода,
  // 24 часа почасового прогноза и 7 дней суточного прогноза.
  // forecast_hours ограничивает только hourly и не сокращает daily.
  char uri[768];
  snprintf(uri, sizeof(uri),
           "/v1/forecast?latitude=%.5f&longitude=%.5f"
           "&current=temperature_2m,apparent_temperature,dew_point_2m,relative_humidity_2m,"
           "surface_pressure,cloud_cover,visibility,wind_speed_10m,wind_direction_10m,"
           "precipitation,rain,snowfall,weather_code,uv_index,is_day"
           "&hourly=temperature_2m,apparent_temperature,dew_point_2m,relative_humidity_2m,"
           "pressure_msl,cloud_cover,visibility,wind_speed_10m,wind_direction_10m,"
           "precipitation,rain,snowfall,weather_code,precipitation_probability"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
           "precipitation_sum,rain_sum,snowfall_sum,"
           "precipitation_probability_max,uv_index_max,sunrise,sunset"
           "&timezone=auto&forecast_days=7&forecast_hours=24",
           settings.latitude, settings.longitude);

  if (!http.begin(client, "api.open-meteo.com", 80, uri, true)) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP begin failed");
    return false;
  }

  http.setConnectTimeout(10000);
  http.setTimeout(20000);
  const int httpCode = http.GET();

  if (httpCode != HTTP_CODE_OK) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP error: ", http.errorToString(httpCode), " (code " + String(httpCode) + ")");
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] HTTP error: ", http.errorToString(httpCode));
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] WiFi status: ", WiFi.status());
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] RSSI: ", WiFi.RSSI());
    http.end();
    client.stop();
    return false;
  }

  // Тело читаем сразу в общий буфер, выделенный при старте: без String и
  // без дополнительной копии, которую раньше делал GSON.
  size_t payloadSize = 0;
  if (!weather_payload || !receiveHttpPayload(http, weather_payload, WEATHER_PAYLOAD_CAPACITY, payloadSize)) {
    DEBUG(SIMBOL_ERR, "[OPEN-METEO] Payload read failed or buffer overflow");
    http.end();
    client.stop();
    return false;
  }

  // Закрываем HTTPS до разбора, освобождая память TLS для GSON.
  http.end();
  client.stop();
  printHeap("[OPEN-METEO] ответ получен");

  if (print) {
    DEBUG(SIMBOL_INFO, "[OPEN-METEO] Payload size: ", payloadSize, " bytes");
    DEBUG(SIMBOL_WAR, "[OPEN-METEO][Receive] FreeHeap after HTTP: ", ESP.getFreeHeap(), " bytes");
  }

  return DecodeOpenMeteoWeather(weather_payload, payloadSize, print);
}

bool DecodeOpenMeteoWeather(const char* payload, size_t length, bool print) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from Open-Meteo ======");

  JsonDocument doc;
  doc.reserve(length / 24 + 64);

  DeserializationError error = deserializeJson(doc, payload, length);

  if (error) {
    DEBUG(SIMBOL_ERR, "deserializeJson() failed: ", error.c_str());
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

  WxConditions[0].Timezone    = doc["utc_offset_seconds"] | 0;
  
  String time_str = current["time"].as<String>();
  WxConditions[0].Dt = iso_to_unix(time_str.c_str());
  
  WxConditions[0].lat         = doc["latitude"]  | 0.0f;
  WxConditions[0].lon         = doc["longitude"] | 0.0f;

  WxConditions[0].Temperature   = current["temperature_2m"]       | 0.0f;
  WxConditions[0].FeelsLike     = current["apparent_temperature"] | 0.0f;
  WxConditions[0].DewPoint      = current["dew_point_2m"]          | 0.0f;
  WxConditions[0].Humidity      = current["relative_humidity_2m"] | 0;
  WxConditions[0].Pressure      = current["surface_pressure"]     | 0.0f;
  WxConditions[0].Cloudcover    = current["cloud_cover"]          | 0;
  WxConditions[0].Visibility    = current["visibility"]           | 0;
  WxConditions[0].Windspeed     = current["wind_speed_10m"]       | 0.0f;
  WxConditions[0].Winddir       = current["wind_direction_10m"]   | 0.0f;
  WxConditions[0].Rainfall      = current["rain"] | current["precipitation"] | 0.0f;
  WxConditions[0].Precipitation = current["precipitation"] | 0.0f;
  WxConditions[0].Snowfall      = current["snowfall"] | 0.0f;
  WxConditions[0].UVI           = current["uv_index"] | 0.0f;

  WxConditions[0].IsDay         = current["is_day"] | 1;

  int wmo_code                  = current["weather_code"] | 0;
  bool is_day                   = current["is_day"] | 1;
  WxConditions[0].Icon        = WMO_to_Icon(wmo_code, is_day);
  WxConditions[0].Description = "";  // 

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
    if(settings.extra_debug)  DEBUG("Unix: " + String(WxConditions[0].Dt));
    if(settings.extra_debug) DEBUG("Timezone: " + String(WxConditions[0].Timezone));
    String dateStr = ConvertUnixTime(WxConditions[0].Dt);
    DEBUG("Date: " + dateStr);

    if(settings.extra_debug) DEBUG("---");
    DEBUG("Temp: " + String(WxConditions[0].Temperature));
    if(settings.extra_debug) DEBUG("Icon: " + WxConditions[0].Icon);
    if(settings.extra_debug) DEBUG("Pres(Pa): " + String(WxConditions[0].Pressure));
    if(settings.extra_debug) DEBUG("Humi: " + String(WxConditions[0].Humidity));
    DEBUG("Rain: " + String(WxConditions[0].Rainfall));
    DEBUG("Snow: " + String(WxConditions[0].Snowfall));
  }





  // HOURLY data
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY ==============");

  JsonArray h_time = doc["hourly"]["time"];
  int h_count = min((int)h_time.size(), max_readings);

  for (int r = 0; r < h_count; r++) {
    if (print) DEBUG("Hour " + String(r) + " --------------");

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
    WxForecast[r].Snowfall    = doc["hourly"]["snowfall"][r]             | 0.0f;
    WxForecast[r].PoP         = (doc["hourly"]["precipitation_probability"][r] | 0) / 100.0f;
    WxForecast[r].Precipitation = doc["hourly"]["precipitation"][r] | 0.0f;

    int code = doc["hourly"]["weather_code"][r] | 0;
    WxForecast[r].Icon = WMO_to_Icon(code);

    if (print) {
      if(settings.extra_debug) DEBUG("Unix: " + String(WxForecast[r].Dt));
      String dateStr = ConvertUnixTime(WxForecast[r].Dt);
      DEBUG("Dt: " + dateStr);
      DEBUG("Temp: " + String(WxForecast[r].Temperature));
      if(settings.extra_debug) DEBUG("Icon: " + WxForecast[r].Icon);
      DEBUG("Precip: " + String(WxForecast[r].Precipitation));
    }
  }

  // Обнуляем остаток массива, если данных меньше max_readings
  for (int r = h_count; r < max_readings; r++) {
    WxForecast[r].Dt = 0;
  }








  // DAILY data
  if (print) DEBUG(SIMBOL_WAR, "=== DAILY ==============");

  JsonArray d_time = doc["daily"]["time"];
  int d_count = min((int)d_time.size(), max_dayly_readings);

  for (int r = 0; r < d_count; r++) {
    if (print) DEBUG("\nData for DAY - " + String(r) + " --------------");

    Daily[r].Dt          = iso_to_unix(d_time[r].as<String>().c_str());
    Daily[r].High        = doc["daily"]["temperature_2m_max"][r] | 0.0f;
    Daily[r].Low         = doc["daily"]["temperature_2m_min"][r] | 0.0f;
    Daily[r].Rainfall    = doc["daily"]["rain_sum"][r]           | 0.0f;
    Daily[r].Snowfall    = doc["daily"]["snowfall_sum"][r]       | 0.0f;
    Daily[r].PoP         = (doc["daily"]["precipitation_probability_max"][r] | 0) / 100.0f;
    Daily[r].UVI         = doc["daily"]["uv_index_max"][r]       | 0.0f;
    Daily[r].Humidity    = 0;  // нет в daily
    Daily[r].Description = "";
    Daily[r].Precipitation = doc["daily"]["precipitation_sum"][r] | 0.0f;

    int code = doc["daily"]["weather_code"][r] | 0;
    Daily[r].Icon = WMO_to_Icon(code);

    if (print) {
      if(settings.extra_debug)DEBUG("Unix: " + String(Daily[r].Dt));
      String dateStr = ConvertUnixTime(Daily[r].Dt);
      DEBUG("Date: " + dateStr);
      DEBUG("High Temp  : " + String(Daily[r].High));
      DEBUG("Low  Temp  : " + String(Daily[r].Low));
      if(settings.extra_debug)DEBUG("Icon: " + Daily[r].Icon);
      if(settings.extra_debug)DEBUG("Rain: " + String(Daily[r].Rainfall));
      if(settings.extra_debug)DEBUG("Snow: " + String(Daily[r].Snowfall));
      DEBUG("Precipitation: " + String(Daily[r].Precipitation));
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

  WxConditions[0].Trend = "=";
  if (pressure_trend > 0)  WxConditions[0].Trend = "+";
  if (pressure_trend < 0)  WxConditions[0].Trend = "-";
  if (pressure_trend == 0) WxConditions[0].Trend = "0";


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
  WxConditions[0].Windspeed   = current["wind_speed_10m"]       | 0.0f;
  WxConditions[0].Winddir     = current["wind_direction_10m"]   | 0.0f;
  WxConditions[0].Rainfall    = current["rain"] | current["precipitation"] | 0.0f;
  WxConditions[0].Snowfall    = current["snowfall"] | 0.0f;
  WxConditions[0].UVI         = current["uv_index"] | 0.0f;

  int wmo_code = current["weather_code"] | 0;
  bool is_day  = current["is_day"] | 1;
  WxConditions[0].Icon        = WMO_to_Icon(wmo_code, is_day);
  WxConditions[0].Description = "";  // нет прямого аналога description, оставляем пустым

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
    DEBUG("Temp: " + String(WxConditions[0].Temperature));
    DEBUG("Icon: " + WxConditions[0].Icon);
    DEBUG("Pres (Pa): " + String(WxConditions[0].Pressure));
    DEBUG("Humi: " + String(WxConditions[0].Humidity));
    DEBUG("Rain: " + String(WxConditions[0].Rainfall));
  }

  // HOURLY data
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY data ===");

  JsonArray h_time = doc["hourly"]["time"];
  int h_count = min((int)h_time.size(), max_readings);

  for (int r = 0; r < h_count; r++) {
    if (print) DEBUG("Hour " + String(r) + " --------------");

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
    WxForecast[r].Snowfall    = doc["hourly"]["snowfall"][r]             | 0.0f;
    WxForecast[r].PoP         = (doc["hourly"]["precipitation_probability"][r] | 0) / 100.0f;

    int code = doc["hourly"]["weather_code"][r] | 0;
    WxForecast[r].Icon = WMO_to_Icon(code);

    if (print) {
      DEBUG("Unix: " + String(WxForecast[r].Dt));
      String dateStr = ConvertUnixTime(WxForecast[r].Dt);
      DEBUG("Dt: " + dateStr);
      DEBUG("Temp: " + String(WxForecast[r].Temperature));
      DEBUG("Icon: " + WxForecast[r].Icon);
      DEBUG("Rain: " + String(WxForecast[r].Rainfall));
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
    if (print) DEBUG("\nData for DAY - " + String(r) + " --------------");

    Daily[r].Dt          = iso_to_unix(d_time[r].as<String>().c_str());
    Daily[r].High        = doc["daily"]["temperature_2m_max"][r] | 0.0f;
    Daily[r].Low         = doc["daily"]["temperature_2m_min"][r] | 0.0f;
    Daily[r].Rainfall    = doc["daily"]["rain_sum"][r]           | 0.0f;
    Daily[r].Snowfall    = doc["daily"]["snowfall_sum"][r]       | 0.0f;
    Daily[r].PoP         = (doc["daily"]["precipitation_probability_max"][r] | 0) / 100.0f;
    Daily[r].UVI         = doc["daily"]["uv_index_max"][r]       | 0.0f;
    Daily[r].Humidity    = 0;  // нет в daily
    Daily[r].Description = "";

    int code = doc["daily"]["weather_code"][r] | 0;
    Daily[r].Icon = WMO_to_Icon(code);

    if (print) {
      DEBUG("Unix: " + String(Daily[r].Dt));
      String dateStr = ConvertUnixTime(Daily[r].Dt);
      DEBUG("Date: " + dateStr);
      DEBUG("High   : " + String(Daily[r].High));
      DEBUG("Low    : " + String(Daily[r].Low));
      DEBUG("Icon   : " + Daily[r].Icon);
      DEBUG("Rain   : " + String(Daily[r].Rainfall));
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

  WxConditions[0].Trend = "=";
  if (pressure_trend > 0)  WxConditions[0].Trend = "+";
  if (pressure_trend < 0)  WxConditions[0].Trend = "-";
  if (pressure_trend == 0) WxConditions[0].Trend = "0";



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
String WMO_to_Icon(int code, bool is_day) {
  String suffix = is_day ? "d" : "n";
  if (code == 0)                  return "01" + suffix;
  if (code == 1 || code == 2)     return "02" + suffix;
  if (code == 3)                  return "03" + suffix;
  if (code >= 45 && code <= 48)   return "50" + suffix;
  if (code >= 51 && code <= 67)   return "09" + suffix;
  if (code >= 71 && code <= 77)   return "13" + suffix;
  if (code >= 80 && code <= 82)   return "10" + suffix;
  if (code >= 95 && code <= 99)   return "11" + suffix;
  return "04" + suffix;  // overcast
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
        ctx = isObjectCtx(_pendingContainer) ? _pendingContainer : CTX_SKIP;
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
        ctx = isArrayCtx(_pendingContainer) ? _pendingContainer : CTX_SKIP;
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
      DEBUG("=== DAY " + String(idx) + " ===");
      String dateStr = ConvertUnixTime(Daily[idx].Dt);
      DEBUG("Date: " + dateStr);
      DEBUG("High: " + String(Daily[idx].High));
      DEBUG("Low : " + String(Daily[idx].Low));
      DEBUG("Rain: " + String(Daily[idx].Rainfall));
      DEBUG("Snow: " + String(Daily[idx].Snowfall));
      DEBUG("Total Precip: " + String(Daily[idx].Precipitation));
      DEBUG("Icon: " + Daily[idx].Icon);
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
      Daily[_d_count].Icon = _dayIcon;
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
          WxConditions[0].Icon = icon;
        } else {
          WxConditions[0].Rainfall = 0;
          WxConditions[0].Snowfall = 0;
          WxConditions[0].Precipitation = 0;
          WxConditions[0].Icon = "04d";
        }

        if (_print) {
          DEBUG("Temp: " + String(WxConditions[0].Temperature));
          DEBUG("Icon: " + WxConditions[0].Icon);
          DEBUG("Rain (1h): " + String(WxConditions[0].Rainfall));
          DEBUG("Snow (1h): " + String(WxConditions[0].Snowfall));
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
        WxForecast[_h_count].Icon = icon;
        _h_count++;
      }

      // ==================== DAILY ====================
      if (_d_count < max_dayly_readings) {
        if (_print && !_dailyHeaderPrinted) {
          DEBUG(SIMBOL_WAR, "=== DAILY ===");
          _dailyHeaderPrinted = true;
        }

        char day[11];
        size_t n = 0;
        while (n < 10 && point.time[n]) {
          day[n] = point.time[n];
          n++;
        }
        day[n] = '\0';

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
          if (hasNext6) {
            precip = point.precip6;
            symbol = point.symbol6;
          } else if (hasNext1) {
            precip = point.precip1;
            symbol = point.symbol1;
          }

          if (strstr(symbol, "snow")) {
            _daySnow += precip;
          } else {
            _dayRain += precip;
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

bool ReceiveMetNoWeather(WiFiClient& client, bool print) {
  printHeap("[MET.NO] запрос");
  client.stop();
  if(print) DEBUG(SIMBOL_WAR, "[MET.NO][Receive] FreeHeap: ", ESP.getFreeHeap(), " bytes");
  HTTPClient http;

  char url[192];
  snprintf(url, sizeof(url),
           "https://api.met.no/weatherapi/locationforecast/2.0/compact?lat=%.4f&lon=%.4f",
           settings.latitude, settings.longitude);

  if (!http.begin(url)) {   
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP begin failed");
    return false;
  }

  static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
  http.setUserAgent(userAgent);
  http.addHeader("Accept", "application/json");
  // Ответ MET.NO весит около 40 КБ, поэтому даём TLS/HTTP больше времени.
  http.setConnectTimeout(10000);
  http.setTimeout(20000);

  if(print) DEBUG(SIMBOL_INFO, "[MET.NO] Url: ", url);
  if(print) DEBUG(SIMBOL_INFO, "[MET.NO] User-Agent: ", userAgent);

  int httpCode = http.GET();

  if (httpCode == HTTP_CODE_OK) {
    size_t payloadSize = 0;
    if (!weather_payload || !receiveHttpPayload(http, weather_payload, WEATHER_PAYLOAD_CAPACITY, payloadSize)) {
      DEBUG(SIMBOL_ERR, "[MET.NO] Payload read failed or buffer overflow");
      http.end();
      client.stop();
      return false;
    }
    // Закрываем TLS-соединение до разбора JSON, чтобы освободить память под парсер GSON.
    http.end();
    client.stop();
    printHeap("[MET.NO] ответ получен");

    if (print) DEBUG(SIMBOL_INFO, "[MET.NO] SUCCESS! Payload size: ", payloadSize, " bytes");
    return DecodeMetNoWeather(weather_payload, payloadSize, print);
  } 
  else {
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP error code: ", httpCode, "");
    DEBUG(SIMBOL_ERR, "[MET.NO] HTTP error: ", http.errorToString(httpCode));
    DEBUG(SIMBOL_ERR, "[MET.NO] WiFi status: ", WiFi.status());
    DEBUG(SIMBOL_ERR, "[MET.NO] RSSI: ", WiFi.RSSI());
    http.end();
    client.stop();
    return false;
  }
}

bool DecodeMetNoWeather(const char* payload, size_t length, bool print) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from MET.NO =====");

  // GSON разбирает исходную строку без отдельного DOM-копирования.
  // Для MET.NO используется GSON_NO_LIMITS (объявлен в GSONCompat.h).
  JsonDocument doc;
  doc.reserve(length / 24 + 64);
  DeserializationError error = deserializeJson(doc, payload, length);

  if (error) {
    DEBUG(SIMBOL_ERR, "deserializeJson failed: ", error.c_str());
    DEBUG(SIMBOL_WAR, "Payload size: ", length, " bytes");
    char head[81];
    size_t headLen = length < 80 ? length : 80;
    memcpy(head, payload, headLen);
    head[headLen] = 0;
    DEBUG(SIMBOL_WAR, "Payload head: ", head);
    if (length > 80) {
      char tail[81];
      size_t tailLen = length < 80 ? length : 80;
      memcpy(tail, payload + length - tailLen, tailLen);
      tail[tailLen] = 0;
      DEBUG(SIMBOL_WAR, "Payload tail: ", tail);
    }
    return false;
  }

  JsonObject properties = doc["properties"];
  JsonArray timeseries  = properties["timeseries"];

  if (timeseries.size() == 0) {
    DEBUG(SIMBOL_ERR, "[MET.NO] No timeseries data");
    return false;
  }

  // координаты и высота
  float lat = doc["geometry"]["coordinates"][1] | settings.latitude;
  float lon = doc["geometry"]["coordinates"][0] | settings.longitude;
  float h   = doc["geometry"]["coordinates"][2] | 0.0f;

  const float g = 9.81f;
  const float R = 287.0f;

  // ==================== CURRENT ====================
  if (print) DEBUG(SIMBOL_WAR, "=== CURRENT ===");

  JsonObject now = timeseries[0]["data"]["instant"]["details"];

  float tC = now["air_temperature"] | 0.0f;
  float tK = tC + 273.15f;
  float p0 = now["air_pressure_at_sea_level"] | 0.0f;
  float p  = p0 * expf(-(g * h) / (R * tK));

  WxConditions[0].Dt          = iso_to_unix(timeseries[0]["time"].as<String>().c_str()) + settings.timeZone * 3600;
  WxConditions[0].Timezone    = settings.timeZone * 3600;
  WxConditions[0].lat         = lat;
  WxConditions[0].lon         = lon;

  WxConditions[0].Temperature = tC;
  WxConditions[0].FeelsLike   = tC;
  WxConditions[0].DewPoint    = now["dew_point_temperature"] | 0.0f;
  WxConditions[0].Humidity    = now["relative_humidity"] | 0;
  WxConditions[0].Pressure    = p;

  WxConditions[0].Cloudcover  = now["cloud_area_fraction"] | 0;
  WxConditions[0].Windspeed   = now["wind_speed"] | 0.0f;
  WxConditions[0].Winddir     = now["wind_from_direction"] | 0.0f;
  WxConditions[0].Visibility  = 0; // нет
  WxConditions[0].UVI         = 0.0f; // нет

  // осадки + тип
  JsonObject next1h = timeseries[0]["data"]["next_1_hours"];

  if (!next1h.isNull()) {
    float precip = next1h["details"]["precipitation_amount"] | 0.0f;
    String symbol = next1h["summary"]["symbol_code"] | String("");

    WxConditions[0].Precipitation = precip;

    if (strstr(symbol.c_str(), "snow")) {
      WxConditions[0].Snowfall = precip;
      WxConditions[0].Rainfall = 0.0f;
    } else if (strstr(symbol.c_str(), "sleet")) {
      WxConditions[0].Snowfall = precip * 0.5f;
      WxConditions[0].Rainfall = precip * 0.5f;
    } else {
      WxConditions[0].Rainfall = precip;
      WxConditions[0].Snowfall = 0.0f;
    }

    WxConditions[0].Icon = MetNoSymbolToIcon(symbol);
  } else {
    WxConditions[0].Rainfall = 0;
    WxConditions[0].Snowfall = 0;
    WxConditions[0].Precipitation = 0;
    WxConditions[0].Icon = "04d";
  }

  //WxConditions[0].IsDay = true;
  if (print) {
    DEBUG("Temp: " + String(WxConditions[0].Temperature));
    DEBUG("Icon: " + WxConditions[0].Icon);
    DEBUG("Rain (1h): " + String(WxConditions[0].Rainfall));
    DEBUG("Snow (1h): " + String(WxConditions[0].Snowfall));
  }
  // ==================== HOURLY ====================
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY ===");

  int h_count = 0;

  for (size_t i = 0; i < timeseries.size() && h_count < max_readings; i++) {

    if (!timeseries[i]["data"].containsKey("next_1_hours")) continue;

    JsonObject details = timeseries[i]["data"]["instant"]["details"];
    JsonObject next1h  = timeseries[i]["data"]["next_1_hours"];

    float tC = details["air_temperature"] | 0.0f;
    float tK = tC + 273.15f;
    float p0 = details["air_pressure_at_sea_level"] | 0.0f;
    float p  = p0 * expf(-(g * h) / (R * tK));

    WxForecast[h_count].Dt          = iso_to_unix(timeseries[i]["time"].as<String>().c_str());
    WxForecast[h_count].Temperature = tC;
    WxForecast[h_count].FeelsLike   = tC;
    WxForecast[h_count].Humidity    = details["relative_humidity"] | 0;
    WxForecast[h_count].Pressure    = p;
    WxForecast[h_count].Cloudcover  = details["cloud_area_fraction"] | 0;
    WxForecast[h_count].Windspeed   = details["wind_speed"] | 0.0f;
    WxForecast[h_count].Winddir     = details["wind_from_direction"] | 0.0f;

    float precip = next1h["details"]["precipitation_amount"] | 0.0f;
    String symbol = next1h["summary"]["symbol_code"] | String("");

    WxForecast[h_count].Precipitation = precip;

    if (strstr(symbol.c_str(), "snow")) {
      WxForecast[h_count].Snowfall = precip;
      WxForecast[h_count].Rainfall = 0.0f;
    } else if (strstr(symbol.c_str(), "sleet")) {
      WxForecast[h_count].Snowfall = precip * 0.5f;
      WxForecast[h_count].Rainfall = precip * 0.5f;
    } else {
      WxForecast[h_count].Rainfall = precip;
      WxForecast[h_count].Snowfall = 0.0f;
    }

    WxForecast[h_count].Icon = MetNoSymbolToIcon(symbol);

    h_count++;
  }

  for (int i = h_count; i < max_readings; i++) WxForecast[i].Dt = 0;

  // ==================== DAILY ====================
  if (print) DEBUG(SIMBOL_WAR, "=== DAILY ===");

int d_count = 0;

float day_high = -100;
float day_low  = 100;
float day_rain = 0;
float day_snow = 0;

String prev_day = "";
String day_icon = "04d";

for (size_t i = 0; i < timeseries.size() && d_count < max_dayly_readings; i++) {

  String time_str = timeseries[i]["time"].as<String>();
  String day = time_str.substring(0, 10);

  if (day != prev_day && prev_day != "") {
    Daily[d_count].Dt = iso_to_unix((prev_day + "T12:00:00").c_str());
    Daily[d_count].High = day_high;
    Daily[d_count].Low  = day_low;

    Daily[d_count].Rainfall = day_rain;
    Daily[d_count].Snowfall = day_snow;
    Daily[d_count].Precipitation = day_rain + day_snow;

    Daily[d_count].Icon = day_icon;

    if (print) {
      DEBUG("=== DAY " + String(d_count) + " ===");
    
      String dateStr = ConvertUnixTime(Daily[d_count].Dt);
      DEBUG("Date: " + dateStr);
    
      DEBUG("High: " + String(Daily[d_count].High));
      DEBUG("Low : " + String(Daily[d_count].Low));
    
      DEBUG("Rain: " + String(Daily[d_count].Rainfall));
      DEBUG("Snow: " + String(Daily[d_count].Snowfall));
      DEBUG("Total Precip: " + String(Daily[d_count].Precipitation));
    
      DEBUG("Icon: " + Daily[d_count].Icon);
    
      DEBUG("--------------------------");
    }

    d_count++;

    // reset
    day_high = -100;
    day_low  = 100;
    day_rain = 0;
    day_snow = 0;
    day_icon = "04d";
  }

  prev_day = day;

  float t = timeseries[i]["data"]["instant"]["details"]["air_temperature"] | 0.0f;

  if (t > day_high) day_high = t;
  if (t < day_low)  day_low  = t;

  float precip = 0;
  String symbol = "";

  if (timeseries[i]["data"].containsKey("next_6_hours")) {
    precip = timeseries[i]["data"]["next_6_hours"]["details"]["precipitation_amount"] | 0.0f;
    symbol = timeseries[i]["data"]["next_6_hours"]["summary"]["symbol_code"].as<String>();
  } 
  else if (timeseries[i]["data"].containsKey("next_1_hours")) {
    precip = timeseries[i]["data"]["next_1_hours"]["details"]["precipitation_amount"] | 0.0f;
    symbol = timeseries[i]["data"]["next_1_hours"]["summary"]["symbol_code"].as<String>();
  }

  // разделение rain/snow
  if (symbol.indexOf("snow") != -1) {
    day_snow += precip;
  } else {
    day_rain += precip;
  }

  // иконка дня (берём около полудня)
  if (time_str.indexOf("12:00") != -1 && symbol.length() > 0) {
    day_icon = MetNoSymbolToIcon(symbol);
  }
}

// последний день
if (prev_day != "" && d_count < max_dayly_readings) {
  Daily[d_count].Dt = iso_to_unix((prev_day + "T12:00:00").c_str());
  Daily[d_count].High = day_high;
  Daily[d_count].Low  = day_low;
  Daily[d_count].Rainfall = day_rain;
  Daily[d_count].Snowfall = day_snow;
  Daily[d_count].Precipitation = day_rain + day_snow;
  Daily[d_count].Icon = day_icon;

  if (print) {
    DEBUG("=== DAY " + String(d_count) + " ===");

    String dateStr = ConvertUnixTime(Daily[d_count].Dt);
    DEBUG("Date: " + dateStr);

    DEBUG("High: " + String(Daily[d_count].High));
    DEBUG("Low : " + String(Daily[d_count].Low));

    DEBUG("Rain: " + String(Daily[d_count].Rainfall));
    DEBUG("Snow: " + String(Daily[d_count].Snowfall));
    DEBUG("Total Precip: " + String(Daily[d_count].Precipitation));

    DEBUG("Icon: " + Daily[d_count].Icon);

    DEBUG("--------------------------");
 }

  d_count++;
}

for (int i = d_count; i < max_dayly_readings; i++) Daily[i].Dt = 0;

  if (print) DEBUG(SIMBOL_WAR, "[MET.NO][Decode] Done");

  return true;
}

String MetNoSymbolToIcon(const String& symbol_code) {
  // Проверяем исходную строку напрямую: копия String и три replace()
  // здесь не нужны. Маркеры day/night не мешают поиску погодного кода.
  const bool isNight = symbol_code.indexOf("_night") != -1;
  const char* code = "04";

  // Порядок проверок сохраняет прежний приоритет погодных символов.
  if (symbol_code.indexOf("thunder") != -1) code = "11";
  else if (symbol_code.indexOf("snow") != -1) code = "13";
  else if (symbol_code.indexOf("sleet") != -1) code = "13";
  else if (symbol_code.indexOf("showers") != -1) code = "09";
  else if (symbol_code.indexOf("rain") != -1) code = "10";
  else if (symbol_code.indexOf("fog") != -1) code = "50";
  else if (symbol_code.indexOf("clearsky") != -1) code = "01";
  else if (symbol_code.indexOf("fair") != -1) code = "02";
  else if (symbol_code.indexOf("partlycloudy") != -1) code = "03";

  char icon[4] = { code[0], code[1], isNight ? 'n' : 'd', '\0' };
  return String(icon);
}



//7Timer.info #####################################################################################
// Сервис отдаёт прогноз CIVIL по модели GFS: шаг 3 часа, 8 суток.
// Часть полей (давление, УФ-индекс, видимость, восход/закат, ощущаемая
// температура) в CIVIL отсутствует — заполняем их заглушками или считаем
// приближённо, чтобы не ломать экран и веб-интерфейс.

void SevenTimerClearRecord(Forecast_record_type& rec) {
  rec.Dt = 0;
  rec.Period = "";
  rec.Icon = "";
  rec.Trend = "";
  rec.Main0 = "";
  rec.Forecast0 = "";
  rec.Forecast1 = "";
  rec.Forecast2 = "";
  rec.Description = "";
  rec.Time = "";
  rec.Country = "";
  rec.lat = 0.0f;
  rec.lon = 0.0f;
  rec.Temperature = 0.0f;
  rec.FeelsLike = 0.0f;
  rec.Humidity = 0.0f;
  rec.DewPoint = 0.0f;
  rec.High = 0.0f;
  rec.Low = 0.0f;
  rec.Winddir = 0.0f;
  rec.Windspeed = 0.0f;
  rec.Rainfall = 0.0f;
  rec.Snowfall = 0.0f;
  rec.Pressure = 0.0f;
  rec.Cloudcover = 0;
  rec.Visibility = 0;
  rec.Sunrise = 0;
  rec.Sunset = 0;
  rec.Moonrise = 0;
  rec.Moonset = 0;
  rec.Timezone = 0;
  rec.UVI = 0.0f;
  rec.PoP = 0.0f;
  rec.Precipitation = 0.0f;
  rec.IsDay = false;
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

String SevenTimerWeatherToIcon(const char* weather) {
    String w = weather ? weather : "";
    String suffix = (w.indexOf("night") != -1) ? "n" : "d";
    String base = w;
    base.replace("day", "");
    base.replace("night", "");

    if (base == "clear") return "01" + suffix;
    if (base == "pcloudy") return "02" + suffix;
    if (base == "mcloudy") return "03" + suffix;
    if (base == "cloudy") return "04" + suffix;
    if (base == "humid") return "50" + suffix;
    if (base.startsWith("ts")) return "11" + suffix;
    if (base == "lightsnow" || base == "snow" || base == "rainsnow") return "13" + suffix;
    if (base == "lightrain" || base == "oshower" || base == "ishower") return "09" + suffix;
    if (base == "rain") return "10" + suffix;
    return "04" + suffix;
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
    if (rhVal.is<const char*>()) { String rhText = rhVal.as<String>(); humidity = atoi(rhText.c_str()); }
    else humidity = rhVal.as<int>();
  }
  if (humidity < 0) humidity = 0;
  if (humidity > 100) humidity = 100;
  rec.Humidity = humidity;
  rec.DewPoint = SevenTimerDewPoint(tempC, humidity);

  rec.Cloudcover = SevenTimerCloudPercent(item["cloudcover"] | 0);

  JsonObject wind = item["wind10m"].as<JsonObject>();
  rec.Windspeed = SevenTimerWindSpeed(wind["speed"] | 0);
  String windDirection = wind["direction"] | String("N");
  rec.Winddir = SevenTimerWindDir(windDirection.c_str());

  float precip = SevenTimerPrecipRate(item["prec_amount"] | 0) * 3.0f;
  String ptype = item["prec_type"] | String("none");
  if (ptype == "none") {
    precip = 0.0f;
    rec.Rainfall = 0.0f;
    rec.Snowfall = 0.0f;
  } else if (ptype == "snow") {
    rec.Rainfall = 0.0f;
    rec.Snowfall = precip;
  } else if (ptype == "frzr" || ptype == "icep") {
    rec.Rainfall = precip * 0.5f;
    rec.Snowfall = precip * 0.5f;
  } else {
    rec.Rainfall = precip;
    rec.Snowfall = 0.0f;
  }
  rec.Precipitation = precip;

  String weather = item["weather"] | String("");
  rec.Icon = SevenTimerWeatherToIcon(weather.c_str());
  rec.Description = weather;
  String w = weather;
  rec.IsDay = (w.indexOf("night") == -1);

  // В CIVIL-прогнозе 7Timer этих полей нет.
  rec.Pressure = 0.0f;   // давление отсутствует
  rec.Trend = "";        // тренд давления отсутствует
  rec.Visibility = 0;    // видимость отсутствует
  rec.UVI = 0.0f;        // УФ-индекс отсутствует
  rec.PoP = 0.0f;        // вероятность осадков отсутствует
}

bool Receive7TimerWeather(WiFiClient& client, bool print) {
    printHeap("[7TIMER] запрос");
    client.stop();
    

    HTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    char url[192];
    snprintf(url, sizeof(url),
             "https://www.7timer.info/bin/api.pl?lon=%.3f&lat=%.3f"
             "&product=civil&output=json&unit=metric&tzshift=0",
             settings.longitude, settings.latitude);

    // DNS-диагностика
    IPAddress ip;
    if (WiFi.hostByName("www.7timer.info", ip)) {
        DEBUG(SIMBOL_INFO, "[7TIMER] DNS IP: ", ip.toString());
    } else {
        DEBUG(SIMBOL_ERR, "[7TIMER] DNS resolution failed");
    }

    printHeap("[7TIMER] перед HTTP begin");

    if (!http.begin(url)) {
        DEBUG(SIMBOL_ERR, "[7TIMER] HTTP begin failed");
        return false;
    }

    DEBUG(SIMBOL_INFO, "[7TIMER] HTTP begin: OK");
    printHeap("[7TIMER] после HTTP begin");

    static const char userAgent[] = NETWORK_NAME " https://github.com/TonTon-Macout/GLUONiCA-WS";
    http.setUserAgent(userAgent);
    http.addHeader("Accept", "application/json");
    http.setConnectTimeout(10000);
    http.setTimeout(20000);

    if (print) DEBUG(SIMBOL_INFO, "[7TIMER] Url: ", String(url));

    int httpCode = http.GET();

    if (httpCode == HTTP_CODE_OK) {
        size_t payloadSize = 0;
        if (!weather_payload || !receiveHttpPayload(http, weather_payload, WEATHER_PAYLOAD_CAPACITY, payloadSize)) {
            DEBUG(SIMBOL_ERR, "[7TIMER] Payload read failed or buffer overflow");
            http.end();
            client.stop();
            return false;
        }

        printHeap("[7TIMER] ответ получен");

        if (print) DEBUG(SIMBOL_INFO, "[7TIMER] SUCCESS! Payload size: ", payloadSize, " bytes");

        // Освобождаем HTTPS/TLS до разбора JSON
        http.end();
        client.stop();

        printHeap("[7TIMER] после освобождения HTTP");

        bool ok = Decode7TimerWeather(weather_payload, payloadSize, print);

        printHeap("[7TIMER] после разбора");
        return ok;
    }

    DEBUG(SIMBOL_ERR, "[7TIMER] HTTP error code: ", String(httpCode));
    DEBUG(SIMBOL_ERR, "[7TIMER] HTTP error: ", http.errorToString(httpCode));
    DEBUG(SIMBOL_ERR, "[7TIMER] WiFi status: ", String(WiFi.status()));
    DEBUG(SIMBOL_ERR, "[7TIMER] RSSI: ", String(WiFi.RSSI()));

    http.end();
    client.stop();
    return false;
}


    bool  Decode7TimerWeather(const char* payload, size_t length, bool print) {
    if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from 7Timer =====");

    JsonDocument doc;
    doc.reserve(length / 24 + 64);

    // Убираем пробелы и переводы строк по краям JSON
    size_t start = 0;
    while (start < length && isspace((unsigned char)payload[start])) start++;

    while (length > start && isspace((unsigned char)payload[length - 1])) length--;

    if (start >= length) {
        DEBUG(SIMBOL_ERR, "[7TIMER] Empty JSON payload");
        return false;
    }

    DeserializationError error = deserializeJson(doc, payload + start, length - start);

    if (error) {
        DEBUG(SIMBOL_ERR, "deserializeJson() failed: ", error.c_str());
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
        return false;
    }

    String initStr = doc["init"] | String("");
    int initYear = 0, initMonth = 0, initDay = 0, initHour = 0;
    if (initStr.length() >= 10) {
        sscanf(initStr.c_str(), "%4d%2d%2d%2d", &initYear, &initMonth, &initDay, &initHour);
    }
    char initIso[32];
    snprintf(initIso, sizeof(initIso), "%04d-%02d-%02dT%02d:00:00", initYear, initMonth, initDay, initHour);
    int initUnix = iso_to_unix(initIso);
    if (initUnix <= 0) {
        DEBUG(SIMBOL_ERR, "[7TIMER] Invalid init: ", initStr);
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
            String w = WxConditions[0].Description;
            if (w.indexOf("night") != -1)
                WxConditions[0].IsDay = false;
            else if (w.indexOf("day") != -1)
                WxConditions[0].IsDay = true;
            else
                WxConditions[0].IsDay = (WxConditions[0].Dt >= sunrise && WxConditions[0].Dt < sunset);
        }
    }

    if (print) {
        DEBUG("Init: " + initStr);
        DEBUG("Temp: " + String(WxConditions[0].Temperature));
        DEBUG("Hum: " + String(WxConditions[0].Humidity));
        DEBUG("Wind: " + String(WxConditions[0].Windspeed) + " м/с, " + String(WxConditions[0].Winddir) + "°");
        DEBUG("Icon: " + WxConditions[0].Icon);
        DEBUG("Rain (3h): " + String(WxConditions[0].Rainfall));
        DEBUG("Snow (3h): " + String(WxConditions[0].Snowfall));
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
    String currentDay = "";
    float dayHigh = -1000.0f;
    float dayLow = 1000.0f;
    float dayRain = 0.0f;
    float daySnow = 0.0f;
    String dayIcon = "04d";
    String dayDesc = "";
    int bestHourDiff = 999;
    Forecast_record_type point;

    for (size_t i = 0; i < series.size(); i++) {
        JsonObject item = series[i];
        SevenTimerParsePoint(item, initUnix, tzOffset, point);

        time_t tt = point.Dt;
        struct tm* tmv = gmtime(&tt);
        if (!tmv) continue;
        char dayBuf[16];
        strftime(dayBuf, sizeof(dayBuf), "%Y-%m-%d", tmv);
        String day(dayBuf);

        if (currentDay.length() && day != currentDay) {
            if (d_count < max_dayly_readings) {
                SevenTimerClearRecord(Daily[d_count]);
                Daily[d_count].Dt = iso_to_unix((currentDay + "T12:00:00").c_str());
                Daily[d_count].Timezone = tzOffset;
                Daily[d_count].lat = settings.latitude;
                Daily[d_count].lon = settings.longitude;
                Daily[d_count].High = dayHigh;
                Daily[d_count].Low = dayLow;
                Daily[d_count].Rainfall = dayRain;
                Daily[d_count].Snowfall = daySnow;
                Daily[d_count].Precipitation = dayRain + daySnow;
                Daily[d_count].Icon = dayIcon;
                Daily[d_count].Description = dayDesc;
                if (print) {
                    DEBUG("Day " + String(d_count) + ": " + currentDay);
                    DEBUG("  High: " + String(dayHigh) + " Low: " + String(dayLow) + " Precip: " + String(dayRain + daySnow));
                    DEBUG("  Icon: " + dayIcon);
                }
                d_count++;
            }
            currentDay = day;
            dayHigh = -1000.0f;
            dayLow = 1000.0f;
            dayRain = 0.0f;
            daySnow = 0.0f;
            dayIcon = "04d";
            dayDesc = "";
            bestHourDiff = 999;
        } else if (!currentDay.length()) {
            currentDay = day;
        }

        if (point.Temperature > dayHigh) dayHigh = point.Temperature;
        if (point.Temperature < dayLow) dayLow = point.Temperature;
        dayRain += point.Rainfall;
        daySnow += point.Snowfall;

        int diff = abs(tmv->tm_hour - 12);
        if (diff < bestHourDiff && point.Icon.length() > 0) {
            bestHourDiff = diff;
            dayIcon = point.Icon;
            dayDesc = point.Description;
        }
    }

    if (currentDay.length() && d_count < max_dayly_readings) {
        SevenTimerClearRecord(Daily[d_count]);
        Daily[d_count].Dt = iso_to_unix((currentDay + "T12:00:00").c_str());
        Daily[d_count].Timezone = tzOffset;
        Daily[d_count].lat = settings.latitude;
        Daily[d_count].lon = settings.longitude;
        Daily[d_count].High = dayHigh;
        Daily[d_count].Low = dayLow;
        Daily[d_count].Rainfall = dayRain;
        Daily[d_count].Snowfall = daySnow;
        Daily[d_count].Precipitation = dayRain + daySnow;
        Daily[d_count].Icon = dayIcon;
        Daily[d_count].Description = dayDesc;
        if (print) {
            DEBUG("Day " + String(d_count) + ": " + currentDay);
            DEBUG("  High: " + String(dayHigh) + " Low: " + String(dayLow) + " Precip: " + String(dayRain + daySnow));
            DEBUG("  Icon: " + dayIcon);
        }
        d_count++;
    }

    for (int r = d_count; r < max_dayly_readings; r++) SevenTimerClearRecord(Daily[r]);

    if (print) DEBUG(SIMBOL_WAR, "[7TIMER][Decode] Done");
    return true;
}

bool DecodeMetNoWeatherFromStream3(Stream& stream, bool print) {
  if (print) DEBUG(SIMBOL_WAR, "===== Decoding Data from MET.NO =====");

  JsonDocument doc;   // GSON parser
  DeserializationError error = deserializeJson(doc, stream);
  if (error) {
    DEBUG(SIMBOL_ERR, "deserializeJson filed: ", error.c_str());
    DEBUG(SIMBOL_WAR, "FreeHeap: ", ESP.getFreeHeap(), " bytes");
    return false;
  }
  if(print) DEBUG(SIMBOL_WAR, "[MET.NO][Decode] FreeHeap: ", ESP.getFreeHeap(), " bytes");

  JsonObject properties = doc["properties"];
  JsonArray timeseries  = properties["timeseries"];

  if (timeseries.size() == 0) {
    DEBUG(SIMBOL_ERR, "[MET.NO] No timeseries data");
    return false;
  }

  if (print) DEBUG(SIMBOL_WAR, "=== CURRENT CONDITIONS ===");

  JsonObject now = timeseries[0]["data"]["instant"]["details"];

  WxConditions[0].Dt          = iso_to_unix(timeseries[0]["time"].as<String>().c_str()) + settings.timeZone*3600;
  WxConditions[0].Timezone    = 0;                    // met.no отдаёт в UTC
  WxConditions[0].lat         = doc["geometry"]["coordinates"][1] | settings.latitude;
  WxConditions[0].lon         = doc["geometry"]["coordinates"][0] | settings.longitude;

  WxConditions[0].Temperature = now["air_temperature"] | 0.0f;
 // WxConditions[0].FeelsLike   = now["air_temperature"] | 0.0f;   
  WxConditions[0].DewPoint    = now["dew_point_temperature"] | 0.0f;
  WxConditions[0].Humidity    = now["relative_humidity"] | 0;

  float p0 = now["air_pressure_at_sea_level"] | 0.0f;
  float tC = now["air_temperature"] | 0.0f;
  float h =  doc["geometry"]["coordinates"][2] | 0.0f;
  float tK = tC + 273.15f;
  const float g = 9.81f;
  const float R = 287.0f;
  float p = p0 * expf(-(g * h) / (R * tK)); 
  WxConditions[0].Pressure = p;

  WxConditions[0].Cloudcover  = now["cloud_area_fraction"] | 0;
  WxConditions[0].Windspeed   = now["wind_speed"] | 0.0f;
  WxConditions[0].Winddir     = now["wind_from_direction"] | 0.0f;
  WxConditions[0].UVI         = 0.0f;   // нет в compact

  // Осадки сейчас (из next_1_hours)
  JsonObject next1h = timeseries[0]["data"]["next_1_hours"];
  if (!next1h.isNull()) {
    String symbol = next1h["summary"]["symbol_code"] | String("");
    WxConditions[0].Icon = MetNoSymbolToIcon(symbol);

    float precip = next1h["details"]["precipitation_amount"] | 0.0f;
    WxConditions[0].Precipitation = precip;

    if (strstr(symbol.c_str(), "snow")) {
        WxConditions[0].Snowfall = precip;
        WxConditions[0].Rainfall = 0.0f;
    }
    else if (strstr(symbol.c_str(), "sleet")) {
        // мокрый снег  типа половина того половина другого???
        WxConditions[0].Snowfall = precip * 0.5f;
        WxConditions[0].Rainfall = precip * 0.5f;
    }
    else {
        WxConditions[0].Rainfall = precip;
        WxConditions[0].Snowfall = 0.0f;
    }


    
  } else {
    WxConditions[0].Rainfall = 0.0f;
    WxConditions[0].Icon = "04d";
  }

 // WxConditions[0].IsDay = true;   

  if (print) {
    DEBUG("Temp: " + String(WxConditions[0].Temperature));
    DEBUG("Icon: " + WxConditions[0].Icon);
    DEBUG("Rain (1h): " + String(WxConditions[0].Rainfall));
  }

  // ==================== HOURLY ====================
  if (print) DEBUG(SIMBOL_WAR, "=== HOURLY ===");

  int h_count = 0;
  for (size_t i = 0; i < timeseries.size() && h_count < max_readings; i++) {
    String time_str = timeseries[i]["time"].as<String>();
    // Берём только шаги с next_1_hours (почасовые)
    if (timeseries[i]["data"].containsKey("next_1_hours")) {
      JsonObject details = timeseries[i]["data"]["instant"]["details"];
      JsonObject next1h_details = timeseries[i]["data"]["next_1_hours"]["details"];

      WxForecast[h_count].Dt          = iso_to_unix(time_str.c_str());
      WxForecast[h_count].Temperature = details["air_temperature"] | 0.0f;
      WxForecast[h_count].FeelsLike   = details["air_temperature"] | 0.0f;
      WxForecast[h_count].Humidity    = details["relative_humidity"] | 0;
      WxForecast[h_count].Pressure    = details["air_pressure_at_sea_level"] | 0.0f;
      WxForecast[h_count].Cloudcover  = details["cloud_area_fraction"] | 0;
      WxForecast[h_count].Windspeed   = details["wind_speed"] | 0.0f;
      WxForecast[h_count].Winddir     = details["wind_from_direction"] | 0.0f;
      WxForecast[h_count].Rainfall    = next1h_details["precipitation_amount"] | 0.0f;
      WxForecast[h_count].Precipitation = WxForecast[h_count].Rainfall;

      String symbol = timeseries[i]["data"]["next_1_hours"]["summary"]["symbol_code"].as<String>();
      WxForecast[h_count].Icon = MetNoSymbolToIcon(symbol);

      h_count++;
    }
  }

  for (int r = h_count; r < max_readings; r++) WxForecast[r].Dt = 0;

  // ==================== DAILY (max/min + осадки) ====================
  if (print) DEBUG(SIMBOL_WAR, "=== DAILY (7 дней) ===");

  // Для daily нам нужно агрегировать по дням (мет.no не отдаёт готовые daily)
  // Простой способ: группируем по календарным дням и ищем max/min + суммируем осадки

  int d_count = 0;
  float day_high = -100, day_low = 100;
  float day_precip = 0.0f;
  String current_day = "";
  String prev_day = "";

  for (size_t i = 0; i < timeseries.size() && d_count < max_dayly_readings; i++) {
    String time_str = timeseries[i]["time"].as<String>();
    String this_day = String(time_str).substring(0, 10);  // "2026-04-27"

    if (this_day != prev_day && prev_day != "") {
      // Сохраняем предыдущий день
      Daily[d_count].Dt          = iso_to_unix((prev_day + "T12:00:00").c_str()); // середина дня
      Daily[d_count].High        = day_high;
      Daily[d_count].Low         = day_low;
      Daily[d_count].Precipitation = day_precip;
      Daily[d_count].Rainfall    = day_precip;   // мет.no даёт общее precipitation
      Daily[d_count].Snowfall    = 0.0f;

      // Берём символ из середины дня (примерно 6-12 часов)
      // Можно улучшить позже
      Daily[d_count].Icon = "04d"; // заглушка, можно взять из первого next_6_hours дня

      if (print) {
        DEBUG("Day " + String(d_count) + ": " + prev_day);
        DEBUG("  High: " + String(day_high) + "  Low: " + String(day_low) + "  Precip: " + String(day_precip));
      }

      d_count++;
      day_high = -100; day_low = 100; day_precip = 0.0f;
    }

    prev_day = this_day;

    // Обновляем max/min и сумму осадков за день
    float t = timeseries[i]["data"]["instant"]["details"]["air_temperature"] | 0.0f;
    if (t > day_high) day_high = t;
    if (t < day_low)  day_low  = t;

    // Суммируем осадки (next_6_hours или next_1_hours)
    if (timeseries[i]["data"].containsKey("next_6_hours")) {
      day_precip += timeseries[i]["data"]["next_6_hours"]["details"]["precipitation_amount"] | 0.0f;
    } else if (timeseries[i]["data"].containsKey("next_1_hours")) {
      day_precip += timeseries[i]["data"]["next_1_hours"]["details"]["precipitation_amount"] | 0.0f;
    }
  }

  // Не забудь последний день
  if (prev_day != "" && d_count < max_dayly_readings) {
    Daily[d_count].High = day_high;
    Daily[d_count].Low  = day_low;
    Daily[d_count].Precipitation = day_precip;
    Daily[d_count].Rainfall = day_precip;
    Daily[d_count].Icon = "04d";
    d_count++;
  }

  for (int r = d_count; r < max_dayly_readings; r++) Daily[r].Dt = 0;

  if(print) DEBUG(SIMBOL_WAR, "[MET.NO][Decode] FreeHeap: ", ESP.getFreeHeap(), " bytes");
  return true;
}
//symbol_code met.no → Icon  
String MetNoSymbolToIcon3(const String& symbol_code) {
  if (symbol_code.indexOf("clearsky") != -1)      return "01d";
  if (symbol_code.indexOf("fair") != -1)          return "02d";
  if (symbol_code.indexOf("partlycloudy") != -1)  return "03d";
  if (symbol_code.indexOf("cloudy") != -1)        return "04d";

  if (symbol_code.indexOf("rain") != -1)          return "10d";
  if (symbol_code.indexOf("showers") != -1)       return "09d";
  if (symbol_code.indexOf("snow") != -1)          return "13d";
  if (symbol_code.indexOf("sleet") != -1)         return "09d";   // мокрый снег
  if (symbol_code.indexOf("thunder") != -1)       return "11d";

  if (symbol_code.indexOf("fog") != -1)           return "50d";

  // ночные варианты
  if (symbol_code.indexOf("_night") != -1) {
    String dayIcon = MetNoSymbolToIcon(symbol_code.substring(0, symbol_code.indexOf("_night")));
    dayIcon.setCharAt(dayIcon.length()-1, 'n');
    return dayIcon;
  }

  return "04d"; // по умолчанию облачно
}



// #########################################################################################
String IconToEmoji(String icon) {
  if (icon == "01d") return "☀️";   // ясно день
  if (icon == "01n") return "🌙";   // ясно ночь

  if (icon == "02d") return "🌤️";  // малооблачно день
  if (icon == "02n") return "🌤️";  // малооблачно ночь

  if (icon == "03d" || icon == "03n") return "⛅"; // переменная облачность

  if (icon == "04d" || icon == "04n") return "☁️"; // облачно

  if (icon == "09d" || icon == "09n") return "🌧️"; // дождь

  if (icon == "10d") return "🌦️"; // дождь с солнцем
  if (icon == "10n") return "🌧️"; // дождь ночью

  if (icon == "11d" || icon == "11n") return "⛈️"; // гроза

  if (icon == "13d" || icon == "13n") return "❄️"; // снег

  if (icon == "50d" || icon == "50n") return "🌫️"; // туман

  return "❓"; // неизвестно
}

int iso_to_unix(const char* iso) {
  if (!iso || strlen(iso) < 10) return 0;
  struct tm tm = {0};
  int year, mon, mday, hour=0, min=0, sec=0;
  sscanf(iso, "%d-%d-%dT%d:%d:%d", &year, &mon, &mday, &hour, &min, &sec);
  tm.tm_year = year - 1900;
  tm.tm_mon  = mon - 1;
  tm.tm_mday = mday;
  tm.tm_hour = hour;
  tm.tm_min  = min;
  tm.tm_sec  = sec;
  tm.tm_isdst = -1;
  return (int)mktime(&tm);
}


// #########################################################################################
String ConvertUnixTime(int unix_time) {
  time_t tm = unix_time;
  struct tm *now_tm = gmtime(&tm);
  char output[40];
  strftime(output, sizeof(output), "%H:%M %d/%m/%y", now_tm);
  
  
  return output;
}

// 13:22:33
String ConvertTime_HMS(time_t unix_time) {
    struct tm timeinfo;
    gmtime_r(&unix_time, &timeinfo);

    char buffer[10];
    strftime(buffer, sizeof(buffer), "%H:%M:%S", &timeinfo);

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