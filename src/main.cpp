
#include <Arduino.h>
#include <esp_task_wdt.h>
#define VERSION "GLUONiCA_WS_1.5 (" __DATE__ ")"

#if __has_include("credentials.h")
#include "credentials.h"
#else
#define SERIAL_NUMBER "PUBLIC"
#define NAME "GLUONiCA WS"
#define NETWORK_NAME "GLUONiCA_WS"
#define API_OPENWEATHERMAP "апи-ключ"  // пока или всегда в разработке
#define API_WEATHERAPI ""
#define API_VISUALCROSSING ""
#define WIFI_SSID "MY_WIFI_NAME"
#define WIFI_PASSS "PASSWORD"
#define RESERV_WIFI_SSID "RESERV_WIFI_NAME"
#define RESERV_WIFI_PASSS "PASSWORD"
#define AP_PASSS "gluonpass"  // пароль точки доступа
#define MQTT_PASS "pass_mqtt"
#define MQTT_USER "login_mqtt"
#define WEATHER_CITY "МОСКВА"
#define BUTTON_PIN 25
#define SERIAL_SPEED 115200
#endif

#define DEFAULT_DEBUG Serial  // сериал порт для дебага по умолчанию

#include <WiFi.h>
// если вафля подключена
#define WIFI WiFi.status() == WL_CONNECTED
#define IF_WIFI if (WIFI)
// срочно тикаем, в скобках (что возращаем в ретран)
//- true
//- false
//- ничего
#define EXIT(...)           \
    if (exit_flag) {        \
        exit_flag = false;  \
        return __VA_ARGS__; \
    }
//    \/

#include <ArduinoOTA.h>
#include <GxEPD2_3C.h>
#include <GxEPD2_BW.h>
#include <SPI.h>  // Built-in
#include <U8g2_for_Adafruit_GFX.h>
#include <WiFi.h>  // Built-in

#include "GSONCompat.h"  // JSON parsing via GyverLibs/GSON
#include "big_gluon_font_20.h"
#include "big_gluon_font_42.h"
#include "big_gluon_font_52.h"
#include "bitmaps.h"
#include "gluon_font.h"
#include "lang.h"
#include "medium_gluon_font.h"

#define SCREEN_WIDTH 400.0
#define SCREEN_HEIGHT 300.0

enum alignment { LEFT,
                 RIGHT,
                 CENTER };

// Источники погоды. Значения сохраняются в settings.weather.
enum WeatherSource : uint8_t {
    WEATHER_SOURCE_NONE = 0,
    WEATHER_SOURCE_OPENWEATHERMAP = 1,
    WEATHER_SOURCE_OPEN_METEO = 2,
    WEATHER_SOURCE_MET_NO = 3,
    WEATHER_SOURCE_7TIMER = 4,
    WEATHER_SOURCE_WEATHERAPI = 5,
    WEATHER_SOURCE_VISUAL_CROSSING = 6,
    WEATHER_SOURCE_COUNT
};

// Названия источников для отображения на экране (можно менять здесь).
const char* const weatherSourceNames[WEATHER_SOURCE_COUNT] = {
    "",
    "open-weather",     // OPENWEATHERMAP
    "open-meteo",       // OPEN-METEO
    "met.no",           // MET.NO
    "seven-timer",      // 7TIMER
    "weather-api",      // WEATHERAPI
    "visual-crossing",  // VISUAL CROSSING
};

const char* getWeatherSourceName(uint8_t source) {
    return source < WEATHER_SOURCE_COUNT ? weatherSourceNames[source] : "";
}

// Отступ названия источника погоды от времени и города в заголовке, px
const int16_t WEATHER_SOURCE_GAP_PX = 6;
// Смещение названия источника погоды по высоте, px: отрицательное — поднять, положительное — опустить
const int16_t WEATHER_SOURCE_Y_OFFSET_PX = -2;

#define CS_PIN (5)
#define BUSY_PIN (4)
#define RES_PIN (16)
#define DC_PIN (17)
GxEPD2_3C<GxEPD2_420c_GDEY042Z98, GxEPD2_420c_GDEY042Z98::HEIGHT> display(GxEPD2_420c_GDEY042Z98(/*CS=5*/ CS_PIN, /*DC=*/DC_PIN, /*RES=*/RES_PIN, /*BUSY=*/BUSY_PIN));  // 400x300, SSD1683
U8G2_FOR_ADAFRUIT_GFX u8g2Fonts;                                                                                                                                        // Select u8g2 font from here: https://github.com/olikraus/u8g2/wiki/fntlistall

#include <GyverBME280.h>
GyverBME280 bme;
#include "SHTSensor.h"
SHTSensor sht;
#include <AHTxx.h>
AHTxx aht(AHTXX_ADDRESS_X38, AHT2x_SENSOR);  // sensor address, sensor type
#include "SparkFun_SCD4x_Arduino_Library.h"  //Click here to get the library: http://librarymanager/All#SparkFun_SCD4x
SCD4x co2;

// #include <GyverINA.h>
//// Сопротивление шунта, Макс. ожидаемый ток, I2c адрес;
// INA219 ina(0.1f, 1.8f, 0x40);
// #define INTERVAL_CURRENT_REACT 10000  // реагировать на изменение тока не чаще раз в 10 сек
// #define INTERVAL_CURRENT 1000         //  измерение тока раз в 1 сек

//=========================================================================================//
#define IF_WIFI (WiFi.status() == WL_CONNECTED)  // будет чутка покороче запись

struct __attribute__((packed)) SETTINGS {
    uint8_t mode = 0;  // на случай смены циферблата
    uint8_t previusMode = 0;
    uint8_t color_theme = 6;

    // WIFI
    char name[25] = NAME;
    char ssid[32] = WIFI_SSID;                     //  имя вайфай сети
    char password[20] = WIFI_PASSS;                //  пароль
    char ssid_reserv[32] = RESERV_WIFI_SSID;       //  имя вайфай сети
    char password_reserv[20] = RESERV_WIFI_PASSS;  //  пароль
    char ssid_ap[25] = NETWORK_NAME;
    char pass_ap[20] = AP_PASSS;
    uint8_t ap = 2;            // APMode: wifi.  NEVER = 0,  AP_NO_PASS = 1,  AP_PASS = 2,  ALWAYS_AP_NO_PASS = 3,  ALWAYS_AP_PASS = 4
    bool switchWifi = false;   // поменять местами // true -о сновной становится резервным
    uint8_t max_wf_conn = 20;  // максимальное кол-во попыток подключения к вайфай

    uint16_t wifi_timeout_off = 0;  // минут до выключения, 0 - не выключать

    // DEBUG
    // куда дебажим
    //---
    //- 0 - Debug::DBG_NO - никуда
    //- 1 - Debug::DBG_SERIAL - в сериал порт
    //- 2 - Debug::DBG_LOGGER - в логгер
    //- 3 - Debug::DBG_LCD -- на экран // тут неиспользуется
    uint8_t debug = 1;
    // уровень дебага
    //---
    //- 0 - DBG_LVL_ALL
    //- 1 - DBG_LVL_INFO
    //- 2 - DBG_LVL_WARNING
    //- 3 - DBG_LVL_ERROR
    //---
    // Debug::DBG_LVL_INFO
    uint8_t debug_lvl = 0;
    bool color_debug = true;  // метки уровня дебага
    bool show_logo_screen = true;
    bool sleep = false;
    uint16_t sleep_duration = 30;             // минут
    uint16_t sleep_duration_quiet_mode = 60;  // минут
    bool quiet_mode = true;
    uint32_t start_mute = 79200;  // начало тихого режима секнуд
    uint32_t end_mute = 34320;    // конец тихого режима секунд

    // MQTT
    bool mqtt = false;
    bool send_mqtt = false;
    uint8_t count_mqtt = 0;                  // попыток подключения
    char mqtt_server[21] = "192.168.1.128";  //   IP адрес MQTT сервера
    char mqtt_user[16] = MQTT_USER;          //  логин  MQTT сервера
    char mqtt_pass[16] = MQTT_PASS;          //  пароль MQTT сервера
    unsigned int mqtt_port = 1883;           // local port to listen for UDP packets
    char mqtt_client_name[50] = NETWORK_NAME "_" SERIAL_NUMBER;
    char mqtt_topic_sub[61] = "gluonica/devices/GLUONiCA_MiNi_001/";
    char mqtt_topic_pub[61] = "gluonica/devices/" NETWORK_NAME "_" SERIAL_NUMBER "/";
    char mqtt_topic_msg[61] = NETWORK_NAME "_" SERIAL_NUMBER " - connected";

    // TIME
    ///@param 0 - время получения погоды (NTP/RTC)
    ///@param 1 - из интернета (NTP)
    ///@param 2 - rtc
    ///@param 3 - время обновления погоды от сервера (без хода часов)
    uint8_t internet_time = 3;
    char ntp_host[30] = "pool.ntp.org";
    int timeZone = 3;
    char Timezone[30] = "MSK-3";  // Choose your time zone from: https://github.com/nayarsystems/posix_tz_db/blob/master/zones.csv

    // WEATHER
    uint8_t weather = WEATHER_SOURCE_OPEN_METEO;  // погода - 0 нет | 1 - openweathermap | 2 - open-meteo | 3 - met.no | 4 - 7timer.info | 5 - weatherapi.com

    float latitude = 56.13655;
    float longitude = 40.39658;

    // http://api.openweathermap.org/data/2.5/forecast?q=Melksham,UK&APPID=your_OWM_API_key&mode=json&units=metric&cnt=40
    // http://api.openweathermap.org/data/2.5/weather?q=Melksham,UK&APPID=your_OWM_API_key&mode=json&units=metric&cnt=1
    char server[30] = "api.openweathermap.org";
    char owm_api_key[36] = API_OPENWEATHERMAP;  // зарегится в openweathermap.org и скопировать апи ключ
    // char city_owm[31] = "Vladimir";             // город для погоды по городу // список городов https://bulk.openweathermap.org/sample/?form=MG0AV3
    unsigned int localPort = 8888;    // local port to listen for UDP packets
    char city_om[61] = WEATHER_CITY;  // город для поиска координат и отображения на экране
    char Country[10] = "RU";          // Your _ISO-3166-1_two-letter_country_code country code, on OWM find your nearest city and the country code is displayed
                                      // https://en.wikipedia.org/wiki/List_of_ISO_3166_country_codes
    char last_city_owm[5][61] = {
        "РИУ-БРАНКУ",      // Бразилия
        "ЛОНГЙИР",         // Самый северный город мира Норвегия
        "НУУК",            // Гренландия
        "ПУЭРТО-НАТАЛЕС",  // Чили
        "ВАИЛУКУ"          // Гавайи
    };
    // Координаты последних найденных городов
    //                       "РИУ-БРАНКУ","ЛОНГЙИР","НУУК",   "ПУЭРТО-НАТАЛЕС","ВАИЛУКУ"
    float last_city_lat[5] = {-9.9747f, 78.2233f, 64.1835f, -51.7299f, 20.8913f};
    float last_city_lon[5] = {-67.81f, 15.6469f, -51.7216f, -72.506f, -156.506f};

    int8_t hemisphere = 0;  // 0 - north, 1 -south

    int8_t source_temp = 3;   // 0 - BME/BMP, 1 - SHT, 2 - MQTT, 3 - SCD40, 4 - AHT
    int8_t source_hum = 3;    // 0 - BME/BMP, 1 - SHT, 2 - MQTT, 3 - SCD40, 4 - AHT
    int8_t source_press = 2;  // 0 - BME/BMP, 1 - MQTT, 2 - WEATHER
    int8_t source_co2 = 1;    // 0 - MQTT, 1 - SCD40
    int8_t source_pm = 0;     // 0 - MQTT, 1 - PLANTOWER

    // SENSORS
    int8_t temp_calibration_coeff = 0;  // калибровочный коэффициент
    int8_t hum_calibration_coeff = 0;   // калибровочный коэффициент
    int8_t co2_calibration_coeff = 0;   // калибровочный коэффициент

    bool scd40_snsr = true;
    uint8_t ADDR_SCD40 = 0x62;

    // sht
    bool sht_snsr = false;
    uint8_t ADDR_SHT = 0x44;
    // aht
    bool aht_snsr = false;
    uint8_t ADDR_AHT = 0x38;
    // BME bmp
    bool bmep_snsr = false;
    uint8_t ADDR_BME_P = 0x76;  // uint8_t ADDR_BMP  = 0x76;//ADDR_BMP
    // датчик тока ina219
    // bool ina_snsr = false;
    // uint8_t ADDR_INA = 0x40;  //
    // rtc  часы
    bool rtc_snsr = false;
    uint8_t ADDR_RTC = 0x68;  //
    //

    bool welcome_message = true;

    uint8_t alert_cpu_temp = 70;  // макс температура процессора

    bool extra_debug = false;

    bool show_ip_in_logo_screen = true;

    uint16_t sensor_duration = 5;              // интервал опроса датчиков, обычный режим
    uint16_t sensor_duration_quiet_mode = 30;  // интервал опроса датчиков, тихий режим
    bool redraw_only_on_change = false;        // true — перерисовывать только при изменении данных

    // WEATHERAPI.COM
    char weatherapi_api_key[36] = API_WEATHERAPI;  // ключ API с weatherapi.com

    // Отображать название источника погоды в строке заголовка экрана после города
    bool show_weather_source = false;

    // VISUAL CROSSING
    char visualcrossing_api_key[40] = "";
    bool use_visualcrossing_api_key = false;

    // Время получения погоды: true - по NTP (интернет), false - по RTC (часы)
    bool weather_time_from_ntp = true;

    // Режим графиков прогноза: false — недельный, true — почасовой на 24 часа
    bool hourly_weather_charts = false;
    bool seconds_on_clock = true;

    // Пороги уровней осадков (мм): 5 значений на набор.
    // Дневной график — мм за сутки; часовой — мм/ч; 3-часовой делит значение на 3 и использует часовые.
    float precip_day[5] = {0.1f, 1.0f, 5.0f, 15.0f, 30.0f};
    float precip_hour[5] = {0.1f, 0.5f, 2.5f, 8.0f, 15.0f};
    // Пороги текстового описания текущих осадков, мм за сутки.
    // 0 — «БЕЗ ОСАДКОВ» / «ДОЖДИК», далее СЛАБЫЙ / УМЕРЕННЫЙ / СИЛЬНЫЙ / ЛИВЕНЬ.
    float precip_text[5] = {0.5f, 1.0f, 5.0f, 15.0f, 30.0f};
    // Пороги снега для текста осадков, мм за сутки: СЛАБЫЙ / УМЕРЕННЫЙ / СНЕГОПАД / СИЛЬНЫЙ СНЕГОПАД.
    float precip_snow[4] = {0.5f, 30.0f, 80.0f, 150.0f};

} settings;
#include <FileData.h>
#include <LittleFS.h>
// #define TABLE_USE_FOLD true
// #include <TableFileStatic.h>
// #define MAX_ROWS_TABLE 2016  // максимальноое количество строк в таблице
//  база данных для хранения настроек

FileData base(&LittleFS, "/settings.dat", 'B', &settings, sizeof(settings));
// TableFileStatic snsr(&LittleFS, "/snsr1.tbl", MAX_ROWS_TABLE);
#define USE_MYFILE
// #define USE_MYFONT
#define CACHE_MYSCRIPT true
#define CACHE_MYSTYLE true
#define SETT_NO_DB
#include <SettingsGyver.h>
SettingsGyver sett(NAME);

#define MAX_LENGHT_LOG 2048
sets::Logger logger(MAX_LENGHT_LOG);

#include <GTimer.h>
#include <GyverDS3231.h>
#include <GyverNTP.h>
#include <Stamp.h>
GTimer<millis> Timer_print(60 * 1000, true, GTMode::Interval);
GyverDS3231 rtc;
StampKeeper stamp;
uint8_t hour;     // час          -- обновить - вызвать updt_time()
uint8_t minute;   // минута       -- обновить - вызвать updt_time()
uint8_t second;   // секунда      -- обновить - вызвать updt_time()
uint8_t day;      // день         -- обновить - вызвать updt_time()
uint8_t month;    // месяц        -- обновить - вызвать updt_time()
uint16_t year;    // год          -- обновить - вызвать updt_time()
uint8_t weekDay;  // день недели  -- обновить - вызвать updt_time()

uint32_t unix;  // секунд
// записать время в переменные
// беррет время из ntp
// если год из ntp 1970 возьмет время напрямую из часов

boolean LargeIcon = true, SmallIcon = false;
#define Large 15                         // For icon drawing, needs to be odd number for best effect
#define Small 5                          // For icon drawing, needs to be odd number for best effect
String time_str = "00:00:00", date_str;  // strings to hold time and received weather data
int wifi_signal, CurrentHour = 0, CurrentMin = 0, CurrentSec = 0;
long StartTime = 0;
#define NORTH 0  // north
#define SOUTH 1  // south
// ################ PROGRAM VARIABLES and OBJECTS ################
const int max_readings = 24;  // 5 * 24;
const int max_dayly_readings = 7;

#define autoscale_on true
#define autoscale_off false
#define barchart_on true
#define barchart_off false

float hourly_temperature_readings[max_readings] = {0};
float hourly_rain_readings[max_readings] = {0};
// float hourly_snow_readings[max_readings] = {0};
// float hourly_pressure_readings[max_readings] = {0};

int16_t daily_max_temperature_readings[max_dayly_readings] = {0};
int16_t daily_min_temperature_readings[max_dayly_readings] = {0};
float daily_rain_readings[max_dayly_readings] = {0};
// float daily_snow_readings[max_dayly_readings] = {0};
// 0 — обычный экран, 1 — разовый тест часовых порогов, 2 — разовый тест суточных порогов
uint8_t precipTestMode = 0;

int WakeupTime = 0;  // Don't wakeup until after 07:00 to save battery power
int SleepTime = 24;  // Sleep after (23+1) 00:00 to save battery power

void count();
extern "C" uint8_t temprature_sens_read();

// прототипы
void BeginSleep();
void updt_time();
void appendDebugToLCD(const __FlashStringHelper* msg, bool new_line = false);
void appendDebugToLCD(const char* msg, bool new_line = false);
void appendDebugToLCD(int value, bool new_line = false);
void appendDebugToLCD(unsigned int value, bool new_line = false);
void appendDebugToLCD(long value, bool new_line = false);
void appendDebugToLCD(unsigned long value, bool new_line = false);
void appendDebugToLCD(float value, bool new_line = false);
void appendDebugToLCD(const String& msg, bool new_line = false);
void appendDebugToLCD(const su::Text& msg, bool new_line = false);
void listFiles(const char* dirname, uint8_t level = 0);
bool sendMqttData();
bool if_button();
void printOta();
// bool mqtt_init();

#include <type_traits>

// символы для цветного вывода
enum SerialSymbol {
    SIMBOL_NONE = 0x00,
    SIMBOL_INFO = 0x01,
    SIMBOL_WAR = 0x02,
    SIMBOL_ERR = 0x03,
    SIMBOL_CUSTOM = 0x04
};
namespace dbg_detail {
// обёртка "значение + формат" (HEX/BIN/OCT/DEC или число знаков для float)
template <typename T>
struct Fmt {
    T v;
    int base;
};
template <typename T>
struct IsFmt : std::false_type {};
template <typename T>
struct IsFmt<Fmt<T>> : std::true_type {};

// целые (кроме bool и char - они печатаются отдельно)
template <typename T>
struct IsInt : std::integral_constant<bool, std::is_integral<T>::value &&
                                                !std::is_same<T, bool>::value &&
                                                !std::is_same<T, char>::value> {};
template <typename T>
struct IsNum : std::integral_constant<bool, IsInt<T>::value || std::is_floating_point<T>::value> {};
}  // namespace dbg_detail
class Debug {
   private:
    HardwareSerial* _serial;  // Текущий Serial (указатель, чтобы можно было переназначить)

    // ---------- проверка уровня ----------
    static bool levelOk(SerialSymbol symbol) {
        switch (settings.debug_lvl) {
            case DBG_LVL_ALL:
                return true;
            case DBG_LVL_INFO:
                return symbol >= SIMBOL_INFO;
            case DBG_LVL_WARNING:
                return symbol >= SIMBOL_WAR;
            case DBG_LVL_ERROR:
                return symbol >= SIMBOL_ERR;
        }
        return true;
    }

    // ---------- число -> строка в заданной системе счисления ----------
    static void fmtInt(char* buf, size_t n, unsigned long long mag, bool neg, int base) {
        char tmp[66];
        int i = 0;
        if (base < 2 || base > 16) base = 10;
        do {
            tmp[i++] = "0123456789ABCDEF"[mag % base];
            mag /= base;
        } while (mag && i < 64);
        size_t k = 0;
        if (neg && k < n - 1) buf[k++] = '-';
        while (i > 0 && k < n - 1) buf[k++] = tmp[--i];
        buf[k] = 0;
    }

    // ---------- put(): печать одного элемента в приёмник P (Serial или logger) ----------
    // строки
    template <typename P>
    static void put(P& p, const char* v) { p.print(v ? v : "(null)"); }
    template <typename P>
    static void put(P& p, char* v) { p.print(v ? (const char*)v : "(null)"); }
    template <typename P>
    static void put(P& p, const String& v) { p.print(v.c_str()); }
    template <typename P>
    static void put(P& p, const __FlashStringHelper* v) {
        if (!v) {
            p.print("(null)");
            return;
        }
        PGM_P s = reinterpret_cast<PGM_P>(v);
        size_t len = strlen_P(s), off = 0;
        char buf[33];
        while (off < len) {
            size_t c = (len - off > 32) ? 32 : (len - off);
            memcpy_P(buf, s + off, c);
            buf[c] = 0;
            p.print(buf);
            off += c;
        }
    }
    // char / bool
    template <typename P>
    static void put(P& p, char v) {
        char b[2] = {v, 0};
        p.print(b);
    }
    template <typename P>
    static void put(P& p, bool v) { p.print(v ? "true" : "false"); }
    // целые любой разрядности (base: 10/16/2/8)
    template <typename P, typename T>
    static typename std::enable_if<dbg_detail::IsInt<T>::value>::type
    put(P& p, T v, int base = 10) {
        char buf[72];
        if (base == 10) {
            bool neg = std::is_signed<T>::value && (v < 0);
            unsigned long long mag = neg ? (0ULL - (unsigned long long)v) : (unsigned long long)v;
            fmtInt(buf, sizeof(buf), mag, neg, 10);
        } else {
            typedef typename std::make_unsigned<T>::type U;
            fmtInt(buf, sizeof(buf), (unsigned long long)(U)v, false, base);
        }
        p.print(buf);
    }
    // float / double (digits - знаков после запятой)
    template <typename P, typename T>
    static typename std::enable_if<std::is_floating_point<T>::value>::type
    put(P& p, T v, int digits = 2) {
        if (digits < 0) digits = 0;
        if (digits > 9) digits = 9;
        char buf[48];
        snprintf(buf, sizeof(buf), "%.*f", digits, (double)v);
        p.print(buf);
    }
    // enum -> число
    template <typename P, typename T>
    static typename std::enable_if<std::is_enum<T>::value>::type
    put(P& p, T v) { put(p, static_cast<typename std::underlying_type<T>::type>(v)); }
    // значение + формат
    template <typename P, typename T>
    static void put(P& p, const dbg_detail::Fmt<T>& f) { put(p, f.v, f.base); }
    // прочие указатели -> адрес
    template <typename P, typename T>
    static void put(P& p, T* v) {
        char b[24];
        snprintf(b, sizeof(b), "%p", (const void*)v);
        p.print(b);
    }
    // всё остальное (IPAddress, Printable и т.п.) - как есть
    template <typename P, typename T>
    static typename std::enable_if<!std::is_arithmetic<T>::value && !std::is_enum<T>::value &&
                                   !std::is_pointer<T>::value && !std::is_array<T>::value &&
                                   !std::is_base_of<String, T>::value &&
                                   !dbg_detail::IsFmt<T>::value>::type
    put(P& p, const T& v) { p.print(v); }

    // ---------- печать списка элементов ----------
    template <typename P>
    static void emit(P&) {}
    template <typename P, typename T, typename... R>
    static void emit(P& p, const T& v, const R&... r) {
        put(p, v);
        emit(p, r...);
    }

    // ---------- префикс для logger ----------
    static void logPrefix(SerialSymbol symbol) {
        if (symbol == SIMBOL_INFO)
            logger.print("info:");
        else if (symbol == SIMBOL_WAR)
            logger.print("warn:");
        else if (symbol == SIMBOL_ERR) {
            logger.print("err:");
            updt_time();
            char _time[8];
            snprintf(_time, sizeof(_time), "%02d:%02d", (int)hour, (int)minute);
            logger.print("[");
            logger.print(_time);
            logger.print("] ");
        }
    }

    // ---------- ядро вывода ----------
    // withSym - выводить символ/префикс (если включен color_debug), nl - перевод строки
    template <typename... Args>
    void out(SerialSymbol symbol, bool withSym, bool nl, const Args&... args) {
        if (!levelOk(symbol)) return;

        if (settings.debug == DBG_SERIAL) {
            if (withSym && settings.color_debug) _serial->write((uint8_t)symbol);
            emit(*_serial, args...);
            if (nl) _serial->println();
        } else if (settings.debug == DBG_LOGGER) {
            if (withSym && settings.color_debug) logPrefix(symbol);
            emit(logger, args...);
            if (nl) {
                logger.println("");
                sett.reload();
            }
        } else if (settings.debug == DBG_LCD) {
            // TODO: вывод на LCD
        }
    }

    // это формат (HEX/BIN/...) или просто второе значение?
    template <typename T>
    static bool isFmtArg(int f) {
        if (std::is_floating_point<T>::value) return f >= 0 && f <= 9;
        return f == 2 || f == 8 || f == 10 || f == 16;
    }

    // преобразование аргументов printf (String -> const char*)
    template <typename T>
    static const T& cv(const T& v) { return v; }
    static const char* cv(const String& s) { return s.c_str(); }

    template <typename... Args>
    void printfImpl(SerialSymbol symbol, bool withSym, const char* format, const Args&... args) {
        if (!levelOk(symbol)) return;
        char buffer[256];
        snprintf(buffer, sizeof(buffer), format, cv(args)...);
        out(symbol, withSym, true, (const char*)buffer);
    }

   public:
    enum DBG_TYPE { DBG_NO = 0,
                    DBG_SERIAL = 1,
                    DBG_LOGGER = 2,
                    DBG_LCD = 3 };
    enum DBG_LVL {
        DBG_LVL_ALL = 0,      // выводится все что отправляется
        DBG_LVL_INFO = 1,     // выводится только то что отмечено символом (инфо, варнинг, еррор)
        DBG_LVL_WARNING = 2,  // выводятся только варнинги и ошибки
        DBG_LVL_ERROR = 3     // выводятся только ошибки
    };

    // Конструктор
    Debug(unsigned long baud, HardwareSerial& serial = DEFAULT_DEBUG) : _serial(&serial) { _serial->begin(baud); }

    // Установка другого Serial порта
    bool setSerial(HardwareSerial& serial, unsigned long baud) {
        _serial = &serial;
        _serial->begin(baud);
        return true;
        // добавить ожидание и проверку инициализации порта
    }

    // ==================== println ====================
    // Без символа: println("text", a, "text2", b ...) - любое число аргументов любых типов
    template <typename... Args>
    void println(const Args&... args) { out(SIMBOL_NONE, false, true, args...); }

    // Число + формат: println(val, HEX) / println(floatVal, 3)
    template <typename T, typename F>
    typename std::enable_if<dbg_detail::IsNum<T>::value && dbg_detail::IsInt<F>::value>::type
    println(const T& v, F f) {
        if (isFmtArg<T>((int)f))
            out(SIMBOL_NONE, false, true, dbg_detail::Fmt<T>{v, (int)f});
        else
            out(SIMBOL_NONE, false, true, v, f);
    }

    // С символом: println(SIMBOL_INFO, "text", a, b ...)
    template <typename... Args>
    void println(SerialSymbol symbol, const Args&... args) { out(symbol, true, true, args...); }

    // С символом + число + формат: println(SIMBOL_INFO, val, HEX)
    template <typename T, typename F>
    typename std::enable_if<dbg_detail::IsNum<T>::value && dbg_detail::IsInt<F>::value>::type
    println(SerialSymbol symbol, const T& v, F f) {
        if (isFmtArg<T>((int)f))
            out(symbol, true, true, dbg_detail::Fmt<T>{v, (int)f});
        else
            out(symbol, true, true, v, f);
    }

    // ==================== print (без перевода строки) ====================
    template <typename... Args>
    void print(const Args&... args) { out(SIMBOL_NONE, false, false, args...); }

    template <typename T, typename F>
    typename std::enable_if<dbg_detail::IsNum<T>::value && dbg_detail::IsInt<F>::value>::type
    print(const T& v, F f) {
        if (isFmtArg<T>((int)f))
            out(SIMBOL_NONE, false, false, dbg_detail::Fmt<T>{v, (int)f});
        else
            out(SIMBOL_NONE, false, false, v, f);
    }

    template <typename... Args>
    void print(SerialSymbol symbol, const Args&... args) { out(symbol, true, false, args...); }

    template <typename T, typename F>
    typename std::enable_if<dbg_detail::IsNum<T>::value && dbg_detail::IsInt<F>::value>::type
    print(SerialSymbol symbol, const T& v, F f) {
        if (isFmtArg<T>((int)f))
            out(symbol, true, false, dbg_detail::Fmt<T>{v, (int)f});
        else
            out(symbol, true, false, v, f);
    }

    // ==================== printf ====================
    // printf("Heap: %u, largest: %u", a, b)  /  printf(SIMBOL_INFO, "...", ...)
    // String в аргументах допустим (автоматически станет c_str())
    template <typename... Args>
    void printf(const char* format, const Args&... args) { printfImpl(SIMBOL_NONE, false, format, args...); }
    template <typename... Args>
    void printf(SerialSymbol symbol, const char* format, const Args&... args) { printfImpl(symbol, true, format, args...); }

    // ==================== оператор () ====================
    // DEBUG("text", x) / DEBUG(SIMBOL_ERR, "text", x) / DEBUG(val, HEX) - всё уходит в println
    template <typename... Args>
    void operator()(const Args&... args) { println(args...); }
};

// Вывести в дебаг
//-
//- куда дебажим - settings.debug
// 0 - Debug::DBG_NO - никуда
// 1 - Debug::DBG_SERIAL - в сериал порт
// 2 - Debug::DBG_LOGGER - в логгер
// 3 - Debug::DBG_LCD -- на экран
//- уровень дебага - settings.debug_lvl
// 0 - DBG_LVL_ALL
// 1 - DBG_LVL_INFO
// 2 - DBG_LVL_WARNING
// 3 - DBG_LVL_ERROR
//- метки
//    SIMBOL_NONE = 0x00,
//    SIMBOL_INFO = 0x01,
//    SIMBOL_WAR = 0x02,
//    SIMBOL_ERR = 0x03,
//    SIMBOL_CUSTOM = 0x04
//---
//- Вывод:
// DEBUG(SIMBOL_INFO, "Значение переменной value: ", value, " кг");
// DEBUG(SIMBOL_ERR, "[ОШИБКА] Внимание!");
// DEBUG(SIMBOL_NONE, "[ДАТЧИК] значение: ", value);
// DEBUG("ДЕБАГ");
// DEBUG.print(F("собрать стро")); DEBUG.println(F("чку"));
Debug DEBUG(SERIAL_SPEED);

#define HEAP_WARN_FREE (50 * 1024)
#define HEAP_WARN_LARGEST (24 * 1024)
#define HEAP_ERROR_FREE (25 * 1024)
#define HEAP_ERROR_LARGEST (12 * 1024)
#include "esp_heap_caps.h"
void printHeap(const char* preamble) {
    const uint32_t freeHeap = ESP.getFreeHeap();
    const uint32_t minHeap = ESP.getMinFreeHeap();
    const uint32_t largest = ESP.getMaxAllocHeap();

    const uint32_t freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t largestInternal = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    uint8_t symbol = SIMBOL_INFO;

    if (freeHeap < HEAP_ERROR_FREE || largest < HEAP_ERROR_LARGEST ||
        freeInternal < HEAP_ERROR_FREE || largestInternal < HEAP_ERROR_LARGEST) {
        symbol = SIMBOL_ERR;
    } else if (freeHeap < HEAP_WARN_FREE || largest < HEAP_WARN_LARGEST ||
               freeInternal < HEAP_WARN_FREE || largestInternal < HEAP_WARN_LARGEST) {
        symbol = SIMBOL_WAR;
    }

    DEBUG.printf(
        "%c%s | Free: %u KB | Min: %u KB | Largest: %u KB | Internal: %u KB | LargestInt: %u KB\n",
        symbol, preamble,
        freeHeap / 1024,
        minHeap / 1024,
        largest / 1024,
        freeInternal / 1024,
        largestInternal / 1024);
}
#include <common.h>

bool _setup_ = true;               // в сетап мы или нет
bool _countActive = false;         // защита count() от повторного входа
bool _weatherFetchActive = false;  // защита count() на время получения погоды
bool exit_flag = false;            // срочно тикаем // тут безнадобности

//==================== RTC-кэши и состояние планировщика ====================//
struct WeatherRecordCache {
    int32_t Dt;
    float lat;
    float lon;
    float Temperature;
    float FeelsLike;
    float Humidity;
    float DewPoint;
    float High;
    float Low;
    float Winddir;
    float Windspeed;
    float Rainfall;
    float Snowfall;
    float Pressure;
    int32_t Cloudcover;
    int32_t Visibility;
    int32_t Sunrise;
    int32_t Sunset;
    int32_t Moonrise;
    int32_t Moonset;
    int32_t Timezone;
    float UVI;
    float PoP;
    float Precipitation;
    uint8_t IsDay;
    uint8_t WeatherSource;
    char Icon[16];
    char Trend[8];
};

struct WeatherCache {
    WeatherRecordCache conditions[1];
    WeatherRecordCache forecast[max_readings];
    WeatherRecordCache daily[max_dayly_readings];
};

struct SensorCache {
    int8_t bmep_temp;
    int8_t bmep_hum;
    uint16_t bme_press;
    int8_t sht_temp;
    int8_t sht_hum;
    int8_t scd40_temp;
    int8_t scd40_hum;
    int16_t scd40_co2;
    int8_t aht_temp;
    int8_t aht_hum;
    uint16_t pm1_0;
    uint16_t pm2_5;
    uint16_t pm10;
    int8_t mqtt_count;
    float mqtt_temperature;
    float mqtt_humidity;
    int16_t mqtt_pressure;
    int16_t mqtt_co2;
    int16_t mqtt_voc;
    int16_t mqtt_pm1;
    int16_t mqtt_pm25;
    int16_t mqtt_pm10;
    bool mqtt_connected;
    bool owm_weather_connected;
    int16_t owm_weather_error;
    bool om_weather_connected;
    int16_t om_weather_error;
    int16_t weather_error_code;
    uint8_t weather_error_source;
    char weather_error_detail[128];
};

RTC_DATA_ATTR WeatherCache rtc_weather_cache;
RTC_DATA_ATTR SensorCache rtc_sensor_cache;
RTC_DATA_ATTR uint32_t rtc_since_weather_s = 0;
RTC_DATA_ATTR uint32_t rtc_since_sensor_s = 0;
RTC_DATA_ATTR uint32_t rtc_sleep_seconds = 0;
RTC_DATA_ATTR bool rtc_schedule_valid = false;
RTC_DATA_ATTR uint32_t rtc_display_hash = 0;
RTC_DATA_ATTR bool rtc_display_hash_valid = false;
RTC_DATA_ATTR bool rtc_weather_error = false;
RTC_DATA_ATTR int32_t rtc_last_weather_time = 0;
RTC_DATA_ATTR int32_t rtc_weather_received_time = 0;

unsigned long lastWeatherMillis = 0;
unsigned long lastSensorMillis = 0;

void cacheRecordTo(const Forecast_record_type& src, WeatherRecordCache& dst) {
    memset(&dst, 0, sizeof(dst));
    dst.Dt = src.Dt;
    dst.lat = src.lat;
    dst.lon = src.lon;
    dst.Temperature = src.Temperature;
    dst.FeelsLike = src.FeelsLike;
    dst.Humidity = src.Humidity;
    dst.DewPoint = src.DewPoint;
    dst.High = src.High;
    dst.Low = src.Low;
    dst.Winddir = src.Winddir;
    dst.Windspeed = src.Windspeed;
    dst.Rainfall = src.Rainfall;
    dst.Snowfall = src.Snowfall;
    dst.Pressure = src.Pressure;
    dst.Cloudcover = src.Cloudcover;
    dst.Visibility = src.Visibility;
    dst.Sunrise = src.Sunrise;
    dst.Sunset = src.Sunset;
    dst.Moonrise = src.Moonrise;
    dst.Moonset = src.Moonset;
    dst.Timezone = src.Timezone;
    dst.UVI = src.UVI;
    dst.PoP = src.PoP;
    dst.Precipitation = src.Precipitation;
    dst.IsDay = src.IsDay ? 1 : 0;
    dst.WeatherSource = src.WeatherSource;
    strlcpy(dst.Icon, src.Icon, sizeof(dst.Icon));
    strlcpy(dst.Trend, src.Trend, sizeof(dst.Trend));
}

void cacheRecordFrom(const WeatherRecordCache& src, Forecast_record_type& dst) {
    memset(&dst, 0, sizeof(dst));
    dst.Dt = src.Dt;
    dst.lat = src.lat;
    dst.lon = src.lon;
    dst.Temperature = src.Temperature;
    dst.FeelsLike = src.FeelsLike;
    dst.Humidity = src.Humidity;
    dst.DewPoint = src.DewPoint;
    dst.High = src.High;
    dst.Low = src.Low;
    dst.Winddir = src.Winddir;
    dst.Windspeed = src.Windspeed;
    dst.Rainfall = src.Rainfall;
    dst.Snowfall = src.Snowfall;
    dst.Pressure = src.Pressure;
    dst.Cloudcover = src.Cloudcover;
    dst.Visibility = src.Visibility;
    dst.Sunrise = src.Sunrise;
    dst.Sunset = src.Sunset;
    dst.Moonrise = src.Moonrise;
    dst.Moonset = src.Moonset;
    dst.Timezone = src.Timezone;
    dst.UVI = src.UVI;
    dst.PoP = src.PoP;
    dst.Precipitation = src.Precipitation;
    dst.IsDay = src.IsDay != 0;
    dst.WeatherSource = src.WeatherSource;
    strlcpy(dst.Icon, src.Icon, sizeof(dst.Icon));
    strlcpy(dst.Trend, src.Trend, sizeof(dst.Trend));
}

void saveWeatherCache() {
    cacheRecordTo(WxConditions[0], rtc_weather_cache.conditions[0]);
    for (int i = 0; i < max_readings; i++) cacheRecordTo(WxForecast[i], rtc_weather_cache.forecast[i]);
    for (int i = 0; i < max_dayly_readings; i++) cacheRecordTo(Daily[i], rtc_weather_cache.daily[i]);
}

void restoreWeatherCache() {
    cacheRecordFrom(rtc_weather_cache.conditions[0], WxConditions[0]);
    for (int i = 0; i < max_readings; i++) cacheRecordFrom(rtc_weather_cache.forecast[i], WxForecast[i]);
    for (int i = 0; i < max_dayly_readings; i++) cacheRecordFrom(rtc_weather_cache.daily[i], Daily[i]);
}

int32_t getLastWeatherUnix() {
    if (rtc_last_weather_time > 0) return rtc_last_weather_time;
    return WxConditions[0].Dt;
}

int32_t getWeatherReceivedUnix() {
    return rtc_weather_received_time;
}

// Корректное время: Datime по умолчанию (2000-01-01) и нулевой Unix не считаем.
static bool isValidClockDatime(const Datime& dt) {
    return dt.valid() && dt.year != 2000;
}

static bool readNtpClockDatime(Datime& out) {
    uint32_t u = NTP.getUnix();
    if (u < 1000000000UL) return false;
    out = Datime(u);
    return isValidClockDatime(out);
}

static bool readRtcClockDatime(Datime& out) {
    Datime dt = rtc.getTime();
    if (!isValidClockDatime(dt)) return false;
    if (dt.getUnix() < 1000000000UL) return false;
    out = dt;
    return true;
}

// Текущее время выбранного источника (NTP или RTC) с откатом на второй источник.
static bool getSelectedClockDatime(Datime& out) {
    if (settings.weather_time_from_ntp) {
        if (readNtpClockDatime(out)) return true;
        return readRtcClockDatime(out);
    }
    if (readRtcClockDatime(out)) return true;
    return readNtpClockDatime(out);
}

// Текущее время источника для режимов 0/1/2 (часы идут от выбранного источника).
static bool getCurrentClockDatime(Datime& out) {
    if (settings.internet_time == 0) return getSelectedClockDatime(out);
    if (settings.internet_time == 2) {
        if (readRtcClockDatime(out)) return true;
        return readNtpClockDatime(out);
    }
    if (readNtpClockDatime(out)) return true;
    return readRtcClockDatime(out);
}

// Время для определения день/вечер/ночь: в режимах 0/1/2 — текущее время
// выбранного источника в локальном представлении, в режиме 3 — время погоды от сервера.
static uint32_t getDayNightUnix() {
    if (settings.internet_time == 3) {
        int32_t last_weather = getLastWeatherUnix();
        return last_weather > 0 ? (uint32_t)last_weather : 0;
    }
    Datime dt;
    if (!getCurrentClockDatime(dt)) return 0;
    int32_t localUnix = (int32_t)dt.getUnix() + (int32_t)getStampZone() * 60;
    return localUnix > 0 ? (uint32_t)localUnix : 0;
}

int32_t getSelectedClockUnix() {
    Datime dt;
    if (!getSelectedClockDatime(dt)) return 0;
    uint32_t u = dt.getUnix();
    return u >= 1000000000UL ? (int32_t)u : 0;
}

void updt_time() {
    char day_output[60];

    Datime _time;
    if (settings.internet_time == 3) {
        int32_t last_weather = getLastWeatherUnix();
        if (last_weather > 0) {
            _time = Datime((uint32_t)last_weather);
        } else if (!readNtpClockDatime(_time)) {
            (void)readRtcClockDatime(_time);
        }
    } else {
        (void)getCurrentClockDatime(_time);
    }

    hour = _time.hour;
    minute = _time.minute;
    second = _time.second;
    day = _time.day;
    month = _time.month;
    year = _time.year;
    weekDay = _time.weekDay;
    unix = _time.getUnix();

    // DEBUG(SIMBOL_CUSTOM, "weekDay: ",  weekDay);
    // DEBUG(SIMBOL_CUSTOM, "weekDay: ",  weekday_D[weekDay]);
    // DEBUG(SIMBOL_CUSTOM, "weekDay: ",  weekday_D_short[weekDay]);
    // DEBUG(SIMBOL_CUSTOM, "weekDay: ",  weekday_D_shorty[weekDay]);
    // DEBUG(SIMBOL_CUSTOM, "----------------------------");
    // DEBUG(SIMBOL_CUSTOM, "month: ",  month);
    // DEBUG(SIMBOL_CUSTOM, "month: ",  month_M[month]);
    // DEBUG(SIMBOL_CUSTOM, "month: ",  month_M_short[month]);
    // DEBUG(SIMBOL_CUSTOM, "----------------------------");

    if (settings.internet_time == 3) {
        int32_t last_weather = getLastWeatherUnix();
        date_str = ConvertWeekDay(last_weather) + " " + ConvertDate_Full(last_weather);
        if (settings.seconds_on_clock)
            time_str = ConvertTime_HMS(last_weather);
        else
            time_str = ConvertTime_HM(last_weather);
    } else if (settings.internet_time == 0) {
        // В режиме времени получения погоды внутренние часы идут от выбранного
        // источника, а на экране показываем момент последнего получения прогноза.
        int32_t received = getWeatherReceivedUnix();
        if (received > 0) {
            Datime received_time((uint32_t)received);
            sprintf(day_output, "%s  %02u %s %04u", weekday_D[received_time.weekDay], received_time.day,
                    month_M[received_time.month], received_time.year);
            date_str = day_output;
            time_str = received_time.timeToString();
        } else {
            sprintf(day_output, "%s  %02u %s %04u", weekday_D[weekDay], day, month_M[month], year);
            date_str = day_output;
            time_str = _time.timeToString();
        }
    } else {
        sprintf(day_output, "%s  %02u %s %04u", weekday_D[weekDay], day, month_M[month], year);
        date_str = day_output;
        time_str = _time.timeToString();
    }

    // DEBUG(SIMBOL_INFO, "Time source: ", (_time.year != 1970 ? "NTP" : "RTC"));
    // DEBUG(SIMBOL_INFO, "Time: ", _time.timeToString() + " " + _time.dateToString());

    CurrentHour = hour;   // status.timeinfo.tm_hour;
    CurrentMin = minute;  // status.timeinfo.tm_min;
    CurrentSec = second;  // status.timeinfo.tm_sec;

    // DEBUG(SIMBOL_CUSTOM, "date_str: ", date_str);
    // DEBUG(SIMBOL_CUSTOM, "time_str: ", time_str);
}

//=========================================================================================//
// в нижний регистр
void toLower_Case(char* str) {
    for (int i = 0; str[i]; i++) {
        str[i] = tolower(str[i]);
    }
}

void toUpper_Case(char* data) {
    char temp = 0;                   // Переменная для временного хранения символов
    for (int i = 0; data[i]; i++) {  // Цикл по каждому символу строки data
        temp = data[i] & 0xFF;       // Извлечение младшего байта символа
        // определяем номер иконки
        if (temp == 0xD0) {         // Проверка на кириллический символ (первая часть) число 208
            i++;                    // Переход к следующему байту
            temp = data[i] & 0xFF;  // Извлечение  байта следующего
            if (temp >= 176) {
                data[i] -= 32;
            }

        } else if (temp == 0xD1) {  // Проверка на кириллический символ (вторая часть) число 209

            i++;                    // Переход к следующему байту
            temp = data[i] & 0xFF;  // Извлечение  байта следующего
            if (temp == 145) {
                data[i - 1] = 208;  // буква е если ё
                data[i] = 149;
            } else {
                // маленькие буквы начиная с р
                if (temp >= 128 && temp <= 143) {
                    data[i - 1] = 208;
                    data[i] += 32;
                }

                // temp = ((unsigned int)data[i] - 0x80) & 0xFF; // Корректировка значения для остальных символов
            }
        } else {                             // не русские символы
            if (temp >= 48 && temp <= 57) {  // это цифры

            } else {
                data[i] = tolower(data[i]);
            }
        }
    }
}

#define SPACE_TO_NONE 0        // удаляем все пробелы
#define SPACE_TO_MINUS 1       // удаляем в начале конце а в середине меняем на -
#define SPACE_TO_UNDERSCORE 2  // удаляем в начале конце а в середине меняем на _
#define SPACE_TO_DOT 3         // удаляем в начале конце а в середине меняем на .
#define SPACE_TO_SLASH 4       // удаляем в начале а в конце и середине меняем на /
#define SPACE_START_END 5      // удаляем в начале конце а в середине оставляем
// убрать пробелы и заменить их на нужные символы
// replaceSpaces("", SPACE_TO_DOT);
void replaceSpaces(char* str, uint8_t space) {
    int start = 0;
    int end = strlen(str) - 1;
    while (str[start] == ' ') start++;
    while (str[end] == ' ') end--;

    // Пробелы в середине строки
    int j = 0;
    for (int i = start; i <= end; i++) {
        if (str[i] == ' ') {
            switch (space) {
                case SPACE_TO_NONE:
                    // Не записываем пробелы в новую строку
                    break;
                case SPACE_TO_MINUS:
                    str[j++] = '-';
                    break;
                case SPACE_TO_UNDERSCORE:
                    str[j++] = '_';
                    break;
                case SPACE_TO_DOT:
                    str[j++] = '.';
                    break;
                case SPACE_TO_SLASH:
                    str[j++] = '/';
                    break;
                case SPACE_START_END:
                    str[j++] = ' ';
                    break;
            }
        } else {
            str[j++] = str[i];
        }
    }

    if (space == SPACE_TO_SLASH && str[j - 1] != '/') {
        str[j++] = '/';  // Добавляем / в конце строки, если его нет
    }

    str[j] = '\0';  // Завершаем строку нулевым символом
}
//=========================================================================================//

// делей с вызовом count()
void wait_disp(uint16_t _delay) {
    unsigned long previousDelay = millis();  // записываем текущее время
    while (1) {
        count();
        if (exit_flag) return;

        EXIT();                                 // если не надо дожидаться
        unsigned long currentDelay = millis();  // Текущее время в миллисекундах
        if (currentDelay - previousDelay >= (unsigned long)_delay) {
            previousDelay = currentDelay;  // Сохранить текущее время
            break;
        }
    }

    count();
}

//=========================================================================================//
volatile uint8_t lastWifiDisconnectReason = 0;
volatile uint32_t wifiDisconnectEventCount = 0;

void onWifiNetworkEvent(arduino_event_id_t event, arduino_event_info_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        uint8_t reason = info.wifi_sta_disconnected.reason;
        // WiFi.disconnect() перед новой попыткой сам генерирует STA_LEAVING.
        // Это событие приходит асинхронно и иначе обрывает только что начатую попытку.
        if (reason == WIFI_REASON_STA_LEAVING) return;
        lastWifiDisconnectReason = reason;
        wifiDisconnectEventCount++;
    }
}

/* class WiFiConnector {
   private:
    const int16_t ATTEMPT_DELAY = 500;                   // ms
    const unsigned long CHECK_INTERVAL = 5 * 60 * 1000;  // 5 минут в миллисекундах
    const uint8_t CONNECT_RETRIES = 3;                   // попыток подключения к одной сети
    const uint8_t SCAN_RETRIES = 4;                      // попыток сканирования сетей
    unsigned long lastCheckTime = 0;
    bool isAPMode = false;
    bool eventCallbackRegistered = false;
    bool tickActive = false;
    bool reconnectEvent = false;
    String current_ssid;

    int8_t wifiError = -2;        // -2 - небыыло действий | -1 - подключение | 0 - ок | 1 - нет такой сети | 2 - не тот пароль | 3 - режим станции всегда
    int8_t wifiReservError = -2;  // -2 - небыыло действий | -1 - подключение | 0 - ок | 1 - нет такой сети | 2 - не тот пароль | 3 - режим станции всегда

    bool wifiEnabled = true;                      // глобальный флаг — Wi-Fi включён?
    unsigned long wifiDisableTimeoutMinutes = 0;  // 0 = не отключать по таймеру
    unsigned long lastActivityTime = 0;           // время последней "активности"
    bool timeoutCounting = false;                 // таймер запущен?

    const char* wifiStatusText(wl_status_t status) {
        switch (status) {
            case WL_IDLE_STATUS: return "WL_IDLE_STATUS";
            case WL_NO_SSID_AVAIL: return "WL_NO_SSID_AVAIL";
            case WL_CONNECTED: return "WL_CONNECTED";
            case WL_CONNECT_FAILED: return "WL_CONNECT_FAILED";
            case WL_CONNECTION_LOST: return "WL_CONNECTION_LOST";
            case WL_DISCONNECTED: return "WL_DISCONNECTED";
            default: return "WL_UNKNOWN";
        }
    }

    String scanErrorText(int16_t n) {
        switch (n) {
            case WIFI_SCAN_FAILED: return "не удалось выполнить сканирование (WIFI_SCAN_FAILED)";
            case WIFI_SCAN_RUNNING: return "сканирование ещё выполняется (WIFI_SCAN_RUNNING)";
            default: return "неизвестная ошибка сканирования";
        }
    }

    const char* authModeText(wifi_auth_mode_t mode) {
        switch (mode) {
            case WIFI_AUTH_OPEN: return "OPEN";
            case WIFI_AUTH_WEP: return "WEP";
            case WIFI_AUTH_WPA_PSK: return "WPA_PSK";
            case WIFI_AUTH_WPA2_PSK: return "WPA2_PSK";
            case WIFI_AUTH_WPA_WPA2_PSK: return "WPA_WPA2_PSK";
            case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2_ENTERPRISE";
            case WIFI_AUTH_WPA3_PSK: return "WPA3_PSK";
            case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2_WPA3_PSK";
            case WIFI_AUTH_WAPI_PSK: return "WAPI_PSK";
            default: return "UNKNOWN";
        }
    }

    void prepareStaForScanAndConnect() {
        // Энергосбережение Wi-Fi на ESP32 ухудшает стабильность сканирования
        // и подключения на части плат.
        WiFi.setSleep(false);
        // Полный скан всех каналов при подключении надёжнее FAST_SCAN:
        // драйвер не остановится на первом попавшемся канале/сети.
        WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
        WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
        // Разрешаем WPA/WPA2/WPA3 (по умолчанию порог — только WPA2+).
        WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);
    }

    String disconnectReasonText(uint8_t reason) {
        if (reason == 0) return "нет данных";
        return String((int)reason) + " " + String(WiFi.disconnectReasonName((wifi_err_reason_t)reason));
    }

    // Точно определить неверный пароль можно только по ошибке аутентификации.
    // Таймаут рукопожатия может быть вызван и слабым сигналом, поэтому к нему
    // относится как к ошибке подключения и пробуем ещё раз.
    bool isPasswordError(uint8_t reason) {
        return reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_802_1X_AUTH_FAILED;
    }

    bool isNetworkNotFound(wl_status_t status, uint8_t reason) {
        return status == WL_NO_SSID_AVAIL || reason == WIFI_REASON_NO_AP_FOUND;
    }

    void ensureEventCallback() {
        if (eventCallbackRegistered) return;
        WiFi.onEvent(static_cast<WiFiEventFuncCb>(onWifiNetworkEvent), ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
        eventCallbackRegistered = true;
    }

    struct ScanTargets {
        bool primaryFound = false;
        bool reserveFound = false;
        int16_t lastNetworkCount = 0;
        int32_t primaryChannel = 0;
        int32_t reserveChannel = 0;
        int32_t primaryRssi = -127;
        int32_t reserveRssi = -127;
        uint8_t primaryBssid[6] = {0};
        uint8_t reserveBssid[6] = {0};
    };

    ScanTargets scanConfiguredNetworks() {
        ScanTargets result;
        for (uint8_t attempt = 1; attempt <= SCAN_RETRIES; attempt++) {
            // Обычно активный скан, но одна попытка пассивная: если радио
            // нестабильно передаёт probe-запросы, пассивный приём маяков
            // чаще находит сеть.
            bool passive = (attempt == 3);
            DEBUG(SIMBOL_INFO, "[WIFI] Сканируем сети (попытка " + String(attempt) + "/" + String(SCAN_RETRIES) + (passive ? ", пассивный скан)" : ", активный скан)"));
            int16_t n = WiFi.scanNetworks(false, true, passive, 300);
            result.lastNetworkCount = n;

            if (n > 0) {
                DEBUG(SIMBOL_INFO, "[WIFI] Найдено сетей: ", n);
                for (int16_t i = 0; i < n; i++) {
                    String foundSSID = WiFi.SSID(i);
                    int32_t rssi = WiFi.RSSI(i);
                    int32_t channel = WiFi.channel(i);
                    wifi_auth_mode_t auth = WiFi.encryptionType(i);
                    uint8_t bssid[6] = {0};
                    WiFi.BSSID(i, bssid);
                    DEBUG(SIMBOL_INFO, "[WIFI]   [" + String(i) + "] SSID: " + foundSSID + " | RSSI: " + String(rssi) + " dBm | Канал: " + String(channel) + " | BSSID: " + WiFi.BSSIDstr(i));

                    if (settings.ssid[0] && foundSSID == settings.ssid &&
                        (!result.primaryFound || rssi > result.primaryRssi)) {
                        result.primaryFound = true;
                        result.primaryRssi = rssi;
                        result.primaryChannel = channel;
                        memcpy(result.primaryBssid, bssid, 6);
                        DEBUG(SIMBOL_INFO, "[WIFI] Основная сеть найдена, канал: " + String(channel) + ", сигнал: " + String(rssi) + " dBm, защита: ", authModeText(auth));
                    }
                    if (settings.ssid_reserv[0] && foundSSID == settings.ssid_reserv &&
                        (!result.reserveFound || rssi > result.reserveRssi)) {
                        result.reserveFound = true;
                        result.reserveRssi = rssi;
                        result.reserveChannel = channel;
                        memcpy(result.reserveBssid, bssid, 6);
                        DEBUG(SIMBOL_INFO, "[WIFI] Резервная сеть найдена, канал: " + String(channel) + ", сигнал: " + String(rssi) + " dBm, защита: ", authModeText(auth));
                    }
                }
                WiFi.scanDelete();

                if (result.primaryFound || result.reserveFound) {
                    return result;
                }

                // Список сетей получен, но нужных сетей в нём нет. Повторять скан
                // не будем — ниже всё равно пробуем подключиться напрямую.
                DEBUG(SIMBOL_WAR, "[WIFI] Нужных сетей в списке нет — пробуем подключиться напрямую");
                return result;
            }

            WiFi.scanDelete();
            if (n == 0) {
                DEBUG(SIMBOL_ERR, "[WIFI] Сети не найдены (n = 0)");
            } else {
                DEBUG(SIMBOL_ERR, "[WIFI] Ошибка сканирования: ", scanErrorText(n) + " (n = " + String(n) + ")");
            }
            DEBUG(SIMBOL_ERR, "[WIFI]   Режим WiFi (WiFi.getMode()): ", String(WiFi.getMode()));
            DEBUG(SIMBOL_ERR, "[WIFI]   Статус WiFi (WiFi.status()): ", String(WiFi.status()));
            DEBUG(SIMBOL_ERR, "[WIFI]   IP STA: " + WiFi.localIP().toString() + " | IP AP: " + WiFi.softAPIP().toString());

            if (attempt < SCAN_RETRIES) delay(500);
        }
        return result;
    }

    bool connectConfiguredNetworks() {
        prepareStaForScanAndConnect();
        ScanTargets scan = scanConfiguredNetworks();

        const bool primaryConfigured = settings.ssid[0] != '\0';
        const bool reserveConfigured = settings.ssid_reserv[0] != '\0';

        // Порядок берём из настроек, но если скан нашёл только одну сеть —
        // начинаем с неё.
        bool primaryFirst = !settings.switchWifi;
        if (primaryConfigured && !reserveConfigured) {
            primaryFirst = true;
        } else if (!primaryConfigured && reserveConfigured) {
            primaryFirst = false;
        } else if (scan.primaryFound && !scan.reserveFound) {
            primaryFirst = true;
        } else if (!scan.primaryFound && scan.reserveFound) {
            primaryFirst = false;
        }

        if (scan.lastNetworkCount <= 0) {
            DEBUG(SIMBOL_WAR, "[WIFI] Скан не дал списка сетей (n = " + String(scan.lastNetworkCount) + ") — пробуем обе сети напрямую");
        }

        DEBUG(SIMBOL_INFO, "[WIFI] Пробуем сети по порядку: ", primaryFirst ? "основная → резервная" : "резервная → основная");

        bool connected = false;
        if (primaryFirst) {
            if (primaryConfigured) connected = tryConnect(settings.ssid, settings.password, false, scan.primaryFound, scan.primaryChannel, scan.primaryBssid);
            if (!connected && reserveConfigured) connected = tryConnect(settings.ssid_reserv, settings.password_reserv, true, scan.reserveFound, scan.reserveChannel, scan.reserveBssid);
        } else {
            if (reserveConfigured) connected = tryConnect(settings.ssid_reserv, settings.password_reserv, true, scan.reserveFound, scan.reserveChannel, scan.reserveBssid);
            if (!connected && primaryConfigured) connected = tryConnect(settings.ssid, settings.password, false, scan.primaryFound, scan.primaryChannel, scan.primaryBssid);
        }

        if (!primaryConfigured && !reserveConfigured) {
            setError(WIFI_ERR_SSID);
            setReservError(WIFI_ERR_SSID);
        }

        return connected;
    }

    bool tryConnect(const char* ssid, const char* password, bool reserv = false, bool scanned = false, int32_t scannedChannel = 0, const uint8_t* scannedBssid = nullptr) {
        DEBUG(SIMBOL_INFO, "[WIFI] Пытаемся подключиться к сети: ", ssid);
        reserv ? setReservError(WIFI_ERR_CONNECTION) : setError(WIFI_ERR_CONNECTION);
        current_ssid = ssid;

        bool connected = false;
        wl_status_t lastStatus = WL_DISCONNECTED;
        uint8_t lastReason = 0;

        for (uint8_t attempt = 1; attempt <= CONNECT_RETRIES && !connected; attempt++) {
            if (attempt > 1) {
                DEBUG(SIMBOL_INFO, "[WIFI] Повторная попытка подключения (" + String(attempt) + "/" + String(CONNECT_RETRIES) + ") к сети: ", ssid);
            }

            // Не вызываем WiFi.disconnect() перед WiFi.begin(): после сканирования STA уже
            // свободна, а лишний disconnect создаёт STA_LEAVING и запускает внутренний
            // auto-reconnect Arduino, который гоняется с нашей попыткой подключения.
            lastWifiDisconnectReason = 0;
            uint32_t eventMark = wifiDisconnectEventCount;

            // Если сеть только что нашёл скан, первые попытки подключаемся
            // адресно по каналу и BSSID из скана — драйверу не нужно заново
            // искать AP по всем каналам (на этом этапе и бывал NO_AP_FOUND).
            // Последняя попытка обычная, на случай смены канала/BSSID роутера.
            if (scanned && scannedChannel > 0 && scannedBssid != nullptr && attempt < CONNECT_RETRIES) {
                DEBUG(SIMBOL_INFO, "[WIFI] Подключаемся по данным скана: канал ", String(scannedChannel));
                WiFi.begin(ssid, password, scannedChannel, scannedBssid);
            } else {
                WiFi.begin(ssid, password);
            }

            int16_t attempts = 0;
            while (WiFi.status() != WL_CONNECTED && attempts < MAX_ATTEMPTS) {
                if (wifiDisconnectEventCount != eventMark) break;
                wait_disp(ATTEMPT_DELAY);
                attempts++;
            }

            lastStatus = WiFi.status();
            // Даём обработчику событий WiFi записать причину отключения
            for (uint8_t i = 0; i < 20 && lastStatus != WL_CONNECTED && wifiDisconnectEventCount == eventMark; i++) {
                delay(5);
            }
            if (wifiDisconnectEventCount != eventMark) delay(5);
            lastStatus = WiFi.status();
            lastReason = lastWifiDisconnectReason;

            if (lastStatus == WL_CONNECTED) {
                connected = true;
                break;
            }

            DEBUG(SIMBOL_ERR, "[WIFI] Попытка " + String(attempt) + "/" + String(CONNECT_RETRIES) +
                                 " подключиться к сети " + String(ssid) + " не удалась: статус " +
                                 String((int)lastStatus) + " (" + wifiStatusText(lastStatus) + "), причина " +
                                 disconnectReasonText(lastReason));

            // Пароль точно неверный — повторять бессмысленно, идём к другой сети
            if (isPasswordError(lastReason)) break;
            // Если скан сеть не видел, повторять NO_AP_FOUND бессмысленно.
            // Если скан её находил, даём ещё попытки — подключение бывает нестабильным.
            if (isNetworkNotFound(lastStatus, lastReason) && !scanned) break;

            WiFi.disconnect(false, false);
            wait_disp(ATTEMPT_DELAY);
        }

        if (connected) {
            DEBUG(SIMBOL_WAR, "[WIFI] Успешно подключились к сети: ", ssid);
            DEBUG(SIMBOL_INFO, "[WIFI] Выданный IP : http://", WiFi.localIP().toString());

            sett.reload();
            if (reserv) {
                connectionAttempts = 0;
                setReservError(WIFI_ERR_OK);
                setError(WIFI_ERR_WAIT);
            } else {
                connectionAttempts = 0;
                setError(WIFI_ERR_OK);
                setReservError(WIFI_ERR_WAIT);
            }

            return true;
        }

        int8_t err = WIFI_ERR_CONNECT_FAILED;
        if (isPasswordError(lastReason)) {
            err = WIFI_ERR_PASSSWORD;
        } else if (isNetworkNotFound(lastStatus, lastReason)) {
            err = WIFI_ERR_SSID;
        }

        if (err == WIFI_ERR_PASSSWORD) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — неверный пароль (" + disconnectReasonText(lastReason) + ")");
        } else if (err == WIFI_ERR_SSID) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — сеть не найдена (" + disconnectReasonText(lastReason) + ")");
        } else {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — ошибка подключения (статус " +
                                                                                String((int)lastStatus) + " " + wifiStatusText(lastStatus) +
                                                                                ", причина " + disconnectReasonText(lastReason) + ")");
        }

        WiFi.disconnect(false, false);
        delay(100);  // даём драйверу завершить disconnect перед попыткой следующей сети
        reserv ? setReservError(err) : setError(err);
        sett.reload();
        return false;
    }

    String generateUniqueSSID(const char* baseSSID) {
        String newSSID = baseSSID;
        int16_t suffix = 1;
        int16_t n = WiFi.scanNetworks();

        while (true) {
            bool ssidExists = false;
            for (int16_t i = 0; i < n; i++) {
                if (WiFi.SSID(i) == newSSID) {
                    ssidExists = true;
                    break;
                }
            }
            if (!ssidExists) {
                break;
            }
            newSSID = String(baseSSID) + "_" + String(suffix);
            suffix++;
        }
        if (newSSID.length() > 32) {
            newSSID = newSSID.substring(0, 32);  // Обрезаем до 32 символов
            DEBUG(SIMBOL_ERR, "[WIFI] Имя SSID обрезано до 32 символов: ", newSSID);
        }
        if (newSSID != baseSSID) DEBUG(SIMBOL_ERR, "[WIFI] Конфликт имени точки доступа! Сгенерировано уникальное имя: ", newSSID);

        return newSSID;
    }

   public:
    // назначеное доменное имя
    String hostName;
    enum APMode {
        NEVER = 0,              // Никогда не запускать точку доступа
        AP_NO_PASS = 1,         // Точка доступа без пароля при неудачном подключении
        AP_PASS = 2,            // Точка доступа с паролем при неудачном подключении
        ALWAYS_AP_NO_PASS = 3,  // Всегда точка доступа без пароля
        ALWAYS_AP_PASS = 4      // Всегда точка доступа с паролем
    };
    enum WiFiErr {
        WIFI_ERR_OFF = -3,         // отключено
        WIFI_ERR_WAIT = -2,        // небыло дествий  ---
        WIFI_ERR_CONNECTION = -1,  // подключение
        WIFI_ERR_OK = 0,           // подключено
        WIFI_ERR_SSID = 1,         // нет такой сети
        WIFI_ERR_PASSSWORD = 2,    // не тот пароль
        WIFI_ERR_AP_ALWAYS = 3,    // режим станции всегда
        WIFI_ERR_CONNECT_FAILED = 4  // ошибка подключения (не пароль и не отсутствие сети)
    };

    WiFiConnector() {}  // Конструктор

    void begin() {
        setError(WIFI_ERR_CONNECTION);
        setReservError(WIFI_ERR_CONNECTION);
        // Если ALWAYS_AP_*, сразу запускаем точку доступа
        if (settings.ap == ALWAYS_AP_NO_PASS || settings.ap == ALWAYS_AP_PASS) {
            DEBUG(SIMBOL_WAR, "[WIFI] Всегда запускаем в режиме точки доступа");
            startAP();
            // menu.refresh();
            // drawSettings();
            if (settings.switchWifi) {
                setReservError(WIFI_ERR_AP_ALWAYS);
                setError(WIFI_ERR_WAIT);
            } else {
                setError(WIFI_ERR_AP_ALWAYS);
                setReservError(WIFI_ERR_WAIT);
            }

            return;
        }

        DEBUG("[WIFI] Устанавливаем режим станции");
        WiFi.mode(WIFI_STA);
        prepareStaForScanAndConnect();
        delay(300);  // даём STA-радио стабилизироваться после включения
        ensureEventCallback();

        // Сканируем обе сети за один проход и пробуем подключиться по порядку.
        if (connectConfiguredNetworks()) {
            return;
        }

        // Если не подключились и AP не NEVER, запускаем точку доступа
        if (settings.ap != NEVER) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сетям, запускаем точку доступа");
            startAP();
        } else {
            DEBUG(SIMBOL_ERR, "[WIFI] Подключение не удалось, точка доступа запрещена в настройках (NEVER)");
        }
    }

    int16_t connectionAttempts = 0;
    const int16_t MAX_ATTEMPTS = 20;

    //- -1 - подключение
    //- 0 - ок |
    //- 1 - нет такой сети |
    //- 2 - не тот пароль |
    //- 3 - режим станции всегда |
    void setError(int8_t wifi_error) {
        wifiError = wifi_error;
        sett.reload();
    }
    //- -1 - подключение
    //- 0 - ок |
    //- 1 - нет такой сети |
    //- 2 - не тот пароль |
    //- 3 - режим станции всегда |
    int8_t getError() {
        return wifiError;
    }

    String getErrorStr() {
        switch (getError()) {
            case -3:
                return "выключено";
                break;
            case -2:
                return "---";
                break;
            case -1:
                return "подключение...";
                break;

            case 0:
                return "подключено";
                break;

            case 1:
                return "сеть не найдена";
                break;

            case 2:
                return "неверный пароль";
                break;

            case 3:
                return "всегда точка доступа";
                break;

            case 4:
                return "ошибка подключения";
                break;

            default:
                return "критическая ошибка";
                break;
        }
    }

    //- -1 - подключение
    //- 0 - ок |
    //- 1 - нет такой сети |
    //- 2 - не тот пароль |
    //- 3 - режим станции всегда |
    void setReservError(int8_t wifi_error) {
        wifiReservError = wifi_error;
        sett.reload();
    }
    //- -1 - подключение
    //- 0 - ок |
    //- 1 - нет такой сети |
    //- 2 - не тот пароль |
    //- 3 - режим станции всегда |
    int8_t getReservError() {
        return wifiReservError;
    }

    String getReservErrorStr() {
        switch (getReservError()) {
            case -3:
                return "выключено";
                break;
            case -2:
                return "---";
                break;

            case -1:
                return "подключение...";
                break;

            case 0:
                return "подключено";
                break;

            case 1:
                return "сеть не найдена";
                break;

            case 2:
                return "неверный пароль";
                break;

            case 3:
                return "всегда точка доступа";
                break;

            case 4:
                return "ошибка подключения";
                break;

            default:
                return "критическая ошибка";
                break;
        }
    }

    // Забирает флаг успешного переподключения из AP-режима (вызывается из count()).
    bool consumeReconnectEvent() {
        if (!reconnectEvent) return false;
        reconnectEvent = false;
        return true;
    }

    void tick() {
        if (!wifiEnabled || tickActive) return;
        tickActive = true;

        if (settings.sleep && timeoutCounting && wifiDisableTimeoutMinutes > 0) {
            unsigned long now = millis();
            unsigned long elapsed_ms = now - lastActivityTime;
            unsigned long timeout_ms = wifiDisableTimeoutMinutes * 60UL * 1000UL;

            if (elapsed_ms >= timeout_ms) {
                DEBUG(SIMBOL_WAR, "[WIFI] Таймаут " + String(wifiDisableTimeoutMinutes) + " мин истёк → Уходим в сон!");
                tickActive = false;
                disableWiFi();
                BeginSleep();
                return;
            }
        }

        // Проверяем только если в режиме точки доступа и не ALWAYS_AP_*
        if (isAPMode && settings.ap != ALWAYS_AP_NO_PASS && settings.ap != ALWAYS_AP_PASS) {
            unsigned long currentTime = millis();
            if (currentTime - lastCheckTime >= CHECK_INTERVAL) {
                if (connectionAttempts >= MAX_ATTEMPTS) {
                    DEBUG(SIMBOL_ERR, "[WIFI] Закончились попытки подключения (" + String(MAX_ATTEMPTS) + "). Для сброса - нажмите кнопку \"подключиться\" ");
                    lastCheckTime = currentTime;
                    tickActive = false;
                    return;
                }

                DEBUG(SIMBOL_INFO, "[WIFI] Периодическая проверка доступности сетей");
                bool reconnected = connectConfiguredNetworks();

                if (reconnected) {
                    isAPMode = false;
                    WiFi.mode(WIFI_STA);
                    reconnectEvent = true;
                    DEBUG(SIMBOL_WAR, "[WIFI] Переподключение успешно, возвращаемся в режим станции");
                    lastCheckTime = currentTime;
                    tickActive = false;
                    return;
                }

                connectionAttempts++;
                DEBUG(SIMBOL_INFO, "[WIFI] Попытка подключения: ", connectionAttempts);
                lastCheckTime = currentTime;
            }
        }

        tickActive = false;
    }

    bool isConnected() {
        bool connected = WiFi.status() == WL_CONNECTED;
        if (connected) {
        } else {
        }
        return connected;
    }

    bool isAccessPoint() {
        if (isAPMode) {
            // DEBUG(SIMBOL_INFO, "[WIFI] Часы работают в режиме точки доступа");
        }
        return isAPMode;
    }

    bool isInAPMode() {
        wifi_mode_t mode = WiFi.getMode();
        if (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) {
            return WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
        }
        return false;
    }

    bool findDeviceByMDNS(const char* hostname) {
        // Проверяем, работает ли устройство в режиме точки доступа
        if (isAPMode) return false;  // В режиме AP не проверяем mDNS

        // Проверяем, подключены ли к Wi-Fi в режиме станции
        if (WiFi.status() != WL_CONNECTED) {
            DEBUG(SIMBOL_ERR, "[mDNS] Не подключены к Wi-Fi, невозможно выполнить mDNS-запрос");
            return false;
        }

        // Инициализируем mDNS с временным именем
        if (!MDNS.begin("temp-check")) {
            DEBUG(SIMBOL_ERR, "[mDNS] Ошибка инициализации mDNS");
            return false;
        }

        // Отправляем mDNS-запрос для поиска hostname.local
        int n = MDNS.queryService(hostname, "local");
        MDNS.end();  // Завершаем mDNS после запроса

        if (n > 0) {
            DEBUG(SIMBOL_ERR, "[mDNS] Конфликт имени mDNS!");
            DEBUG(SIMBOL_ERR, "[mDNS] Устройство с именем ", String(hostname) + ".local уже существует");
            return true;  // Устройство с таким именем существует
        } else {
            // DEBUG(SIMBOL_INFO, "[mDNS] Устройство с именем ", String(hostname) + ".local не найдено");
            return false;  // Имя свободно
        }
    }

    String generateUniqueMDNSName(const char* baseName) {
        // Пропускаем генерацию mDNS имени в режиме точки доступа
        hostName = baseName;
        if (isAPMode) return String(baseName);  // Возвращаем имя без изменений

        String newName = baseName;
        int16_t suffix = 1;

        while (findDeviceByMDNS(newName.c_str())) {
            newName = String(baseName) + "-" + String(suffix);
            suffix++;
        }

        if (newName != baseName) {
            DEBUG(SIMBOL_ERR, "[mDNS] Сгенерировано уникальное имя: ", newName + ".local");
            DEBUG(SIMBOL_ERR, "[mDNS] Назначьте новое имя в настройках имени точки доступа!");
        }
        DEBUG(SIMBOL_INFO, "[mDNS] Часы доступны по адресу: http://", newName + ".local");

        hostName = newName;
        return newName;
    }

    String getSsid() {
        return current_ssid;
    }

    void startAP() {
        DEBUG(SIMBOL_WAR, "[WIFI] Запускаем точку доступа: ", settings.ssid_ap);

        WiFi.mode(WIFI_AP);
        String uniqueSSID = generateUniqueSSID(settings.ssid_ap);

        if (settings.ap == AP_NO_PASS || settings.ap == ALWAYS_AP_NO_PASS) {
            WiFi.softAP(uniqueSSID.c_str());
            DEBUG(SIMBOL_ERR, "[WIFI] Точка доступа запущена без пароля, ip: ", WiFi.softAPIP().toString().c_str());
        } else {
            // WiFi.softAP(uniqueSSID.c_str(), settings.pass_ap);
            WiFi.softAP(uniqueSSID.c_str(), settings.pass_ap, 1, 0, 2);  // канал 1, не скрытая, макс 2 клиента
            DEBUG(SIMBOL_INFO, "[WIFI] Точка доступа запущена с паролем, ip: ", WiFi.softAPIP().toString().c_str());
        }
        isAPMode = true;
        current_ssid = uniqueSSID;
    }

    void startAP(bool pass) {
        DEBUG(SIMBOL_WAR, "[WIFI] Запускаем точку доступа: ", settings.ssid_ap);

        WiFi.mode(WIFI_AP);
        String uniqueSSID = generateUniqueSSID(settings.ssid_ap);

        if (!pass) {
            WiFi.softAP(uniqueSSID.c_str());
            DEBUG(SIMBOL_ERR, "[WIFI] Точка доступа запущена без пароля, ip: ", WiFi.softAPIP().toString().c_str());
        } else {
            // WiFi.softAP(uniqueSSID.c_str(), settings.pass_ap);
            WiFi.softAP(uniqueSSID.c_str(), settings.pass_ap, 1, 0, 2);  // канал 1, не скрытая, макс 2 клиента
            DEBUG(SIMBOL_INFO, "[WIFI] Точка доступа запущена с паролем, ip: ", WiFi.softAPIP().toString().c_str());
        }
        isAPMode = true;
        current_ssid = uniqueSSID;
    }

    // Выключить Wi-Fi полностью (вызывается вручную)
    void disableWiFi() {
        if (!wifiEnabled) return;

        DEBUG(SIMBOL_WAR, "[WIFI] Принудительное отключение Wi-Fi");

        if (isAPMode) {
            WiFi.softAPdisconnect(true);
            isAPMode = false;
        }
        WiFi.disconnect(true);  // true = выключить WiFi полностью
        WiFi.mode(WIFI_OFF);

        wifiEnabled = false;
        timeoutCounting = false;

        setError(WIFI_ERR_OFF);
        setReservError(WIFI_ERR_OFF);

        // menu.refresh();  // если есть
        // drawSettings();
        sett.reload();
    }

    // Включить Wi-Fi заново (если был выключен)
    void enableWiFi() {
        if (wifiEnabled) return;

        DEBUG(SIMBOL_INFO, "[WIFI] Wi-Fi включается заново");
        wifiEnabled = true;
        lastActivityTime = millis();
        timeoutCounting = (wifiDisableTimeoutMinutes > 0);

        // Перезапускаем логику подключения
        begin();
    }

    // Установить таймаут автоотключения (в минутах)
    // 0 = отключить таймер автоотключения
    void setAutoDisableTimeout(uint32_t minutes) {
        wifiDisableTimeoutMinutes = minutes;

        if (minutes == 0) {
            DEBUG(SIMBOL_INFO, "[WIFI] Таймаут автоотключения отключён");
            timeoutCounting = false;
        } else {
            if (settings.sleep) DEBUG(SIMBOL_INFO, "[WIFI] Установлен таймаут автоотключения: ", minutes, " мин");
            lastActivityTime = millis();
            timeoutCounting = true;
        }

        sett.reload();  // если нужно сохранить в настройки
    }

    // Получить текущий таймаут в минутах
    uint32_t getAutoDisableTimeout() const {
        return wifiDisableTimeoutMinutes;
    }

    // Сбросить/продлить таймер активности (вызывать при действиях пользователя)
    void resetActivityTimer() {
        if (wifiDisableTimeoutMinutes > 0 && wifiEnabled) {
            lastActivityTime = millis();
            timeoutCounting = true;
        }
    }

} wifi; */
//=========================================================================================//

class WiFiConnector {
   public:
    // назначенное доменное имя
    String hostName;

    enum APMode {
        NEVER = 0,              // Никогда не запускать точку доступа
        AP_NO_PASS = 1,         // Точка доступа без пароля при неудачном подключении
        AP_PASS = 2,            // Точка доступа с паролем при неудачном подключении
        ALWAYS_AP_NO_PASS = 3,  // Всегда точка доступа без пароля
        ALWAYS_AP_PASS = 4      // Всегда точка доступа с паролем
    };
    enum WiFiErr {
        WIFI_ERR_OFF = -3,           // отключено
        WIFI_ERR_WAIT = -2,          // не было действий
        WIFI_ERR_CONNECTION = -1,    // подключение
        WIFI_ERR_OK = 0,             // подключено
        WIFI_ERR_SSID = 1,           // нет такой сети
        WIFI_ERR_PASSSWORD = 2,      // не тот пароль
        WIFI_ERR_AP_ALWAYS = 3,      // режим точки доступа всегда
        WIFI_ERR_CONNECT_FAILED = 4  // ошибка подключения (не пароль и не отсутствие сети)
    };

    // Число неудачных попыток подряд. Управляет паузой между попытками (не лимитом!).
    int16_t connectionAttempts = 0;
    // Сколько шагов по ATTEMPT_DELAY ждём одну попытку подключения (раньше ещё и лимит повторов).
    const int16_t MAX_ATTEMPTS = 20;

    // Результаты сканирования всех сетей для веб-интерфейса (см. scanAllNetworks()).
    struct ScannedNetwork {
        String ssid;
        String option;  // подпись для выпадающего списка (без ';' и переводов строк)
        int32_t rssi = -127;
        wifi_auth_mode_t auth = WIFI_AUTH_OPEN;
    };
    static const uint8_t MAX_SCANNED_NETWORKS = 32;
    ScannedNetwork scannedNetworks[MAX_SCANNED_NETWORKS];
    uint8_t scannedNetworkCount = 0;

   private:
    // ---------------- настройки ----------------
    const int16_t ATTEMPT_DELAY = 500;                     // мс, шаг ожидания подключения
    const uint8_t CONNECT_RETRIES = 3;                     // попыток подключения к одной сети
    const uint8_t SCAN_RETRIES = 4;                        // попыток сканирования сетей
    const uint8_t AP_CHANNEL = 6;                          // канал нашей точки (6: далеко от Zigbee 11 и 25)
    const unsigned long USER_IDLE_GRACE_MS = 30000UL;      // пауза после ухода пользователя
    const unsigned long LINK_LOST_GRACE_MS = 20000UL;      // даём ядру шанс само вернуть связь
    const unsigned long LINK_LOST_AP_DELAY_MS = 120000UL;  // через сколько без связи поднимать AP (режим станции)

    // ---------------- состояние ----------------
    bool isAPMode = false;  // логически «мы в режиме точки доступа» (true и во время попытки подключения)
    bool apWithPass = true;
    String apSsidCache;  // имя точки подбираем один раз (скан занимает секунды)
    String apBaseSsid;

    bool eventCallbackRegistered = false;
    bool tickActive = false;
    bool reconnectEvent = false;
    String current_ssid;

    unsigned long nextRetryAt = 0;
    unsigned long linkLostSince = 0;  // 0 = связь есть
    unsigned long lastUserActivity = 0;
    bool userEverSeen = false;
    bool forceRetry = false;
    bool busyLogged = false;
    volatile uint8_t ownDisconnectReason = 0;    // причина последнего отключения (свой обработчик события)
    volatile unsigned long ownDisconnectAt = 0;  // когда оно произошло (millis)

    int8_t wifiError = -2;
    int8_t wifiReservError = -2;

    bool wifiEnabled = true;                      // глобальный флаг: Wi-Fi включён?
    unsigned long wifiDisableTimeoutMinutes = 0;  // 0 = не отключать по таймеру
    unsigned long lastActivityTime = 0;
    bool timeoutCounting = false;

    // mDNS из Settings: домен и признаки того, что он запущен и временно остановлен.
    bool settingsMdnsActive = false;
    bool settingsMdnsSuspended = false;
    String settingsMdnsDomain;

    // Останавливаем mDNS перед операциями, которые уничтожают esp_netif
    // (WiFi.mode(WIFI_OFF), softAPdisconnect(true) в AP-only): иначе задача mDNS
    // продолжает работать с указателем на уже удалённый netif.
    void stopSettingsMdns() {
        if (!settingsMdnsActive || settingsMdnsSuspended) return;
        MDNS.end();
        settingsMdnsSuspended = true;
    }

    void restartSettingsMdns() {
        if (!settingsMdnsActive || !settingsMdnsSuspended) return;
        if (settingsMdnsDomain.isEmpty()) {
            settingsMdnsSuspended = false;
            return;
        }
        if (WiFi.getMode() == WIFI_MODE_NULL) return;
        settingsMdnsSuspended = false;
        if (!MDNS.begin(settingsMdnsDomain.c_str())) {
            DEBUG(SIMBOL_ERR, "[mDNS] Не удалось перезапустить mDNS");
        }
    }

    struct TickGuard {
        bool& flag;
        explicit TickGuard(bool& f) : flag(f) { flag = true; }
        ~TickGuard() { flag = false; }
    };

    static bool timeReached(unsigned long t) { return (long)(millis() - t) >= 0; }

    // ---------------- тексты ----------------
    const char* wifiStatusText(wl_status_t status) {
        switch (status) {
            case WL_IDLE_STATUS:
                return "WL_IDLE_STATUS";
            case WL_NO_SSID_AVAIL:
                return "WL_NO_SSID_AVAIL";
            case WL_CONNECTED:
                return "WL_CONNECTED";
            case WL_CONNECT_FAILED:
                return "WL_CONNECT_FAILED";
            case WL_CONNECTION_LOST:
                return "WL_CONNECTION_LOST";
            case WL_DISCONNECTED:
                return "WL_DISCONNECTED";
            default:
                return "WL_UNKNOWN";
        }
    }

    String scanErrorText(int16_t n) {
        switch (n) {
            case WIFI_SCAN_FAILED:
                return "не удалось выполнить сканирование (WIFI_SCAN_FAILED)";
            case WIFI_SCAN_RUNNING:
                return "сканирование ещё выполняется (WIFI_SCAN_RUNNING)";
            default:
                return "неизвестная ошибка сканирования";
        }
    }

    // Подпись сети для выпадающего списка SelectTextTip. Разделители ';' и
    // переводы строк заменяем, чтобы не сломать разбор списка вариантов.
    static String scanOptionLabel(uint8_t index, const String& ssid, int32_t rssi) {
        String name;
        name.reserve(ssid.length());
        for (size_t i = 0; i < ssid.length(); i++) {
            char c = ssid[i];
            if (c == ';' || c == '\n' || c == '\r' || c == '[' || c == ']') c = ' ';
            name += c;
        }
        name.trim();
        String label;
        label.reserve(name.length() + 18);
        label += String(index + 1);
        label += ". ";
        label += name;
        label += " (";
        label += String(rssi);
        label += " dBm)";
        return label;
    }

    const char* authModeText(wifi_auth_mode_t mode) {
        switch (mode) {
            case WIFI_AUTH_OPEN:
                return "OPEN";
            case WIFI_AUTH_WEP:
                return "WEP";
            case WIFI_AUTH_WPA_PSK:
                return "WPA_PSK";
            case WIFI_AUTH_WPA2_PSK:
                return "WPA2_PSK";
            case WIFI_AUTH_WPA_WPA2_PSK:
                return "WPA_WPA2_PSK";
            case WIFI_AUTH_WPA2_ENTERPRISE:
                return "WPA2_ENTERPRISE";
            case WIFI_AUTH_WPA3_PSK:
                return "WPA3_PSK";
            case WIFI_AUTH_WPA2_WPA3_PSK:
                return "WPA2_WPA3_PSK";
            case WIFI_AUTH_WAPI_PSK:
                return "WAPI_PSK";
            default:
                return "UNKNOWN";
        }
    }

    String disconnectReasonText(uint8_t reason) {
        if (reason == 0) return "нет данных";
        return String((int)reason) + " " + String(WiFi.disconnectReasonName((wifi_err_reason_t)reason));
    }

    static String errorText(int8_t e) {
        switch (e) {
            case -3:
                return "выключено";
            case -2:
                return "---";
            case -1:
                return "подключение...";
            case 0:
                return "подключено";
            case 1:
                return "сеть не найдена";
            case 2:
                return "неверный пароль";
            case 3:
                return "всегда точка доступа";
            case 4:
                return "ошибка подключения";
            default:
                return "критическая ошибка";
        }
    }

    // ---------------- причины отказов ----------------
    // Точно определить неверный пароль можно только по ошибке аутентификации.
    // Таймаут рукопожатия может быть и из-за слабого сигнала, его считаем ошибкой подключения.
    bool isPasswordError(uint8_t reason) {
        return reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_802_1X_AUTH_FAILED;
    }

    bool isNetworkNotFound(wl_status_t status, uint8_t reason) {
        return status == WL_NO_SSID_AVAIL || reason == WIFI_REASON_NO_AP_FOUND;
    }

    void ensureEventCallback() {
        if (eventCallbackRegistered) return;
        WiFi.onEvent(static_cast<WiFiEventFuncCb>(onWifiNetworkEvent), ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
        WiFi.onEvent([this](arduino_event_id_t, arduino_event_info_t info) {
            ownDisconnectReason = info.wifi_sta_disconnected.reason;
            ownDisconnectAt = millis();
        },
                     ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
        eventCallbackRegistered = true;
    }

    void prepareStaForScanAndConnect() {
        // Энергосбережение Wi-Fi ухудшает стабильность сканирования и подключения.
        WiFi.setSleep(false);
        // Полный скан всех каналов надёжнее FAST_SCAN.
        WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
        WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
        WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);
    }

    // ---------------- присутствие пользователя ----------------
    // true, пока пользователь работает с устройством через его точку доступа/веб-интерфейс
    // (и ещё USER_IDLE_GRACE_MS после ухода).
    bool userBusy() {
        bool busy = sett.focused();
        if (isAPMode && (WiFi.getMode() & WIFI_MODE_AP) && WiFi.softAPgetStationNum() > 0) busy = true;
        if (busy) {
            lastUserActivity = millis();
            userEverSeen = true;
            return true;
        }
        return userEverSeen && (millis() - lastUserActivity < USER_IDLE_GRACE_MS);
    }

    // Пауза до следующей попытки: 15с, 30с, 1м, 2м, 5м (дальше всегда 5м).
    unsigned long retryDelayMs() const {
        static const unsigned long steps[] = {15000UL, 30000UL, 60000UL, 120000UL, 300000UL};
        const int16_t last = (int16_t)(sizeof(steps) / sizeof(steps[0])) - 1;
        int16_t i = connectionAttempts;
        if (i < 0) i = 0;
        if (i > last) i = last;
        return steps[i];
    }

    void markLinkLost() {
        linkLostSince = millis();
        if (linkLostSince == 0) linkLostSince = 1;
    }

    // ---------------- сканирование ----------------
    struct ScanTargets {
        bool primaryFound = false;
        bool reserveFound = false;
        int16_t lastNetworkCount = 0;
        int32_t primaryChannel = 0;
        int32_t reserveChannel = 0;
        int32_t primaryRssi = -127;
        int32_t reserveRssi = -127;
        uint8_t primaryBssid[6] = {0};
        uint8_t reserveBssid[6] = {0};
    };

    ScanTargets scanConfiguredNetworks() {
        ScanTargets result;
        for (uint8_t attempt = 1; attempt <= SCAN_RETRIES; attempt++) {
            // Обычно активный скан, но одна попытка пассивная: если радио
            // нестабильно передаёт probe-запросы, приём маяков чаще находит сеть.
            bool passive = (attempt == 3);
            DEBUG(SIMBOL_INFO, "[WIFI] Сканируем сети (попытка " + String(attempt) + "/" + String(SCAN_RETRIES) + (passive ? ", пассивный скан)" : ", активный скан)"));
            int16_t n = WiFi.scanNetworks(false, true, passive, 300);
            result.lastNetworkCount = n;

            if (n > 0) {
                DEBUG(SIMBOL_INFO, "[WIFI] Найдено сетей: ", n);
                for (int16_t i = 0; i < n; i++) {
                    String foundSSID = WiFi.SSID(i);
                    int32_t rssi = WiFi.RSSI(i);
                    int32_t channel = WiFi.channel(i);
                    wifi_auth_mode_t auth = WiFi.encryptionType(i);
                    uint8_t bssid[6] = {0};
                    WiFi.BSSID(i, bssid);
                    DEBUG(SIMBOL_INFO, "[WIFI]   [" + String(i) + "] SSID: " + foundSSID + " | RSSI: " + String(rssi) + " dBm | Канал: " + String(channel) + " | BSSID: " + WiFi.BSSIDstr(i));

                    if (settings.ssid[0] && foundSSID == settings.ssid &&
                        (!result.primaryFound || rssi > result.primaryRssi)) {
                        result.primaryFound = true;
                        result.primaryRssi = rssi;
                        result.primaryChannel = channel;
                        memcpy(result.primaryBssid, bssid, 6);
                        DEBUG(SIMBOL_INFO, "[WIFI] Основная сеть найдена, канал: " + String(channel) + ", сигнал: " + String(rssi) + " dBm, защита: ", authModeText(auth));
                    }
                    if (settings.ssid_reserv[0] && foundSSID == settings.ssid_reserv &&
                        (!result.reserveFound || rssi > result.reserveRssi)) {
                        result.reserveFound = true;
                        result.reserveRssi = rssi;
                        result.reserveChannel = channel;
                        memcpy(result.reserveBssid, bssid, 6);
                        DEBUG(SIMBOL_INFO, "[WIFI] Резервная сеть найдена, канал: " + String(channel) + ", сигнал: " + String(rssi) + " dBm, защита: ", authModeText(auth));
                    }
                }
                WiFi.scanDelete();

                if (result.primaryFound || result.reserveFound) return result;

                // Список получен, но нужных сетей в нём нет. Повторять скан не будем,
                // ниже всё равно пробуем подключиться напрямую.
                DEBUG(SIMBOL_WAR, "[WIFI] Нужных сетей в списке нет — пробуем подключиться напрямую");
                return result;
            }

            WiFi.scanDelete();
            if (n == 0) {
                DEBUG(SIMBOL_ERR, "[WIFI] Сети не найдены (n = 0)");
            } else {
                DEBUG(SIMBOL_ERR, "[WIFI] Ошибка сканирования: ", scanErrorText(n) + " (n = " + String(n) + ")");
            }
            DEBUG(SIMBOL_ERR, "[WIFI]   Режим WiFi (WiFi.getMode()): ", String(WiFi.getMode()));
            DEBUG(SIMBOL_ERR, "[WIFI]   Статус WiFi (WiFi.status()): ", String(WiFi.status()));

            // WIFI_SCAN_FAILED: ядро само пытается подключиться (STA «занята»), скан невозможен.
            // Прерываем его попытку, иначе все повторы скана провалятся за миллисекунды.
            if (n == WIFI_SCAN_FAILED) {
                WiFi.setAutoReconnect(false);
                WiFi.disconnect(false, false);
                delay(500);
            }
            if (attempt < SCAN_RETRIES) delay(500);
        }
        return result;
    }

    // ---------------- подключение ----------------
    bool connectConfiguredNetworks() {
        // Автопереподключение ядра гоняется с нашими попытками, на время попыток выключаем.
        WiFi.setAutoReconnect(false);
        prepareStaForScanAndConnect();
        ScanTargets scan = scanConfiguredNetworks();

        const bool primaryConfigured = settings.ssid[0] != '\0';
        const bool reserveConfigured = settings.ssid_reserv[0] != '\0';

        // Порядок берём из настроек, но если скан нашёл только одну сеть, начинаем с неё.
        bool primaryFirst = !settings.switchWifi;
        if (primaryConfigured && !reserveConfigured) {
            primaryFirst = true;
        } else if (!primaryConfigured && reserveConfigured) {
            primaryFirst = false;
        } else if (scan.primaryFound && !scan.reserveFound) {
            primaryFirst = true;
        } else if (!scan.primaryFound && scan.reserveFound) {
            primaryFirst = false;
        }

        if (scan.lastNetworkCount <= 0) {
            DEBUG(SIMBOL_WAR, "[WIFI] Скан не дал списка сетей (n = " + String(scan.lastNetworkCount) + ") — пробуем обе сети напрямую");
        }
        DEBUG(SIMBOL_INFO, "[WIFI] Пробуем сети по порядку: ", primaryFirst ? "основная → резервная" : "резервная → основная");

        bool connected = false;
        if (primaryFirst) {
            if (primaryConfigured) connected = tryConnect(settings.ssid, settings.password, false, scan.primaryFound, scan.primaryChannel, scan.primaryBssid);
            if (!connected && reserveConfigured) connected = tryConnect(settings.ssid_reserv, settings.password_reserv, true, scan.reserveFound, scan.reserveChannel, scan.reserveBssid);
        } else {
            if (reserveConfigured) connected = tryConnect(settings.ssid_reserv, settings.password_reserv, true, scan.reserveFound, scan.reserveChannel, scan.reserveBssid);
            if (!connected && primaryConfigured) connected = tryConnect(settings.ssid, settings.password, false, scan.primaryFound, scan.primaryChannel, scan.primaryBssid);
        }

        if (!primaryConfigured && !reserveConfigured) {
            setError(WIFI_ERR_SSID);
            setReservError(WIFI_ERR_SSID);
        }

        if (connected) WiFi.setAutoReconnect(true);  // дальше пусть ядро само чинит короткие обрывы
        return connected;
    }

    bool tryConnect(const char* ssid, const char* password, bool reserv = false, bool scanned = false, int32_t scannedChannel = 0, const uint8_t* scannedBssid = nullptr) {
        DEBUG(SIMBOL_INFO, "[WIFI] Пытаемся подключиться к сети: ", ssid);
        reserv ? setReservError(WIFI_ERR_CONNECTION) : setError(WIFI_ERR_CONNECTION);
        current_ssid = ssid;

        bool connected = false;
        wl_status_t lastStatus = WL_DISCONNECTED;
        uint8_t lastReason = 0;

        for (uint8_t attempt = 1; attempt <= CONNECT_RETRIES && !connected; attempt++) {
            if (attempt > 1) {
                DEBUG(SIMBOL_INFO, "[WIFI] Повторная попытка подключения (" + String(attempt) + "/" + String(CONNECT_RETRIES) + ") к сети: ", ssid);
            }

            // WiFi.disconnect() перед WiFi.begin() не вызываем: после скана STA уже свободна,
            // а лишний disconnect запускает внутренний auto-reconnect Arduino.
            lastWifiDisconnectReason = 0;
            uint32_t eventMark = wifiDisconnectEventCount;

            // Если сеть только что нашёл скан, первые попытки идут адресно по каналу и BSSID.
            // Последняя попытка обычная, на случай смены канала/BSSID роутера.
            if (scanned && scannedChannel > 0 && scannedBssid != nullptr && attempt < CONNECT_RETRIES) {
                DEBUG(SIMBOL_INFO, "[WIFI] Подключаемся по данным скана: канал ", String(scannedChannel));
                WiFi.begin(ssid, password, scannedChannel, scannedBssid);
            } else {
                WiFi.begin(ssid, password);
            }

            int16_t attempts = 0;
            while (WiFi.status() != WL_CONNECTED && attempts < MAX_ATTEMPTS) {
                if (wifiDisconnectEventCount != eventMark) break;
                wait_disp(ATTEMPT_DELAY);
                attempts++;
            }

            lastStatus = WiFi.status();
            // Даём обработчику событий записать причину отключения
            for (uint8_t i = 0; i < 20 && lastStatus != WL_CONNECTED && wifiDisconnectEventCount == eventMark; i++) {
                delay(5);
            }
            if (wifiDisconnectEventCount != eventMark) delay(5);
            lastStatus = WiFi.status();
            lastReason = lastWifiDisconnectReason;

            if (lastStatus == WL_CONNECTED) {
                connected = true;
                break;
            }

            DEBUG(SIMBOL_ERR, "[WIFI] Попытка " + String(attempt) + "/" + String(CONNECT_RETRIES) +
                                  " подключиться к сети " + String(ssid) + " не удалась: статус " +
                                  String((int)lastStatus) + " (" + wifiStatusText(lastStatus) + "), причина " +
                                  disconnectReasonText(lastReason));

            // Пароль точно неверный, повторять бессмысленно
            if (isPasswordError(lastReason)) break;
            // Если скан сеть не видел, повторять NO_AP_FOUND бессмысленно.
            // Если находил, даём ещё попытки.
            if (isNetworkNotFound(lastStatus, lastReason) && !scanned) break;

            WiFi.disconnect(false, false);
            wait_disp(ATTEMPT_DELAY);
        }

        if (connected) {
            DEBUG(SIMBOL_WAR, "[WIFI] Успешно подключились к сети: ", ssid);
            DEBUG(SIMBOL_INFO, "[WIFI] Сигнал: " + String(WiFi.RSSI()) + " dBm, канал: " + String(WiFi.channel()));
            DEBUG(SIMBOL_INFO, "[WIFI] Выданный IP : http://", WiFi.localIP().toString());

            sett.reload();
            connectionAttempts = 0;
            if (reserv) {
                setReservError(WIFI_ERR_OK);
                setError(WIFI_ERR_WAIT);
            } else {
                setError(WIFI_ERR_OK);
                setReservError(WIFI_ERR_WAIT);
            }
            return true;
        }

        int8_t err = WIFI_ERR_CONNECT_FAILED;
        if (isPasswordError(lastReason)) {
            err = WIFI_ERR_PASSSWORD;
        } else if (isNetworkNotFound(lastStatus, lastReason)) {
            err = WIFI_ERR_SSID;
        }

        if (err == WIFI_ERR_PASSSWORD) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — неверный пароль (" + disconnectReasonText(lastReason) + ")");
        } else if (err == WIFI_ERR_SSID) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — сеть не найдена (" + disconnectReasonText(lastReason) + ")");
        } else {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сети: ", String(ssid) + " — ошибка подключения (статус " + String((int)lastStatus) + " " + wifiStatusText(lastStatus) + ", причина " + disconnectReasonText(lastReason) + ")");
        }

        WiFi.disconnect(false, false);
        delay(100);  // даём драйверу завершить disconnect перед следующей сетью
        reserv ? setReservError(err) : setError(err);
        sett.reload();
        return false;
    }

    // ---------------- точка доступа ----------------
    // Имя точки подбираем в режиме STA (скан в режиме AP включает STA сам, получался AP_STA).
    String generateUniqueSSID(const char* baseSSID) {
        String newSSID = baseSSID;
        int16_t suffix = 1;
        int16_t n = WiFi.scanNetworks();

        while (true) {
            bool ssidExists = false;
            for (int16_t i = 0; i < n; i++) {
                if (WiFi.SSID(i) == newSSID) {
                    ssidExists = true;
                    break;
                }
            }
            if (!ssidExists) break;
            newSSID = String(baseSSID) + "_" + String(suffix);
            suffix++;
        }
        WiFi.scanDelete();  // раньше результаты скана оставались в памяти

        if (newSSID.length() > 32) {
            newSSID = newSSID.substring(0, 32);  // SSID не длиннее 32 символов
            DEBUG(SIMBOL_ERR, "[WIFI] Имя SSID обрезано до 32 символов: ", newSSID);
        }
        if (newSSID != baseSSID) DEBUG(SIMBOL_ERR, "[WIFI] Конфликт имени точки доступа! Сгенерировано уникальное имя: ", newSSID);
        return newSSID;
    }

    // Включает AP-only по уже подобранному имени.
    void openAP(bool pass) {
        WiFi.mode(WIFI_AP);
        delay(50);
        bool ok;
        if (pass) {
            ok = WiFi.softAP(apSsidCache.c_str(), settings.pass_ap, AP_CHANNEL, 0, 2);  // не скрытая, макс 2 клиента
        } else {
            ok = WiFi.softAP(apSsidCache.c_str(), NULL, AP_CHANNEL, 0, 4);
        }
        if (!ok) DEBUG(SIMBOL_ERR, "[WIFI] Не удалось включить точку доступа (пароль точки должен быть не короче 8 символов)");
        DEBUG(SIMBOL_INFO, pass ? "[WIFI] Точка доступа запущена с паролем, ip: " : "[WIFI] Точка доступа запущена без пароля, ip: ", WiFi.softAPIP().toString().c_str());
        isAPMode = true;
        current_ssid = apSsidCache;
        busyLogged = false;
    }

    // Освободить радио для скана и подключения. Логически мы всё ещё «в режиме AP» (isAPMode).
    void suspendAP() {
        // mDNS мог держать указатель на netif, который пересоздаётся/останавливается при смене режима.
        stopSettingsMdns();
        // false: только очистить AP-конфиг без полного выключения Wi-Fi (иначе core
        // проходит через WIFI_MODE_NULL и уничтожает default netif-ы).
        WiFi.softAPdisconnect(false);
        WiFi.mode(WIFI_STA);
        delay(100);
    }

    // ---------------- переподключение ----------------
    void attemptReconnect() {
        const bool fromAP = isAPMode;
        const unsigned long startedAt = millis();
        DEBUG(SIMBOL_INFO, "[WIFI] Попытка переподключения №" + String(connectionAttempts + 1) + (fromAP ? " (из режима точки доступа)" : " (связь потеряна)"));
        forceRetry = false;
        busyLogged = false;

        if (fromAP) {
            suspendAP();
        } else {
            // Связь потеряна: ядро всё это время само пытается подключиться, STA «занята»
            // (скан даёт WIFI_SCAN_FAILED, WiFi.begin() — "sta is connecting, cannot set config").
            // Прерываем его попытки и берём управление на себя.
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false, false);
            delay(500);
        }

        bool ok = connectConfiguredNetworks();
        if (ok) {
            isAPMode = false;
            connectionAttempts = 0;
            linkLostSince = 0;
            reconnectEvent = true;
            restartSettingsMdns();
            DEBUG(SIMBOL_WAR, "[WIFI] Переподключение успешно, режим станции");
            return;
        }

        connectionAttempts++;
        nextRetryAt = millis() + retryDelayMs();
        DEBUG(SIMBOL_INFO, "[WIFI] Не удалось. Следующая попытка через " + String(retryDelayMs() / 1000) + " с (неудач подряд: " + String(connectionAttempts) + ")");

        if (fromAP) {
            openAP(apWithPass);  // вернуть точку доступа
            restartSettingsMdns();
        } else if (settings.ap != NEVER && linkLostSince != 0 && (startedAt - linkLostSince) >= LINK_LOST_AP_DELAY_MS) {
            DEBUG(SIMBOL_ERR, "[WIFI] Связи нет давно — поднимаем точку доступа");
            startAP();
        }
    }

   public:
    WiFiConnector() {}

    void begin() {
        // Пока идёт begin() (до ~25 с), wait_disp() может дёргать tick(). Без этой защиты tick()
        // видел «нет связи», считал её потерянной и мог запустить вторую попытку внутри первой.
        TickGuard guard(tickActive);
        setError(WIFI_ERR_CONNECTION);
        setReservError(WIFI_ERR_CONNECTION);
        connectionAttempts = 0;
        linkLostSince = 0;
        forceRetry = false;

        // Если ALWAYS_AP_*, сразу запускаем точку доступа и больше ничего не делаем
        if (settings.ap == ALWAYS_AP_NO_PASS || settings.ap == ALWAYS_AP_PASS) {
            DEBUG(SIMBOL_WAR, "[WIFI] Всегда запускаем в режиме точки доступа");
            startAP();
            if (settings.switchWifi) {
                setReservError(WIFI_ERR_AP_ALWAYS);
                setError(WIFI_ERR_WAIT);
            } else {
                setError(WIFI_ERR_AP_ALWAYS);
                setReservError(WIFI_ERR_WAIT);
            }
            return;
        }

        DEBUG("[WIFI] Устанавливаем режим станции");
        WiFi.persistent(false);  // не писать параметры Wi-Fi во flash при каждом begin()
        WiFi.mode(WIFI_STA);     // если была точка доступа, она выключится
        isAPMode = false;
        prepareStaForScanAndConnect();
        delay(300);  // даём STA-радио стабилизироваться
        ensureEventCallback();

        if (connectConfiguredNetworks()) return;

        // Не подключились (роутер ещё грузится после включения света, или сети нет вообще).
        // Дальше tick() будет пытаться в фоне: 15с, 30с, 1м, 2м, 5м...
        markLinkLost();
        nextRetryAt = millis() + retryDelayMs();

        if (settings.ap != NEVER) {
            DEBUG(SIMBOL_ERR, "[WIFI] Не удалось подключиться к сетям, запускаем точку доступа");
            startAP();
        } else {
            DEBUG(SIMBOL_ERR, "[WIFI] Подключение не удалось, точка доступа запрещена в настройках (NEVER)");
        }
    }

    // Вызывать часто (из loop). Само ничего не блокирует, пока не пора делать попытку.
    void tick() {
        if (!wifiEnabled || tickActive) return;
        TickGuard guard(tickActive);

        // Автоотключение по таймеру (как было). Не засыпаем, пока фоновая задача
        // использует Wi-Fi и погодные массивы.
        if (settings.sleep && timeoutCounting && wifiDisableTimeoutMinutes > 0 && !_weatherFetchActive) {
            unsigned long elapsed_ms = millis() - lastActivityTime;
            unsigned long timeout_ms = wifiDisableTimeoutMinutes * 60UL * 1000UL;
            if (elapsed_ms >= timeout_ms) {
                DEBUG(SIMBOL_WAR, "[WIFI] Таймаут " + String(wifiDisableTimeoutMinutes) + " мин истёк → Уходим в сон!");
                disableWiFi();
                BeginSleep();
                return;
            }
        }

        // «Всегда точка доступа»: режим станции не трогаем
        if (settings.ap == ALWAYS_AP_NO_PASS || settings.ap == ALWAYS_AP_PASS) return;

        // --- мы в режиме точки доступа: пробуем подключиться, не мешая пользователю ---
        if (isAPMode) {
            if (!forceRetry && !timeReached(nextRetryAt)) return;
            if (!forceRetry && userBusy()) {
                if (!busyLogged) {
                    DEBUG(SIMBOL_INFO, "[WIFI] Пользователь в веб-интерфейсе — откладываем подключение к сети");
                    busyLogged = true;
                }
                return;  // повторим на следующем тике, как только пользователь уйдёт
            }
            attemptReconnect();
            return;
        }

        // --- режим станции: следим за связью ---
        if (WiFi.status() == WL_CONNECTED) {
            if (forceRetry) {
                // Принудительное переподключение с новыми настройками из веб-интерфейса.
                DEBUG(SIMBOL_WAR, "[WIFI] Принудительное переподключение с новыми настройками");
                markLinkLost();
                attemptReconnect();
                return;
            }
            if (linkLostSince != 0) {
                DEBUG(SIMBOL_WAR, "[WIFI] Связь восстановлена");
                reconnectEvent = true;  // обновить погоду и дисплей
            }
            linkLostSince = 0;
            connectionAttempts = 0;
            forceRetry = false;
            return;
        }

        if (linkLostSince == 0) {
            markLinkLost();
            nextRetryAt = millis() + LINK_LOST_GRACE_MS;  // сначала шанс ядру вернуть связь само
            const uint8_t reason = ownDisconnectReason ? ownDisconnectReason : lastWifiDisconnectReason;
            const String when = ownDisconnectAt ? (String((millis() - ownDisconnectAt) / 1000) + " с назад") : String("время неизвестно");
            String why = disconnectReasonText(reason);
            if (reason == 0 && WiFi.status() == WL_CONNECTION_LOST) why = "нет данных (статус 5 обычно значит Beacon Timeout: пропали маяки роутера)";
            DEBUG(SIMBOL_ERR, "[WIFI] Связь потеряна (" + when + "), статус: " + String((int)WiFi.status()) + " (" + wifiStatusText(WiFi.status()) + "), причина: " + why);
        }
        if (forceRetry || timeReached(nextRetryAt)) attemptReconnect();
    }

    // Принудительная попытка подключения (вызвать из кнопки «подключиться» в веб-интерфейсе).
    // Сбрасывает паузы и игнорирует «пользователь в веб-интерфейсе». Точка доступа на время попытки гасится.
    void retryNow() {
        connectionAttempts = 0;
        forceRetry = true;
    }

    // Сканирует все видимые сети и сортирует их по уровню сигнала (сильнейшие первыми).
    // Возвращает количество уникальных сетей или отрицательный код ошибки сканирования.
    int16_t scanAllNetworks() {
        // Не трогаем радио, пока идёт фоновая попытка подключения (wait_disp() может
        // обрабатывать веб-запросы прямо внутри неё).
        if (!wifiEnabled || tickActive) {
            DEBUG(SIMBOL_WAR, "[WIFI] Скан для веб-интерфейса отложен: идёт попытка подключения");
            return WIFI_SCAN_FAILED;
        }
        // В режиме AP скан сам временно включает STA (AP_STA), точка доступа при этом остаётся.
        const bool wasConnected = (WiFi.status() == WL_CONNECTED);
        const bool autoReconnectBefore = WiFi.getAutoReconnect();
        WiFi.setAutoReconnect(false);
        prepareStaForScanAndConnect();

        int16_t n = WIFI_SCAN_FAILED;
        for (uint8_t attempt = 1; attempt <= SCAN_RETRIES; attempt++) {
            bool passive = (attempt == 3);
            n = WiFi.scanNetworks(false, true, passive, 300);
            if (n >= 0) break;
            DEBUG(SIMBOL_ERR, "[WIFI] Ошибка сканирования для веб-интерфейса (попытка " + String(attempt) + "/" + String(SCAN_RETRIES) + "): ", scanErrorText(n));
            if (n == WIFI_SCAN_FAILED) {
                // Ядро само пытается подключиться (STA занята) — прерываем его попытку.
                if (WiFi.status() != WL_CONNECTED) {
                    WiFi.setAutoReconnect(false);
                    WiFi.disconnect(false, false);
                    delay(500);
                }
            }
            if (attempt < SCAN_RETRIES) delay(500);
        }

        scannedNetworkCount = 0;
        if (n > 0) {
            for (int16_t i = 0; i < n; i++) {
                String ssid = WiFi.SSID(i);
                if (ssid.length() == 0) continue;
                int32_t rssi = WiFi.RSSI(i);
                wifi_auth_mode_t auth = WiFi.encryptionType(i);

                int16_t existing = -1;
                for (uint8_t j = 0; j < scannedNetworkCount; j++) {
                    if (scannedNetworks[j].ssid == ssid) {
                        existing = (int16_t)j;
                        break;
                    }
                }
                if (existing >= 0) {
                    if (rssi > scannedNetworks[existing].rssi) {
                        scannedNetworks[existing].rssi = rssi;
                        scannedNetworks[existing].auth = auth;
                    }
                } else if (scannedNetworkCount < MAX_SCANNED_NETWORKS) {
                    ScannedNetwork& net = scannedNetworks[scannedNetworkCount++];
                    net.ssid = ssid;
                    net.rssi = rssi;
                    net.auth = auth;
                    net.option = "";
                } else {
                    // Если сетей больше лимита, вытесняем самую слабую из сохранённых.
                    int16_t weakest = 0;
                    for (uint8_t j = 1; j < scannedNetworkCount; j++) {
                        if (scannedNetworks[j].rssi < scannedNetworks[weakest].rssi) weakest = (int16_t)j;
                    }
                    if (rssi > scannedNetworks[weakest].rssi) {
                        ScannedNetwork& net = scannedNetworks[weakest];
                        net.ssid = ssid;
                        net.rssi = rssi;
                        net.auth = auth;
                        net.option = "";
                    }
                }
            }

            // Сортировка по убыванию RSSI (сильнейшие сети сверху).
            for (uint8_t i = 1; i < scannedNetworkCount; i++) {
                ScannedNetwork key = scannedNetworks[i];
                int16_t j = (int16_t)i - 1;
                while (j >= 0 && scannedNetworks[j].rssi < key.rssi) {
                    scannedNetworks[j + 1] = scannedNetworks[j];
                    j--;
                }
                scannedNetworks[j + 1] = key;
            }

            for (uint8_t i = 0; i < scannedNetworkCount; i++) {
                scannedNetworks[i].option = scanOptionLabel(i, scannedNetworks[i].ssid, scannedNetworks[i].rssi);
            }
            DEBUG(SIMBOL_INFO, "[WIFI] Скан для веб-интерфейса: уникальных сетей: ", scannedNetworkCount);
        }

        WiFi.scanDelete();

        if (wasConnected && WiFi.status() == WL_CONNECTED) {
            WiFi.setAutoReconnect(autoReconnectBefore);
        }
        // После скана в режиме AP возвращаем режим «только точка доступа».
        if (isAPMode && (WiFi.getMode() & WIFI_MODE_STA)) {
            WiFi.mode(WIFI_AP);
            delay(50);
        }
        return (n < 0) ? n : (int16_t)scannedNetworkCount;
    }

    String getScanErrorText(int16_t n) { return scanErrorText(n); }

    // Забирает флаг успешного переподключения (вызывается из count()).
    bool consumeReconnectEvent() {
        if (!reconnectEvent) return false;
        reconnectEvent = false;
        return true;
    }

    // ---------------- ошибки ----------------
    // -3 выключено | -2 не было действий | -1 подключение | 0 ок | 1 нет такой сети |
    // 2 не тот пароль | 3 режим точки доступа всегда | 4 ошибка подключения
    void setError(int8_t wifi_error) {
        wifiError = wifi_error;
        sett.reload();
    }
    int8_t getError() { return wifiError; }
    String getErrorStr() { return errorText(getError()); }

    void setReservError(int8_t wifi_error) {
        wifiReservError = wifi_error;
        sett.reload();
    }
    int8_t getReservError() { return wifiReservError; }
    String getReservErrorStr() { return errorText(getReservError()); }

    // ---------------- состояние ----------------
    bool isConnected() { return WiFi.status() == WL_CONNECTED; }

    bool isAccessPoint() { return isAPMode; }

    bool isInAPMode() {
        wifi_mode_t mode = WiFi.getMode();
        if (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) {
            return WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
        }
        return false;
    }

    String getSsid() { return current_ssid; }

    // ---------------- mDNS ----------------
    // Регистрирует домен, с которым Settings уже запустил mDNS в sett_init().
    // Нужен только для остановки/перезапуска mDNS вокруг операций, убивающих esp_netif.
    void registerSettingsMdns(const String& domain) {
        settingsMdnsDomain = domain;
        settingsMdnsActive = !domain.isEmpty();
        settingsMdnsSuspended = false;
    }

    String generateUniqueMDNSName(const char* baseName) {
        // Уникальное имя строим по MAC, не трогая mDNS на этапе генерации.
        // Раньше здесь на каждую проверку вызывались MDNS.begin()/queryService()/MDNS.end(),
        // что вместе с переключениями Wi-Fi давало гонку с задачей mDNS.
        String base = baseName ? String(baseName) : String();
        hostName = base;
        if (isAPMode) return base;  // в режиме AP суффикс не нужен

        // DNS-метка не длиннее 63 символов; суффикс "-XXXXXX" занимает 7.
        if (base.length() > 56) base = base.substring(0, 56);

        String suffix = "-";
        String mac = WiFi.macAddress();  // "AA:BB:CC:DD:EE:FF"
        if (mac.length() == 17) {
            suffix += mac.substring(9, 11);  // последние 3 байта MAC
            suffix += mac.substring(12, 14);
            suffix += mac.substring(15, 17);
        } else {
            suffix += String((uint32_t)millis(), HEX);
        }

        String newName = base + suffix;
        DEBUG(SIMBOL_INFO, "[mDNS] Имя устройства: http://", newName + ".local");
        hostName = newName;
        return newName;
    }

    // ---------------- точка доступа (публичный API как раньше) ----------------
    void startAP() {
        const bool open = (settings.ap == AP_NO_PASS || settings.ap == ALWAYS_AP_NO_PASS);
        startAP(!open);
    }

    void startAP(bool pass) {
        DEBUG(SIMBOL_WAR, "[WIFI] Запускаем точку доступа: ", settings.ssid_ap);
        apWithPass = pass;
        // Имя подбираем один раз (или заново, если пользователь его сменил): скан занимает секунды.
        if (apSsidCache.isEmpty() || apBaseSsid != settings.ssid_ap) {
            WiFi.mode(WIFI_STA);  // скан только в режиме станции
            apSsidCache = generateUniqueSSID(settings.ssid_ap);
            apBaseSsid = settings.ssid_ap;
        }
        openAP(pass);
    }

    // ---------------- включение/выключение Wi-Fi ----------------
    void disableWiFi() {
        if (!wifiEnabled) return;
        DEBUG(SIMBOL_WAR, "[WIFI] Принудительное отключение Wi-Fi");

        // Сначала останавливаем mDNS: softAPdisconnect(true) (в AP-only) и mode(WIFI_OFF)
        // уничтожают default esp_netif, а задача mDNS не должна работать с висячим указателем.
        stopSettingsMdns();
        if (isAPMode) WiFi.softAPdisconnect(true);
        isAPMode = false;
        linkLostSince = 0;
        WiFi.disconnect(true);  // true = выключить WiFi полностью
        WiFi.mode(WIFI_OFF);

        wifiEnabled = false;
        timeoutCounting = false;

        setError(WIFI_ERR_OFF);
        setReservError(WIFI_ERR_OFF);
        sett.reload();
    }

    void enableWiFi() {
        if (wifiEnabled) return;
        DEBUG(SIMBOL_INFO, "[WIFI] Wi-Fi включается заново");
        wifiEnabled = true;
        lastActivityTime = millis();
        timeoutCounting = (wifiDisableTimeoutMinutes > 0);
        begin();
        // Wi-Fi пересоздал netif-ы — поднимаем mDNS заново на том же домене.
        restartSettingsMdns();
    }

    // Таймаут автоотключения (в минутах), 0 = выключить таймер
    void setAutoDisableTimeout(uint32_t minutes) {
        wifiDisableTimeoutMinutes = minutes;
        if (minutes == 0) {
            DEBUG(SIMBOL_INFO, "[WIFI] Таймаут автоотключения отключён");
            timeoutCounting = false;
        } else {
            if (settings.sleep) DEBUG(SIMBOL_INFO, "[WIFI] Установлен таймаут автоотключения: ", minutes, " мин");
            lastActivityTime = millis();
            timeoutCounting = true;
        }
        sett.reload();
    }

    uint32_t getAutoDisableTimeout() const { return wifiDisableTimeoutMinutes; }

    // Сбросить/продлить таймер активности (вызывать при действиях пользователя)
    void resetActivityTimer() {
        if (wifiDisableTimeoutMinutes > 0 && wifiEnabled) {
            lastActivityTime = millis();
            timeoutCounting = true;
        }
    }

} wifi;

// --- Поиск города без String и без TLS-аллокаций HTTPClient ---
// Запрос к геокодеру Open-Meteo идёт тем же транспортом (HTTP/80), что и
// получение погоды Open-Meteo. Все буферы фиксированные, временных String
// и связанных с ними переаллокаций при сборке запроса и разборе ответа нет.
static int geoReadByte(WiFiClient& client, uint32_t deadline) {
    for (;;) {
        int avail = client.available();
        if (avail > 0) {
            int v = client.read();
            if (v >= 0) return v;
        } else if (avail < 0) {
            return -1;
        }
        if (!client.connected()) {
            if (client.available() <= 0) return -1;
            continue;
        }
        if ((int32_t)(millis() - deadline) >= 0) return -2;
#if defined(ESP32)
        esp_task_wdt_reset();
#endif
        delay(1);
    }
}

static bool geoReadLine(WiFiClient& client, char* line, size_t cap, uint32_t deadline) {
    if (!line || cap < 2) return false;
    size_t len = 0;
    for (;;) {
        int v = geoReadByte(client, deadline);
        if (v < 0) return false;
        if (v == '\n') break;
        if (len + 2 <= cap) line[len++] = (char)v;
    }
    if (len && line[len - 1] == '\r') --len;
    line[len] = '\0';
    return true;
}

static bool geoPrefixNoCase(const char* text, const char* prefix) {
    while (*prefix) {
        if (!*text || tolower((unsigned char)*text) != tolower((unsigned char)*prefix)) return false;
        ++text;
        ++prefix;
    }
    return true;
}

static bool geoContainsNoCase(const char* text, const char* token) {
    if (!text || !token || !*token) return false;
    const size_t tokenLen = strlen(token);
    for (const char* p = text; *p; ++p) {
        size_t i = 0;
        while (i < tokenLen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)token[i])) {
            ++i;
        }
        if (i == tokenLen) return true;
    }
    return false;
}

static bool geoHttpGet(const char* host, uint16_t port, const char* path, char* body,
                       size_t bodyCap, size_t& bodyLen, int& httpCode) {
    bodyLen = 0;
    httpCode = 0;
    if (!host || !path || !body || bodyCap == 0) return false;
    body[0] = '\0';

    WiFiClient client;
    if (client.connect(host, port, 8000) <= 0) return false;

    char request[448];
    int reqLen = snprintf(request, sizeof(request),
                          "GET %s HTTP/1.1\r\n"
                          "Host: %s\r\n"
                          "User-Agent: " NETWORK_NAME
                          " https://github.com/TonTon-Macout/GLUONiCA-WS\r\n"
                          "Accept: application/json\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n",
                          path, host);
    if (reqLen <= 0 || (size_t)reqLen >= sizeof(request) ||
        client.write((const uint8_t*)request, (size_t)reqLen) != (size_t)reqLen) {
        client.stop();
        return false;
    }

    const uint32_t deadline = millis() + 10000;
    char line[160];
    if (!geoReadLine(client, line, sizeof(line), deadline) || strncmp(line, "HTTP/", 5) != 0) {
        client.stop();
        return false;
    }
    const char* sp = strchr(line, ' ');
    if (!sp) {
        client.stop();
        return false;
    }
    httpCode = atoi(sp + 1);
    if (httpCode <= 0) {
        client.stop();
        return false;
    }

    bool chunked = false;
    int contentLength = -1;
    for (;;) {
        if (!geoReadLine(client, line, sizeof(line), deadline)) {
            client.stop();
            return false;
        }
        if (!line[0]) break;
        if (geoPrefixNoCase(line, "Content-Length:")) {
            contentLength = atoi(line + 15);
        } else if (geoPrefixNoCase(line, "Transfer-Encoding:") &&
                   geoContainsNoCase(line + 18, "chunked")) {
            chunked = true;
        }
    }

    bool ok = true;
    if (chunked) {
        for (;;) {
            if (!geoReadLine(client, line, sizeof(line), deadline)) {
                ok = false;
                break;
            }
            unsigned long chunkLen = strtoul(line, nullptr, 16);
            if (chunkLen == 0) {
                while (geoReadLine(client, line, sizeof(line), deadline) && line[0]) {
                }
                break;
            }
            for (unsigned long i = 0; i < chunkLen; ++i) {
                int v = geoReadByte(client, deadline);
                if (v < 0 || bodyLen + 1 >= bodyCap) {
                    ok = false;
                    break;
                }
                body[bodyLen++] = (char)v;
            }
            if (!ok) break;
            int cr = geoReadByte(client, deadline);
            int lf = geoReadByte(client, deadline);
            if (cr != '\r' || lf != '\n') {
                ok = false;
                break;
            }
        }
    } else if (contentLength >= 0) {
        size_t toRead = (size_t)contentLength;
        if (toRead + 1 > bodyCap) {
            ok = false;
        } else {
            for (size_t i = 0; i < toRead; ++i) {
                int v = geoReadByte(client, deadline);
                if (v < 0) {
                    ok = false;
                    break;
                }
                body[bodyLen++] = (char)v;
            }
        }
    } else {
        for (;;) {
            int v = geoReadByte(client, deadline);
            if (v == -1) break;
            if (v < 0 || bodyLen + 1 >= bodyCap) {
                ok = false;
                break;
            }
            body[bodyLen++] = (char)v;
        }
    }

    body[bodyLen] = '\0';
    client.stop();
    return ok;
}

static void geoCopyJsonText(const JsonVariant& v, char* dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!v.entry.valid() || v.entry.type() != gson::Type::String) return;
    // Entry::length() returns the child count for containers and 0 for scalars,
    // so read the Text base view to get the actual string length.
    const Text& text = v.entry;
    size_t len = text.length();
    if (len >= cap) len = cap - 1;
    memcpy(dst, text.str(), len);
    dst[len] = '\0';
}

class Status {
   public:
    bool i2c_avialable = false;
    bool available_scd40 = false;
    bool available_rtc = false;
    bool available_sht = false;
    bool available_bmep = false;
    bool available_aht = false;
    bool available_ina = false;

    // с датчика бме или бмп
    int8_t bmep_temp = -99;
    int8_t bmep_hum = 0;
    uint16_t bme_press = 0;
    // с датчика sht20
    int8_t sht_temp = -99;
    int8_t sht_hum = 0;
    // с датчика SCD40
    int8_t scd40_temp = -99;
    int8_t scd40_hum = 0;
    int16_t scd40_co2 = 0;

    // с датчика aht20
    int8_t aht_temp = -99;
    int8_t aht_hum = 0;

    uint16_t pm1_0 = 0;
    uint16_t pm2_5 = 0;
    uint16_t pm10 = 0;

    // MQTT
    String mqtt_messege = "time=21:22:33;temp=100;hum=100;co2=2000;pm2_5=100;press=999";
    // данные полученные по mqtt
    int8_t mqtt_count = 0;         // попуток соединения
    float mqtt_temperature = -99;  // Переменная для хранения температуры
    float mqtt_humidity = 0.0;     // Переменная для хранения температуры
    int16_t mqtt_pressure = 0;     // Переменная для хранения давления
    int16_t mqtt_co2 = 0;          // Переменная для хранения CO2
    int16_t mqtt_voc = 0;          // Переменная для хранения
    int16_t mqtt_pm1 = 0;          // Переменная для хранения
    int16_t mqtt_pm25 = 0;         // Переменная для хранения
    int16_t mqtt_pm10 = 0;         // Переменная для хранения
    bool mqtt_connected = false;   // подключились ли мы к mqtt серверу

    bool owm_weather_connected = false;
    int16_t owm_weather_error = 0;

    bool om_weather_connected = false;
    int16_t om_weather_error = 0;
    String om_weather_error_str = "";

    bool weather_error = false;
    int16_t weather_error_code = 0;
    uint8_t weather_error_source = WEATHER_SOURCE_NONE;
    String weather_error_str = "";

    void setWeatherError(int16_t code, const String& detail = "") {
        weather_error = true;
        weather_error_code = code;
        weather_error_source = settings.weather;
        weather_error_str = detail;
    }
    void clearWeatherError() {
        weather_error = false;
        weather_error_code = 0;
        weather_error_source = settings.weather;
        weather_error_str = "";
    }

    // struct tm timeinfo;

    // принудительный тихий режим
    //- -1 - принудительно выкл
    //- 0 - не вмешиваться
    //-  1 - принудительно вкл
    int8_t force_quiet_mode = 0;
    // вернет тру если тихий режим активен
    bool get_quiet_mode() {
        static bool previus_quiet_mode = false;
        // если расписание выклбчено тихого режима н ет
        if (!settings.quiet_mode) {
            // tele.mute = false;

            if (previus_quiet_mode != false) {
                force_quiet_mode = 0;
                previus_quiet_mode = false;

                if (!_setup_) sett.reload();
            }
            return false;
        }

        // когда старт и конец тихого режима равны тихого режима нет
        if (settings.start_mute == settings.end_mute) {
            if (force_quiet_mode == 1) {  // если принудительный тихий режим
                // tele.mute = true;
                return true;
            }

            if (previus_quiet_mode != false) force_quiet_mode = 0;
            previus_quiet_mode = false;

            // tele.mute = false;
            return false;
        }

        // когда старт тихого режима вечером а окончание утром
        if (settings.start_mute > settings.end_mute) {
            if (secondsSinceMidnight() < settings.end_mute || secondsSinceMidnight() > settings.start_mute) {
                if (previus_quiet_mode != true) {
                    if (!_setup_) sett.reload();
                }
                previus_quiet_mode = true;

                if (force_quiet_mode == -1) {
                    // tele.mute = false;
                    return false;
                }

                // tele.mute = true;
                return true;
            } else {
                if (previus_quiet_mode != false) {
                    force_quiet_mode = 0;
                    if (!_setup_) sett.reload();
                }
                previus_quiet_mode = false;

                if (force_quiet_mode == 1) {
                    // tele.mute = true;
                    return true;
                }

                // tele.mute = false;
                return false;
            }
        }
        // когда старт тихого режима утром а окончание вечером
        else {
            if (secondsSinceMidnight() < settings.end_mute && secondsSinceMidnight() > settings.start_mute) {
                if (previus_quiet_mode != true) {
                    force_quiet_mode = 0;
                    if (!_setup_) sett.reload();
                }
                previus_quiet_mode = true;

                if (force_quiet_mode == -1) {
                    // tele.mute = false;
                    return false;
                }

                // tele.mute = true;
                return true;
            } else {
                if (previus_quiet_mode != false) {
                    force_quiet_mode = 0;
                    if (!_setup_) sett.reload();
                }
                previus_quiet_mode = false;

                if (force_quiet_mode == 1) {
                    // tele.mute = true;
                    return true;
                }
                // tele.mute = false;
                return false;
            }
        }
    }

    //  не пора ли сохранить настройки
    //---------------------------------
    //- вызывать ~ раз в 10 секунд
    //- если настройки изменились то будет сохранено во флеш
    void check_settings() {
        static uint16_t prevCRC = 0;

        uint16_t currentCRC = calculateCRC16();
        if (currentCRC != prevCRC) {
            // DEBUG(SIMBOL_INFO, "[SETTINGS] Пора сохранить настройки");
            save_mem(true);

            prevCRC = currentCRC;
        }
    }
    // црц для отслеживания изменения в настройках
    uint16_t calculateCRC16() {
        const uint8_t* data = (const uint8_t*)&settings;
        size_t length = sizeof(SETTINGS);
        uint16_t crc = 0xFFFF;

        for (size_t i = 0; i < length; i++) {
            crc ^= (uint16_t)data[i];
            for (uint8_t j = 0; j < 8; j++) {
                if (crc & 0x0001) {
                    crc >>= 1;
                    crc ^= 0xA001;  // Полином CRC16
                } else {
                    crc >>= 1;
                }
            }
        }
        return crc;
    }
    // сохранить в пзу
    //---
    //- now - сохранить сразу
    //- !now - сохранит через таймаут   (5 секунд)
    void save_mem(bool now = false) {
        if (now) {
            base.updateNow();
            DEBUG(SIMBOL_INFO, "[BASE] Сохранили настройки");
        } else
            base.update();
    }

    bool CheckSensors() {
        uint8_t avialable = 0;

        if (ReadCD40()) avialable++;
        if (ReadAHT()) avialable++;
        if (ReadSHT()) avialable++;
        if (ReadBMP()) avialable++;
        //====================================================================//

        updateSensors();
        return (bool)avialable;
    }

    void updateSensors() {
        switch (settings.source_temp) {
            case 0:  // BME/BMP
                _temp = bmep_temp;
                break;
            case 1:  // SHT
                _temp = sht_temp;

                break;
            case 2:  // MQTT
                _temp = mqtt_temperature;

                break;
            case 3:  // SCD40
                _temp = scd40_temp;
                break;
            case 4:  // AHT
                _temp = aht_temp;
                break;

            default:
                break;
        }
        switch (settings.source_hum) {
            case 0:  // BME/BMP
                _hum = bmep_hum;

                break;
            case 1:  // SHT
                _hum = sht_hum;

                break;
            case 2:  // MQTT
                _hum = mqtt_humidity;

                break;
            case 3:  // SCD40
                _hum = scd40_hum;

                break;
            case 4:  // AHT
                _hum = aht_hum;
                break;

            default:
                break;
        }
        switch (settings.source_press) {
            case 0:  // BME/BMP

                _press = bme_press;

                break;
            case 1:  // MQTT
                _press = mqtt_pressure;

                break;
            case 2:  // OUTSIDE
                if (WxConditions[0].Pressure > 0.0f) {
                    _press = WxConditions[0].Pressure * 0.75006f;
                } else if (settings.bmep_snsr && available_bmep && bme_press > 0) {
                    // Некоторые источники погоды (например, 7Timer CIVIL) не отдают давление.
                    _press = bme_press;
                } else if (mqtt_pressure > 0) {
                    _press = mqtt_pressure;
                } else {
                    _press = 0;
                }
                break;

            default:
                break;
        }
        switch (settings.source_co2) {
            case 0:  // MQTT
                _co2 = mqtt_co2;

                break;
            case 1:  // SCD40

                _co2 = scd40_co2;

            default:
                break;
        }
    }

    int8_t get_temp() { return _temp + settings.temp_calibration_coeff; }
    int8_t get_hum() { return _hum + settings.hum_calibration_coeff; }
    uint16_t get_press() { return _press; }

    uint16_t get_co2() { return _co2 + settings.co2_calibration_coeff; }
    uint16_t get_voc() { return mqtt_voc; }
    uint16_t get_pm1() { return pm1_0; }
    uint16_t get_pm2_5() { return pm2_5; }
    uint16_t get_pm10() { return pm2_5; }

    void I2C_Init() {
        i2c_avialable = Wire.begin(21, 22);
        // bool i2c_avialable = Wire.begin(42, 2, 50000);

        if (i2c_avialable)
            DEBUG("INIT I2C  ... ok");
        else
            DEBUG("INIT I2C  ... failed");
    }
    void I2C_sensors_init() {
        delay(100);

        if (i2c_avialable)
            DEBUG(SIMBOL_INFO, ("Инициализация i2c устройств..."));
        else {
            DEBUG(SIMBOL_ERR, ("I2C Шина недоступна, повторная попытка инициализации"));
            I2C_Init();
            delay(100);

            if (i2c_avialable) {
                DEBUG(SIMBOL_INFO, ("Инициализация i2c устройств..."));
            } else {
                DEBUG(SIMBOL_ERR, ("I2C Шина недоступна!"));
                available_rtc = false;
                available_sht = false;
                available_scd40 = false;
                available_bmep = false;
                available_aht = false;
                available_ina = false;
                available_scd40 = false;

                return;
            }
        }
        if (settings.debug) {
            DEBUG(F("scan..."));

            uint8_t error, address;
            uint16_t nDevices = 0;
            for (address = 1; address < 127; address++) {
                Wire.beginTransmission(address);
                error = Wire.endTransmission();

                if (error == 0) {
                    DEBUG.print(F("доступно устройство по адресу 0x"));
                    if (address < 16) DEBUG.print(F("0"));
                    DEBUG.print(address, HEX);
                    DEBUG.print(" (");
                    DEBUG.print(address);
                    DEBUG.println(")");

                    nDevices++;
                } else if (error != 2) {
                    DEBUG.print(F("error: ("));
                    DEBUG.print(error);
                    DEBUG.print(F(") "));
                    switch (error) {
                        case 1:
                            DEBUG.print(F("слишком большие данные не помещаются в буфер передачи"));
                            break;
                        case 2:
                            DEBUG.print(F("устройство не отвечает"));
                            break;
                        case 3:
                            DEBUG.print(F("ошибка при передаче данных"));
                            break;
                        case 4:
                            DEBUG.print(F("просто ошибка"));
                            break;
                        case 5:
                            DEBUG.print(F("вышел таймаут"));
                            break;

                        default:
                            DEBUG.print(F("хз, какая-то фигня"));
                            break;
                    }

                    DEBUG.print(F(",  по адресу 0x"));
                    DEBUG.print(F("0"));
                    DEBUG.println(address, HEX);
                }
            }
            if (nDevices == 0) {
                DEBUG(F("нет подключенных устройств"));
                i2c_avialable = false;
            }
            DEBUG("-------------------");
        }

        if (settings.rtc_snsr)
            initRTC();
        else
            available_rtc = false;

        ////////////////////////////////// инициализацие BME / BMP датчика
        if (settings.bmep_snsr) {
            // инициализация датчика бме280
            initBMP();
        } else {
            available_bmep = false;
        }

        ////////////////////////////////// инициализацие sht20 датчика
        if (settings.sht_snsr) {
            initSHT();

        } else
            available_sht = false;

        ////////////////////////////////// инициализацие aht датчика
        if (settings.aht_snsr) {
            initAHT();
        } else
            available_aht = false;

        /////////////////////////////////// инициализация ina219
        /*
        if (settings.ina_snsr) {
            uint8_t ina_conn = ina.begin(21, 22, settings.ADDR_INA);
            if (ina_conn == 0) {  // ina.begin(4, 5) // Для ESP32/ESP8266 можно указать пины I2C4, 5

                ina.setResolution(INA219_VBUS, INA219_RES_12BIT_X128);  // Напряжение в 12ти битном режиме + 4х кратное усреднение
                if (ina.getCalibration()) available_ina = true;

                DEBUG(SIMBOL_INFO, F("INIT INA219  ... ok"));

            } else {
                available_ina = false;
                DEBUG(SIMBOL_ERR, F("INIT INA219  ... failed"));
                // Wire.beginTransmission(settings.ADDR_INA);
                // uint8_t conn = Wire.endTransmission();
                DEBUG(SIMBOL_ERR, "err: ", ina_conn);
                switch (ina_conn) {
                    case 0:
                        DEBUG(SIMBOL_ERR, F("INIT INA219  ... ok"));
                        break;
                    case 1:
                        DEBUG(SIMBOL_ERR, F("INA219 Err:  DATA_TOO_LONG"));
                        break;
                    case 2:
                        DEBUG(SIMBOL_ERR, F("INIT Err:  RECEIVED_NACK_ON_ADDRESS"));
                        break;
                    case 3:
                        DEBUG(SIMBOL_ERR, F("INIT Err:  RECEIVED_NACK_ON_DATA"));
                        break;
                    case 4:
                        DEBUG(SIMBOL_ERR, F("INIT Err:  OTHER_ERROR"));
                        break;
                    case 5:
                        DEBUG(SIMBOL_ERR, F("INIT Err:  TIMEOUT"));
                        break;

                    default:
                        break;
                }
            }
        } else
            available_ina = false;
        */

        ////////////////////////////////// инициализация SCD40
        if (settings.scd40_snsr) {
            initSCD40();
        } else
            available_scd40 = false;

        delay(100);
    }
    bool initRTC() {
        if (!i2c_avialable) return false;
        if (rtc.begin(&Wire, settings.ADDR_RTC)) {
            available_rtc = true;
            DEBUG(SIMBOL_INFO, "INIT DS3231  ... ok");
            DEBUG(SIMBOL_NONE, "DS3231: " + rtc.dateToString() + " " + rtc.timeToString());
        } else {
            available_rtc = false;
            DEBUG(SIMBOL_ERR, "INIT DS3231  ... failed");
        }

        return available_rtc;
    }
    bool initSHT() {
        if (!i2c_avialable) return false;
        bool sht_bgn = sht.init();
        String errorStr;
        if (sht_bgn)
            errorStr = "INIT SHT   ... ok";
        else
            errorStr = "INIT SHT   ... failed ";

        sht_bgn ? DEBUG(SIMBOL_INFO, errorStr) : DEBUG(SIMBOL_ERR, errorStr);

        if (sht_bgn) {
            switch (sht.mSensorType) {
                case SHTSensor::SHT3X:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHT3x (стандартный адрес)"));
                    break;
                case SHTSensor::SHT3X_ALT:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHT3x (альтернативный адрес)"));
                    break;
                case SHTSensor::SHTC1:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHTC1 / SHTC3 / SHTW1 / SHTW2"));
                    break;
                case SHTSensor::SHT85:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHT85"));
                    break;
                case SHTSensor::SHT4X:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHT4x"));
                    break;
                case SHTSensor::SHT2X:
                    DEBUG(SIMBOL_NONE, F("Обнаружен: SHT2x"));
                    break;
                default:
                    DEBUG(SIMBOL_NONE, F("Обнаружен неизвестный/неподдерживаемый тип"));
                    break;
            }
            String seensr_temp_str = "Temp = " + String(sht.getTemperature()) + " °C; ";
            String seensr_hum_str = "Hum = " + String(sht.getHumidity()) + " %";
            DEBUG(SIMBOL_NONE, seensr_temp_str + seensr_hum_str);
            available_sht = true;
        } else
            available_sht = false;

        return available_sht;
    }
    bool initAHT() {
        if (!i2c_avialable) return false;
        aht.setType(AHT2x_SENSOR);
        aht.setAddress(settings.ADDR_AHT);

        bool aht_bgn = aht.begin();
        if (aht_bgn) {
            DEBUG(SIMBOL_INFO, "INIT AHT   ... ok");
            available_aht = true;

            String seensr_temp_str = "Temp = " + String(aht.readTemperature()) + " °C; ";
            String seensr_hum_str = "Hum = " + String(aht.readHumidity()) + " %";
            DEBUG(SIMBOL_NONE, seensr_temp_str + seensr_hum_str);
        } else {
            DEBUG(SIMBOL_ERR, "INIT AHT   ... failed");
            available_aht = false;
        }
        return available_aht;
    }
    bool initBMP() {
        if (!i2c_avialable) return false;
        if (bme.begin(settings.ADDR_BME_P)) {
            available_bmep = true;
            DEBUG(SIMBOL_INFO, "INIT BME/P 280  ... ok");

            String seensr_temp_str = "Temp = " + String(bme.readTemperature()) + " °C; ";
            String seensr_hum_str = "Hum = " + String(bme.readHumidity()) + " %; ";
            String seensr_press_str = "Hum = " + String(bme.readPressure()) + " Pa";
            DEBUG(SIMBOL_NONE, seensr_temp_str + seensr_hum_str + seensr_press_str);
        } else {
            available_bmep = false;
            DEBUG(SIMBOL_ERR, "INIT BME/P 280  ... failed");
        }

        return available_bmep;
    }
    bool initSCD40() {
        if (!i2c_avialable) return false;
        if (co2.begin()) {
            available_scd40 = true;
            DEBUG(SIMBOL_INFO, "INIT SCD40  ... ok");
            delay(500);
            // DEBUG(SIMBOL_INFO, F("INIT SCD40  ... ok"));
        } else {
            available_scd40 = false;
            // DEBUG(SIMBOL_ERR, F("INIT SCD40  ... failed"));
            DEBUG(SIMBOL_ERR, "INIT SCD40  ... failed");
        }

        return available_scd40;
    }

    bool getWeather() {
        _weatherFetchActive = true;
        printHeap("[WEATHER] перед запросом");
        saveWeatherCache();
        if (settings.weather != WEATHER_SOURCE_NONE && WiFi.status() != WL_CONNECTED) {
            DEBUG(SIMBOL_ERR, "[WEATHER] Нет подключения к Wi-Fi");
            setWeatherError(WEATHER_ERR_WIFI, "нет подключения к Wi-Fi");
            updateSensors();
            _weatherFetchActive = false;
            return false;
        }
        bool ok = false;
        int16_t errCode = WEATHER_ERR_NONE;
        String errStr = "";

        switch (settings.weather) {
            case 0:
                DEBUG(SIMBOL_ERR, "Получение погоды отключено!");
                clearWeatherError();
                break;
            case 1:
                DEBUG(SIMBOL_ERR, "[В разработке] Получение погоды от openweathermap.org не работает!");
                errCode = WEATHER_ERR_UNSUPPORTED;
                errStr = "источник OpenWeatherMap находится в разработке";
                break;
            case 2: {
                ok = getOpenMeteoWeather(errCode, errStr);
                break;
            }
            case 3: {
                ok = getMetNoWeather(errCode, errStr);
                break;
            }
            case 4: {
                ok = get7TimerWeather(errCode, errStr);
                break;
            }
            case 5: {
                ok = getWeatherApiWeather(errCode, errStr);
                break;
            }
            case 6: {
                ok = getVisualCrossingWeather(errCode, errStr);
                break;
            }

            default:
                errCode = WEATHER_ERR_UNKNOWN;
                errStr = "неизвестный источник погоды";
                break;
        }

        if (settings.weather != WEATHER_SOURCE_NONE) {
            if (ok) {
                clearWeatherError();
                om_weather_error = 0;
                om_weather_error_str = "";
            } else {
                if (errCode == WEATHER_ERR_NONE) errCode = WEATHER_ERR_UNKNOWN;
                setWeatherError(errCode, errStr);
                if (settings.weather == WEATHER_SOURCE_WEATHERAPI ||
                    settings.weather == WEATHER_SOURCE_VISUAL_CROSSING) {
                    om_weather_error = errCode;
                    om_weather_error_str = errStr;
                }
                DEBUG(SIMBOL_ERR, "[WEATHER] Причина ошибки: код ", errCode, ", ", errStr);
            }
        }

        if (ok && WxConditions[0].Dt > 0) {
            rtc_last_weather_time = WxConditions[0].Dt;
        }
        if (ok) {
            WxConditions[0].WeatherSource = settings.weather;
            saveWeatherCache();
            int32_t received = getSelectedClockUnix();
            if (received > 0) rtc_weather_received_time = received;
        } else {
            restoreWeatherCache();
        }

        updateSensors();
        _weatherFetchActive = false;
        printHeap("[WEATHER] выход из getWeather");
        return ok;
    }
    static bool appendUrlEncoded(char* dst, size_t cap, size_t& pos, const char* src) {
        static const char hexDigits[] = "0123456789abcdef";
        if (!dst || cap == 0) return false;
        for (const unsigned char* p = (const unsigned char*)src; p && *p; ++p) {
            unsigned char c = *p;
            char enc[3];
            size_t encLen = 1;
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
                enc[0] = (char)c;
            } else if (c == ' ') {
                enc[0] = '+';
            } else {
                enc[0] = '%';
                enc[1] = hexDigits[c >> 4];
                enc[2] = hexDigits[c & 0x0F];
                encLen = 3;
            }
            if (pos + encLen >= cap) return false;
            memcpy(dst + pos, enc, encLen);
            pos += encLen;
        }
        dst[pos] = '\0';
        return true;
    }
    bool getCityCoordinates(const char* cityName) {
        if (!IF_WIFI) {
            DEBUG(SIMBOL_ERR, "[GEO] Нет Wi-Fi");
            return false;
        }

        if (strlen(cityName) < 2) {
            DEBUG(SIMBOL_ERR, "[GEO] Слишком короткое название города");
            return false;
        }

        const char geoHost[] = "geocoding-api.open-meteo.com";
        char path[240];
        const char prefix[] = "/v1/search?name=";
        const size_t prefixLen = sizeof(prefix) - 1;
        memcpy(path, prefix, prefixLen);
        size_t pos = prefixLen;
        if (!appendUrlEncoded(path, sizeof(path), pos, cityName)) {
            DEBUG(SIMBOL_ERR, "[GEO] Слишком длинное название города");
            return false;
        }
        const char suffix[] = "&count=1&language=ru&format=json";
        const size_t suffixLen = sizeof(suffix) - 1;
        if (pos + suffixLen >= sizeof(path)) {
            DEBUG(SIMBOL_ERR, "[GEO] Слишком длинный запрос");
            return false;
        }
        memcpy(path + pos, suffix, suffixLen);
        pos += suffixLen;
        path[pos] = '\0';

        char url[304];
        snprintf(url, sizeof(url), "http://%s%s", geoHost, path);

        DEBUG(SIMBOL_INFO, "[GEO] Запрос координат для: ", cityName);
        DEBUG(SIMBOL_NONE, "[GEO] URL: ", url);

        static char payload[2048];
        size_t payloadLen = 0;
        int httpCode = 0;
        bool ok = false;

        if (geoHttpGet(geoHost, 80, path, payload, sizeof(payload), payloadLen, httpCode)) {
            if (settings.extra_debug) {
                DEBUG(SIMBOL_INFO, "Ответ: ", payload);
            }

            JsonDocument doc;
            DeserializationError error = deserializeJson(doc, payload, payloadLen);

            if (!error) {
                JsonArray results = doc["results"];

                if (results.size() > 0) {
                    JsonObject first = results[0];

                    float lat = first["latitude"] | 0.0;
                    float lon = first["longitude"] | 0.0;
                    char countryStr[128];
                    char adminStr[128];
                    geoCopyJsonText(first["country"], countryStr, sizeof(countryStr));
                    geoCopyJsonText(first["admin1"], adminStr, sizeof(adminStr));

                    // Проверка на валидные координаты
                    if (lat != 0.0 && lon != 0.0) {
                        settings.latitude = lat;
                        settings.longitude = lon;

                        // Опционально: можно сохранить полное название и страну для отображения
                        // const char* foundName   = first["name"]   | "Unknown";
                        // const char* countryCode = first["country_code"] | "";

                        DEBUG(SIMBOL_INFO, "[GEO] Координаты найдены!");

                        // === Сдвигаем старые города вниз ===
                        for (int i = 4; i > 0; i--) {
                            strlcpy(settings.last_city_owm[i], settings.last_city_owm[i - 1], sizeof(settings.last_city_owm[0]));
                            settings.last_city_lat[i] = settings.last_city_lat[i - 1];
                            settings.last_city_lon[i] = settings.last_city_lon[i - 1];
                        }

                        // === новый город ===
                        char foundCity[sizeof(settings.last_city_owm[0])];
                        geoCopyJsonText(first["name"], foundCity, sizeof(foundCity));
                        snprintf(settings.last_city_owm[0], sizeof(settings.last_city_owm[0]), "%s", foundCity);
                        toUpper_Case(settings.last_city_owm[0]);
                        settings.last_city_lat[0] = lat;
                        settings.last_city_lon[0] = lon;

                        //  основной city_om
                        strlcpy(settings.city_om, settings.last_city_owm[0], sizeof(settings.city_om));

                        sett.reload();

                        char countryCode[16];
                        geoCopyJsonText(first["country_code"], countryCode, sizeof(countryCode));
                        char latBuf[16];
                        char lonBuf[16];
                        snprintf(latBuf, sizeof(latBuf), "%.6f", (double)lat);
                        snprintf(lonBuf, sizeof(lonBuf), "%.6f", (double)lon);

                        DEBUG(SIMBOL_NONE, "[GEO] Страна: ", countryStr);
                        DEBUG(SIMBOL_NONE, "[GEO] Регион: ", adminStr);
                        DEBUG(SIMBOL_INFO, "[GEO] Город: ", settings.last_city_owm[0], " (", countryCode, ")");
                        DEBUG(SIMBOL_NONE, "[GEO] lat: ", latBuf);
                        DEBUG(SIMBOL_NONE, "[GEO] lon: ", lonBuf);

                        ok = true;

                        owm_weather_connected = false;  // чтобы следующая итерация погоды обновилась
                    } else {
                        DEBUG(SIMBOL_ERR, "[GEO] Координаты нулевые → город не найден корректно");
                        ok = false;
                    }
                } else {
                    DEBUG(SIMBOL_ERR, "[GEO] Город не найден (results пустой)");
                    ok = false;
                }
            } else {
                DEBUG(SIMBOL_ERR, "[GEO] Ошибка парсинга JSON: ", error.c_str());
                char preview[201];
                size_t previewLen = payloadLen < 200 ? payloadLen : 200;
                memcpy(preview, payload, previewLen);
                preview[previewLen] = '\0';
                DEBUG(SIMBOL_ERR, "[GEO] Ответ сервера: ", preview);  // первые 200 символов
                ok = false;
            }
        } else {
            DEBUG(SIMBOL_ERR, "[GEO] HTTP ошибка: ", httpCode);
            ok = false;
        }

        return ok;
    }

   private:
    int8_t _temp = 0;
    int8_t _hum = 0;
    uint16_t _press = 0;
    uint16_t _co2 = 0;

    // Функция для получения количества секунд с полуночи
    unsigned long secondsSinceMidnight() {
        return (unsigned long)hour * 3600UL + (unsigned long)minute * 60UL + second;
    }

    bool getOpenMeteoWeather(int16_t& errCode, String& errStr) {
        DEBUG(SIMBOL_WAR, "[WEATHER] Получаем погоду от Open-Meteo ---");
        byte Attempts = 1;
        bool RxWeather = false;
        errCode = WEATHER_ERR_NONE;
        errStr = "";

        while (RxWeather == false && Attempts <= 1) {
            WiFiClient client;  // wifi client object
            DEBUG("[WEATHER] Попытка: " + String(Attempts));
            if (RxWeather == false)
                RxWeather = ReceiveOpenMeteoWeather(client, settings.extra_debug, errCode, errStr);
            client.stop();
            count();
            Attempts++;
        }

        if (!RxWeather)
            DEBUG(SIMBOL_ERR, "[WEATHER] Ошибка получения погоды ----");

        return RxWeather;
    }
    bool getMetNoWeather(int16_t& errCode, String& errStr) {
        DEBUG(SIMBOL_WAR, "[WEATHER] Получаем погоду от MET.NO ---");
        byte Attempts = 1;
        bool RxWeather = false;
        errCode = WEATHER_ERR_NONE;
        errStr = "";

        while (RxWeather == false && Attempts <= 1) {
            DEBUG("[WEATHER] Попытка: " + String(Attempts));
            WiFiClient client;  // wifi client object
            if (RxWeather == false)
                RxWeather = ReceiveMetNoWeather(client, settings.extra_debug, errCode, errStr);
            client.stop();
            count();
            Attempts++;
        }

        if (!RxWeather)
            DEBUG(SIMBOL_ERR, "[WEATHER] Ошибка получения погоды ----");

        return RxWeather;
    }
    bool get7TimerWeather(int16_t& errCode, String& errStr) {
        DEBUG(SIMBOL_WAR, "[WEATHER] Получаем погоду от 7timer.info ---");
        byte Attempts = 1;
        bool RxWeather = false;
        errCode = WEATHER_ERR_NONE;
        errStr = "";

        while (RxWeather == false && Attempts <= 1) {
            DEBUG("[WEATHER] Попытка: " + String(Attempts));
            WiFiClient client;  // wifi client object
            if (RxWeather == false)
                RxWeather = Receive7TimerWeather(client, settings.extra_debug, errCode, errStr);
            client.stop();
            count();
            Attempts++;
        }

        if (!RxWeather)
            DEBUG(SIMBOL_ERR, "[WEATHER] Ошибка получения погоды ----");

        return RxWeather;
    }
    bool getWeatherApiWeather(int16_t& errCode, String& errStr) {
        DEBUG(SIMBOL_WAR, "[WEATHER] Получаем погоду от weatherapi.com ---");
        byte Attempts = 1;
        bool RxWeather = false;
        errCode = WEATHER_ERR_NONE;
        errStr = "";

        while (RxWeather == false && Attempts <= 1) {
            DEBUG("[WEATHER] Попытка: " + String(Attempts));
            WiFiClient client;  // wifi client object
            if (RxWeather == false)
                RxWeather = ReceiveWeatherApiWeather(client, settings.extra_debug, errCode, errStr);
            client.stop();
            count();
            Attempts++;
        }

        if (!RxWeather) {
            if (errCode == 0) errCode = WEATHER_ERR_UNKNOWN;
            DEBUG(SIMBOL_ERR, "[WEATHER] Ошибка получения погоды ----");
            if (errStr.length())
                DEBUG(SIMBOL_ERR, "[WEATHERAPI] ", errStr);
        }

        return RxWeather;
    }
    bool getVisualCrossingWeather(int16_t& errCode, String& errStr) {
        DEBUG(SIMBOL_WAR, "[WEATHER] Получаем погоду от visualcrossing.com ---");
        byte Attempts = 1;
        bool RxWeather = false;
        errCode = WEATHER_ERR_NONE;
        errStr = "";

        while (RxWeather == false && Attempts <= 1) {
            WiFiClient client;  // wifi client object
            DEBUG("[WEATHER] Попытка: " + String(Attempts));
            if (RxWeather == false)
                RxWeather = ReceiveVisualCrossingWeather(client, settings.extra_debug, errCode, errStr);
            client.stop();
            count();
            Attempts++;
        }

        if (!RxWeather) {
            if (errCode == 0) errCode = WEATHER_ERR_UNKNOWN;
            DEBUG(SIMBOL_ERR, "[WEATHER] Ошибка получения погоды ----");
            if (errStr.length())
                DEBUG(SIMBOL_ERR, "[VISUALCROSSING] ", errStr);
        }

        return RxWeather;
    }

    bool ReadSHT() {
        if (!available_sht || !settings.sht_snsr) {
            sht_temp = -99;
            sht_hum = 0;
            available_sht = false;
            return false;
        }

        uint8_t ok = sht.readSample();

        if (ok) {
            available_sht = true;
            sht_temp = sht.getTemperature();
            sht_hum = sht.getHumidity();
            DEBUG(SIMBOL_WAR, "[SHT] Данные получены!");
            DEBUG("[SHT] Temp: " + String(sht_temp) + " C");
            DEBUG("[SHT] Hum: " + String(sht_hum) + " %");

        } else {
            sht_temp = -99;
            sht_hum = 0;
            available_sht = false;
            DEBUG(SIMBOL_ERR, "[SENSOR] Error AHT - недоступен ");
        }

        return available_sht;
    }
    bool ReadAHT() {
        if (!available_aht || !settings.aht_snsr) {
            aht_temp = -99;
            aht_hum = 0;
            return false;
        }
        uint8_t err = aht.getStatus();

        if (err == 0) {
            available_aht = true;
            aht_temp = aht.readTemperature();
            aht_hum = aht.readHumidity();
            DEBUG(SIMBOL_WAR, "[AHT] Данные получены!");
            DEBUG("[AHT] Temp: " + String(aht_temp) + " C");
            DEBUG("[AHT] Hum: " + String(aht_hum) + " %");
        } else {
            aht_temp = -99;
            aht_hum = 0;

            available_aht = false;
            DEBUG(SIMBOL_ERR, "[SENSOR] Error AHT: ", err);
        }

        return available_aht;
    }
    bool ReadBMP() {
        if (!available_bmep || !settings.bmep_snsr) {
            bmep_temp = -99;
            bmep_hum = 0;
            bme_press = 0;
            return false;
        }

        int8_t tmp = bme.readTemperature();
        int8_t hum = bme.readHumidity();
        float press = bme.readPressure();
        press = pressureToMmHg(press);

        if (hum != 0) {
            available_bmep = true;
            bmep_temp = tmp;
            bmep_hum = hum;
            bme_press = (uint16_t)(press + 0.5f);
            DEBUG(SIMBOL_WAR, "[BME] Данные получены!");

            DEBUG("[BME] Temp: " + String(bmep_temp) + " C");
            DEBUG("[BME] Hum: " + String(bmep_hum) + " %");
            DEBUG("[BME] Press: " + String(bme_press) + " мм рт.ст.");

        } else {
            available_bmep = false;
            DEBUG(SIMBOL_ERR, "[SENSOR] Error BME/P - недоступен ");
            bmep_temp = -99;
            bmep_hum = 0;
            bme_press = 0;
        }

        return available_bmep;
    }

    bool ReadCD40(bool once = true) {
        if (!available_scd40 || !settings.scd40_snsr) {
            scd40_co2 = 0;
            scd40_temp = -99;
            scd40_hum = 0;
            return false;
        }

        DEBUG(SIMBOL_WAR, "[SCD40] Получаем данные ==============");
        delay(50);

        // Останавливаем все
        co2.stopPeriodicMeasurement();
        delay(600);

        // Запускаем периодические измерения
        co2.startPeriodicMeasurement();

        // Ждём первое измерение (максимум ~6-7 секунд)
        DEBUG("[SCD40] Ожидание измерения...");

        unsigned long startTime = millis();
        bool dataReady = false;

        while (millis() - startTime < 6000) {  // таймаут секунд обычно за 4 с небольшим секунды
            if (co2.getDataReadyStatus()) {
                dataReady = true;
                break;
            }
            delay(100);  // проверяем каждые 100 мс
        }
        DEBUG(SIMBOL_INFO, "[SCD40] Измерение заняло: ", millis() - startTime, "мс");

        // Проверяем готовность
        if (dataReady) {
            DEBUG(SIMBOL_WAR, "[SCD40] Данные получены!");

            if (co2.readMeasurement()) {
                scd40_co2 = co2.getCO2();
                scd40_temp = round(co2.getTemperature());
                scd40_hum = round(co2.getHumidity());

                DEBUG("[SCD40] CO2: " + String(scd40_co2) + " ppm");
                DEBUG("[SCD40] Temp: " + String(scd40_temp) + " C");
                DEBUG("[SCD40] Hum: " + String(scd40_hum) + " %");

                // Останавливаем периодические измерения
                co2.stopPeriodicMeasurement();
                return true;
            }
        }

        DEBUG(SIMBOL_ERR, "[SENSOR] SCD40 - Ошибка получения данных");
        scd40_co2 = 0;
        scd40_temp = -99;
        scd40_hum = 0;

        return false;
    }

} status;

void saveSensorCache() {
    rtc_sensor_cache.bmep_temp = status.bmep_temp;
    rtc_sensor_cache.bmep_hum = status.bmep_hum;
    rtc_sensor_cache.bme_press = status.bme_press;
    rtc_sensor_cache.sht_temp = status.sht_temp;
    rtc_sensor_cache.sht_hum = status.sht_hum;
    rtc_sensor_cache.scd40_temp = status.scd40_temp;
    rtc_sensor_cache.scd40_hum = status.scd40_hum;
    rtc_sensor_cache.scd40_co2 = status.scd40_co2;
    rtc_sensor_cache.aht_temp = status.aht_temp;
    rtc_sensor_cache.aht_hum = status.aht_hum;
    rtc_sensor_cache.pm1_0 = status.pm1_0;
    rtc_sensor_cache.pm2_5 = status.pm2_5;
    rtc_sensor_cache.pm10 = status.pm10;
    rtc_sensor_cache.mqtt_count = status.mqtt_count;
    rtc_sensor_cache.mqtt_temperature = status.mqtt_temperature;
    rtc_sensor_cache.mqtt_humidity = status.mqtt_humidity;
    rtc_sensor_cache.mqtt_pressure = status.mqtt_pressure;
    rtc_sensor_cache.mqtt_co2 = status.mqtt_co2;
    rtc_sensor_cache.mqtt_voc = status.mqtt_voc;
    rtc_sensor_cache.mqtt_pm1 = status.mqtt_pm1;
    rtc_sensor_cache.mqtt_pm25 = status.mqtt_pm25;
    rtc_sensor_cache.mqtt_pm10 = status.mqtt_pm10;
    rtc_sensor_cache.mqtt_connected = status.mqtt_connected;
    rtc_sensor_cache.owm_weather_connected = status.owm_weather_connected;
    rtc_sensor_cache.owm_weather_error = status.owm_weather_error;
    rtc_sensor_cache.om_weather_connected = status.om_weather_connected;
    rtc_sensor_cache.om_weather_error = status.om_weather_error;
    rtc_sensor_cache.weather_error_code = status.weather_error_code;
    rtc_sensor_cache.weather_error_source = status.weather_error_source;
    strlcpy(rtc_sensor_cache.weather_error_detail, status.weather_error_str.c_str(),
            sizeof(rtc_sensor_cache.weather_error_detail));
}

void restoreSensorCache() {
    status.bmep_temp = rtc_sensor_cache.bmep_temp;
    status.bmep_hum = rtc_sensor_cache.bmep_hum;
    status.bme_press = rtc_sensor_cache.bme_press;
    status.sht_temp = rtc_sensor_cache.sht_temp;
    status.sht_hum = rtc_sensor_cache.sht_hum;
    status.scd40_temp = rtc_sensor_cache.scd40_temp;
    status.scd40_hum = rtc_sensor_cache.scd40_hum;
    status.scd40_co2 = rtc_sensor_cache.scd40_co2;
    status.aht_temp = rtc_sensor_cache.aht_temp;
    status.aht_hum = rtc_sensor_cache.aht_hum;
    status.pm1_0 = rtc_sensor_cache.pm1_0;
    status.pm2_5 = rtc_sensor_cache.pm2_5;
    status.pm10 = rtc_sensor_cache.pm10;
    status.mqtt_count = rtc_sensor_cache.mqtt_count;
    status.mqtt_temperature = rtc_sensor_cache.mqtt_temperature;
    status.mqtt_humidity = rtc_sensor_cache.mqtt_humidity;
    status.mqtt_pressure = rtc_sensor_cache.mqtt_pressure;
    status.mqtt_co2 = rtc_sensor_cache.mqtt_co2;
    status.mqtt_voc = rtc_sensor_cache.mqtt_voc;
    status.mqtt_pm1 = rtc_sensor_cache.mqtt_pm1;
    status.mqtt_pm25 = rtc_sensor_cache.mqtt_pm25;
    status.mqtt_pm10 = rtc_sensor_cache.mqtt_pm10;
    status.mqtt_connected = rtc_sensor_cache.mqtt_connected;
    status.owm_weather_connected = rtc_sensor_cache.owm_weather_connected;
    status.owm_weather_error = rtc_sensor_cache.owm_weather_error;
    status.om_weather_connected = rtc_sensor_cache.om_weather_connected;
    status.om_weather_error = rtc_sensor_cache.om_weather_error;
    status.weather_error_code = rtc_sensor_cache.weather_error_code;
    status.weather_error_source = rtc_sensor_cache.weather_error_source;
    rtc_sensor_cache.weather_error_detail[sizeof(rtc_sensor_cache.weather_error_detail) - 1] = '\0';
    status.weather_error_str = String(rtc_sensor_cache.weather_error_detail);
    if (status.weather_error_source >= WEATHER_SOURCE_COUNT) {
        status.weather_error_source = WEATHER_SOURCE_NONE;
        status.weather_error_code = 0;
        status.weather_error_str = "";
    }
    status.updateSensors();
}

uint16_t weatherIntervalMinutes() {
    uint16_t minutes = status.get_quiet_mode() ? settings.sleep_duration_quiet_mode : settings.sleep_duration;
    if (minutes < 1) minutes = 1;
    return minutes;
}

uint16_t sensorIntervalMinutes() {
    uint16_t minutes = status.get_quiet_mode() ? settings.sensor_duration_quiet_mode : settings.sensor_duration;
    if (minutes < 1) minutes = 1;
    return minutes;
}

// OTA
void ota_init() {
    ArduinoOTA.setHostname(NETWORK_NAME);
    ArduinoOTA.onStart([]() {
        // led.on();
        DEBUG(SIMBOL_ERR, "==============================");
        DEBUG(SIMBOL_WAR, "==== OTA  UPDATE  STARTED ====");
        printOta();
        // printOta(0);
    });
    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        // led.tick();
        //  Serial.printf("progress: %u%%\r", (progress / (total / 100)));
        //  printOta(progress / (total / 100));
    });
    ArduinoOTA.onEnd([]() {
        // led.off();
        DEBUG(SIMBOL_INFO, "======== OTA FINISHED ========");
        DEBUG(SIMBOL_WAR, "========== RESTART  ==========");
        // printOta(225);
    });
    ArduinoOTA.onError([](ota_error_t error) {
        if (error == OTA_AUTH_ERROR)
            DEBUG(SIMBOL_ERR, "OTA update error: Auth Failed");
        else if (error == OTA_BEGIN_ERROR)
            DEBUG(SIMBOL_ERR, "OTA update error: Begin Failed");
        else if (error == OTA_CONNECT_ERROR)
            DEBUG(SIMBOL_ERR, "OTA update error: Connect Failed");
        else if (error == OTA_RECEIVE_ERROR)
            DEBUG(SIMBOL_ERR, "OTA update error: Receive Failed");
        else if (error == OTA_END_ERROR)
            DEBUG(SIMBOL_ERR, "OTA update error: End Failed");

        // printOta(224);
    });
    ArduinoOTA.begin();
}

// NTP
void ntp_init() {
    NTP.setHost(String(settings.ntp_host));
    // Сбрасываем состояние прошлого режима: иначе старый RTC или счётчик
    // времени продолжают влиять на новый источник.
    NTP.end();
    NTP.detachRTC();
    NTP.reset();

    switch (settings.internet_time) {
        case 0: {  // время получения погоды: NTP или RTC
            NTP.setGMT(settings.timeZone);
            if (settings.weather_time_from_ntp) {
                if (NTP.begin(settings.timeZone))
                    DEBUG(SIMBOL_INFO, "[NTP] Время получения погоды: интернет (", settings.ntp_host, ")");
                else
                    DEBUG(SIMBOL_ERR, "[NTP] Неудалось подключиться к: ", settings.ntp_host);
                NTP.updateNow();
            } else if (status.available_rtc) {
                Datime dt = rtc.getTime();
                if (!isValidClockDatime(dt)) {
                    DEBUG(SIMBOL_ERR, "[NTP] Время получения погоды: RTC не инициализирован (время не установлено)");
                } else {
                    NTP.attachRTC(rtc);
                    uint32_t _unix = dt.getUnix();
                    rtc.setUnix(_unix);
                    NTP.sync(_unix);
                    DEBUG(SIMBOL_INFO, "[NTP] Время получения погоды: часы (RTC)");
                }
            } else {
                DEBUG(SIMBOL_WAR, "[NTP] Время получения погоды: RTC недоступен");
            }
        } break;
        case 1:  // ntp сервер

            if (NTP.begin(settings.timeZone))
                DEBUG(SIMBOL_INFO, "[NTP] Cервер подключен: ", settings.ntp_host);
            else
                DEBUG(SIMBOL_ERR, "[NTP] Неудалось подключиться к: ", settings.ntp_host);

            NTP.updateNow();
            break;
        case 2:  // часы
            NTP.setGMT(settings.timeZone);
            if (status.available_rtc) {
                Datime dt = rtc.getTime();
                if (!isValidClockDatime(dt)) {
                    DEBUG(SIMBOL_ERR, "[NTP] RTC не инициализирован (время не установлено)");
                } else {
                    NTP.attachRTC(rtc);
                    uint32_t _unix = dt.getUnix();
                    rtc.setUnix(_unix);
                    NTP.sync(_unix);
                    DEBUG(SIMBOL_INFO, "[NTP] Используем время с модуля RTC");
                }
            } else {
                DEBUG(SIMBOL_WAR, "[NTP] RTC недоступен");
            }
            break;
        case 3: {  // время обновления погоды от сервера, без хода часов
            NTP.setGMT(0);
            DEBUG(SIMBOL_INFO, "[NTP] Время обновления погоды (от сервера, без хода часов)");
        } break;
        default:
            break;
    }

    NTP.tick();
}

// MQTT
#include "ha_mqtt.h"
WiFiClient esp;
HA_MQTT ha(esp);
bool mqtt_init(bool sleep = false) {
    DEBUG(SIMBOL_WAR, F("------------ MQTT -------------"));

    ha.setMaxAttempts(settings.count_mqtt);
    ha.setReconnectInterval(8000);
    ha.setSocketTimeout(3000);
    if (sleep) {
        int16_t sleep_time = status.get_quiet_mode() ? settings.sleep_duration_quiet_mode : settings.sleep_duration;
        ha.setKeepAlive(sleep_time * 60);
    } else
        ha.setKeepAlive(20);
    // ha.setWiFiTimeout(2500);

    ha.setServer(settings.mqtt_server, settings.mqtt_port);
    DEBUG(SIMBOL_INFO, "[MQTT] Сервер:" + String(settings.mqtt_server), " Порт: " + String(settings.mqtt_port));

    ha.setAuth(settings.mqtt_user, settings.mqtt_pass);
    DEBUG(SIMBOL_NONE, "[MQTT] Логин:" + String(settings.mqtt_user), " Пароль: " + String(settings.mqtt_pass));

    ha.setClient(settings.mqtt_client_name);
    DEBUG(SIMBOL_NONE, "[MQTT] Имя:" + String(settings.mqtt_client_name));

    ha.setTopics(settings.mqtt_topic_pub, settings.mqtt_topic_sub);
    DEBUG(SIMBOL_NONE, "[MQTT] Топик отправки:" + String(settings.mqtt_topic_pub));
    DEBUG(SIMBOL_NONE, "[MQTT] Топик подкиски:" + String(settings.mqtt_topic_sub));

    ha.reserveSensors(10);
    ha.addSensor("Температура", "temp", "°C", "temperature", 1);
    ha.addSensor("Влажность", "hum", "%", "humidity");
    ha.addSensor("Давление", "press", "mmHg", "pressure");

    ha.addSensor("CO₂", "co2", "ppm", "carbon_dioxide", 0);
    ha.addSensor("PM1", "pm1", "µg/m³", "pm1", 0);
    ha.addSensor("PM2.5", "pm2_5", "µg/m³", "pm25", 0);
    ha.addSensor("PM10", "pm10", "µg/m³", "pm10", 0);

    ha.addSensor("VOC", "voc", "ppb", "volatile_organic_compounds_parts", 0);
    ha.addSensor("Random", "random", "", "", 0);
    // ha.addSensor("Последнее обновление", "last_seen", "", "timestamp", 0);

    ha.onMessage([](String topic, String msg) {
        DEBUG(SIMBOL_WAR, "[MQTT][", NTP.timeToString(), "] Сообщение ==========");
        DEBUG(SIMBOL_INFO, "Топик: ", topic);
        DEBUG(SIMBOL_INFO, "Сообщение: ", msg);

        if (msg == "ping") DEBUG("pong");

        if (topic == String(settings.mqtt_topic_sub)) {
            DEBUG(SIMBOL_INFO, "Пришла подписка");

            JsonDocument doc;
            DeserializationError err = deserializeJson(doc, msg);
            int8_t mqtt_temperature = -99;
            int8_t mqtt_humidity;
            int16_t mqtt_pressure;
            int16_t mqtt_co2;
            int16_t mqtt_pm1;
            int16_t mqtt_pm25;
            int16_t mqtt_pm10;
            int16_t mqtt_voc;

            if (!err) {
                mqtt_temperature = doc["temp"] | -99;
                mqtt_humidity = doc["hum"] | 0;
                mqtt_pressure = doc["press"] | 0;
                mqtt_co2 = doc["co2"] | 0;
                mqtt_pm1 = doc["pm1"] | 0;
                mqtt_pm25 = doc["pm2_5"] | 0;
                mqtt_pm10 = doc["pm10"] | 0;
                mqtt_voc = doc["voc"] | 0;

            } else if (err) {
                DEBUG(SIMBOL_ERR, "[MQTT] Ошибка парсинга JSON: ", err.c_str());
                DEBUG(SIMBOL_ERR, "[MQTT] Ответ сервера: ", msg.substring(0, 200));  // первые 200 символов
            }

            status.mqtt_temperature = mqtt_temperature;
            status.mqtt_humidity = mqtt_humidity;
            status.mqtt_pressure = mqtt_pressure;
            status.mqtt_co2 = mqtt_co2;
            status.mqtt_voc = mqtt_voc;
            status.mqtt_pm1 = mqtt_pm1;
            status.mqtt_pm25 = mqtt_pm25;
            status.mqtt_pm10 = mqtt_pm10;
        }

        DEBUG(SIMBOL_WAR, "[MQTT] ==============================");
    });

    bool ok = ha.begin();

    if (ok) {
        DEBUG(SIMBOL_INFO, "[MQTT] Успешное подключение");
        uint8_t device_count = ha.getDevicesCount();

        if (device_count > 0) {
            DEBUG(SIMBOL_INFO, "[MQTT] Доступных устройств:", device_count);
            for (uint8_t i = 0; i < device_count; i++) {
                DEBUG(SIMBOL_NONE, "[MQTT] Топик устройства " + String(i + 1) + ": ", ha.getTopic(i));
            }
            // DEBUG(SIMBOL_NONE, "[MQTT] Список всех топиков: ", ha.getTopicsString());
        }

    } else
        DEBUG(SIMBOL_ERR, "[MQTT] Ошибка подключения!");

    return ok;
}
bool sendMqttData() {
    if (!settings.mqtt || !settings.send_mqtt || !(WIFI)) return false;
    DEBUG(SIMBOL_WAR, "[MQTT] Отправка данных ---");
    printHeap("[MQTT] перед отправкой");
    bool ok = ha.sendState([](gson::Str& doc) {
        doc["temp"] = status.get_temp();
        doc["hum"] = status.get_hum();

        doc["press"] = status.get_press();
        doc["co2"] = status.get_co2();
        doc["random"] = random(2000);
        // doc["last_seen"] = NTP.getUnix();
    });
    printHeap("[MQTT] после отправки");
    return ok;
}

//=========================================================================================//
// #include <pcf8574_esp.h>
// PCF857x pcf(settings.ADDR_PCF, &Wire);
// Прерывания для кнопок
// const uint8_t PIN_pcf_int = 19;  // пин прерывания для кнопок
volatile bool PCF_InterruptFlag = false;
// void IRAM_ATTR PCFInterrupt() { PCF_InterruptFlag = true; }

// Типы кнопок
#define PIN_btn 0
#define PCF_btn 1
#define PCF3_btn 2
#define PIN_btn_HIGH 3
#define PIN_btn_PULLUP 4
class BUTTON {
   public:
    // Состояния кнопки для release
    enum ButtonState {
        NO_ACTION = 0,
        PUSH = 1,
        CLICK = 2,
        HOLD = 3
    };

    // временные пороги
    BUTTON(uint8_t type,
           uint8_t pin,
           uint16_t debounceTime = DEBOUNCE_TIME,
           uint16_t holdTime = HOLD_TIME,
           uint16_t holdedTime = HOLDED_TIME) {
        _type = type;
        _pin = pin;
        _debounceTime = debounceTime;
        _holdTime = holdTime;
        _holdedTime = holdedTime;

        // Инициализация пинов в зависимости от типа
        if (_type == PIN_btn || _type == PIN_btn_HIGH) pinMode(_pin, INPUT);
        if (_type == PIN_btn_PULLUP) pinMode(_pin, INPUT_PULLUP);
    }

    // клик кнопокой
    bool click() {
        bool btnState = getButtonState();

        if (!btnState && !_flag && millis() - _tmr >= _debounceTime) {
            _flag = true;
            _tmr = millis();
            return true;
        }
        if (btnState && _flag) {
            resetInterruptFlags();
            _flag = false;
            _tmr = millis();
        }
        return false;
    }

    // Проверка удержания (1 секунда по умолчанию)
    // - возвращает тру каждые 1 секунду удержания
    bool hold() {
        bool btnState = getButtonState();

        if (!btnState && !_flag_hold && millis() - _tmr_hold >= _debounceTime) {
            _flag_hold = true;
            _tmr_hold = millis();
        }
        if (!btnState && _flag_hold && millis() - _tmr_hold >= _holdTime) {
            _flag_hold = false;
            return true;
        }
        if (btnState && _flag_hold) {
            resetInterruptFlags();
            _flag_hold = false;
        }
        return false;
    }

    // Проверка долгого удержания (15 секунд по умолчанию)
    // - возвращает тру каждые 15 секунд удержания
    bool holded() {
        bool btnState = getButtonState();

        if (!btnState && !_flag_holded && millis() - _tmr_holded >= _debounceTime) {
            _flag_holded = true;
            _tmr_holded = millis();
        }
        if (!btnState && _flag_holded && millis() - _tmr_holded >= _holdedTime) {
            _flag_holded = false;
            resetInterruptFlags();
            return true;
        }
        if (btnState && _flag_holded) {
            resetInterruptFlags();
            _flag_holded = false;
        }
        return false;
    }

    // Проверка, удерживается ли кнопка
    // - всегда возвращает тру после 15 секунд удержания (по умолчанию)
    // - длительность удержания равна длительности holded
    bool isHolded2() {
        bool btnState = getButtonState();

        // Если кнопка нажата и флаг не установлен, начинаем отсчет
        if (!btnState && !_flag_held_after && millis() - _tmr_held_after >= _debounceTime) {
            _flag_held_after = true;
            _tmr_held_after = millis();
        }
        // Если кнопка удерживается и прошло 10 секунд, возвращаем true
        if (!btnState && _flag_held_after && millis() - _tmr_held_after >= _holdedTime) {
            return true;
        }
        // Если кнопка отпущена, сбрасываем флаг
        if (btnState && _flag_held_after) {
            resetInterruptFlags();
            _flag_held_after = false;
            _tmr_held_after = millis();
        }
        return false;
    }

    // Проверка, удерживается ли кнопка
    //
    //---
    //- forcePcf - прочитать состояние кнопки с пцф напрямую
    //- - не вызывать в лупе, зависнит i2c
    //- - -
    //- всегда возвращает тру после 15 секунд удержания (по умолчанию)
    //- - длительность удержания равна длительности holdedTime
    bool isHolded(bool forcePcf = false) {
        bool btnState = getButtonState();

        // При первом запуске или forcePcf == true принудительно читаем состояние пина
        // так как читаем пин только по прерыванию (когда есть изменение статуса) то при запуске, если кнопка удерживается все равно вернет фелс
        // static bool firstRun = true;
        // if (firstRun && _type == PCF3_btn || forcePcf && _type == PCF3_btn) {
        //     btnState = pcf3.read(_pin);
        //     firstRun = false;
        // }

        // Если кнопка нажата и флаг не установлен, начинаем отсчет
        if (!btnState && !_flag_held_after && millis() - _tmr_held_after >= _debounceTime) {
            _flag_held_after = true;
            _tmr_held_after = millis();
        }
        // Если кнопка удерживается и прошло заданное время (_holdedTime), возвращаем true
        if (!btnState && _flag_held_after && millis() - _tmr_held_after >= _holdedTime) {
            return true;
        }
        // Если кнопка отпущена, сбрасываем флаг
        if (btnState && _flag_held_after) {
            resetInterruptFlags();
            _flag_held_after = false;
            _tmr_held_after = millis();
        }
        return false;
    }
    // Определение типа отпускания кнопки
    uint8_t release() {
        bool btnState = getButtonState();

        if (!btnState && !_flag_release && millis() - _tmr_release >= _debounceTime) {
            _flag_release = true;
            _tmr_release = millis();
        }
        if (btnState && _flag_release) {
            resetInterruptFlags();
            _flag_release = false;
            unsigned long duration = millis() - _tmr_release;
            if (duration >= _holdTime) return HOLD;
            if (duration >= _debounceTime) return CLICK;
            return PUSH;
        }
        return NO_ACTION;
    }

    // Проверка текущего состояния кнопки (нажата или нет)
    bool isPressed() {
        return !getButtonState();  // Инверсия, т.к. LOW = нажата
    }

   private:
    // Временные константы
    static const uint16_t DEBOUNCE_TIME = 50;       // Время антидребезга (мс)
    static const uint16_t HOLD_TIME = 1000;         // Время удержания (мс)
    static const uint16_t HOLDED_TIME = 15000;      // Время долгого удержания (мс)
    static const uint16_t HELD_AFTER_TIME = 10000;  // Время задержки (10 секунд) isHolded // неиспользуется

    uint8_t _pin;            // Номер пина
    uint8_t _type;           // Тип кнопки
    uint16_t _debounceTime;  // Настраиваемое время антидребезга
    uint16_t _holdTime;      // Настраиваемое время удержания
    uint16_t _holdedTime;    // Настраиваемое время долгого удержания

    unsigned long _tmr = 0;             // Таймер для click()
    bool _flag = false;                 // Флаг для click()
    unsigned long _tmr_hold = 0;        // Таймер для hold()
    bool _flag_hold = false;            // Флаг для hold()
    unsigned long _tmr_holded = 0;      // Таймер для holded()
    bool _flag_holded = false;          // Флаг для holded()
    unsigned long _tmr_held_after = 0;  // Таймер для isHolded()
    bool _flag_held_after = false;      // Флаг для isHolded()
    unsigned long _tmr_release = 0;     // Таймер для release()
    bool _flag_release = false;         // Флаг для release()

    // Получение состояния кнопки
    bool getButtonState() {
        bool btnState;
        switch (_type) {
            case PIN_btn:
            case PIN_btn_PULLUP:
                btnState = digitalRead(_pin);
                break;
            case PIN_btn_HIGH:
                btnState = !digitalRead(_pin);
                break;
            case PCF_btn:
                // btnState = PCF_InterruptFlag ? pcf.read(_pin) : HIGH;
                break;
                // case PCF3_btn:
                //     btnState = PCF3_btn_InterruptFlag ? pcf3.read(_pin) : HIGH;
                //     break;
            default:
                btnState = HIGH;  // По умолчанию не нажата
        }
        return btnState;
    }

    // Сброс флагов прерываний
    void resetInterruptFlags() {
        if (_type == PCF_btn) PCF_InterruptFlag = false;
        // if (_type == PCF3_btn) PCF3_btn_InterruptFlag = false;
    }
};

BUTTON knp_boot(PIN_btn_PULLUP, BUTTON_PIN);  //

class Gluonica {
   public:
    void InitialiseDisplay() {
        display.init(115200, true, 50, false);
        // display.init(); for older Waveshare HAT's
        DEBUG(SIMBOL_WAR, F("--------- INIT DISPLAY ---------"));

        SPI.end();
        SPI.begin();
        u8g2Fonts.begin(display);                   // connect u8g2 procedures to Adafruit GFX
        u8g2Fonts.setFontMode(1);                   // use u8g2 transparent mode (this is default)
        u8g2Fonts.setFontDirection(0);              // left to right (this is default)
        u8g2Fonts.setForegroundColor(GxEPD_BLACK);  // apply Adafruit GFX color
        u8g2Fonts.setBackgroundColor(GxEPD_WHITE);  // apply Adafruit GFX color
        display.fillScreen(GxEPD_WHITE);
        display.setFullWindow();
    }

    void Display() {
        DEBUG(SIMBOL_INFO, "[DISPLAY] Вывод на экран");

        display.fillScreen(GxEPD_WHITE);
        display.setFullWindow();

        updt_time();
        drawHeadingSection();             // Top line of the display
        drawMainWeatherSection(180, 70);  // Centre section of display for Location, temperature, Weather report, current Wx Symbol and wind direction
        drawForecastSection(233, 15);     // 3hr forecast boxes

        drawHomeSection();

        display.display(false);
    }

    void displayLogo() {
        u8g2Fonts.setFont(medium_gluon_font);
        display.drawBitmap(65, 90, logo, logo_w, logo_h, GxEPD_BLACK);
        drawString(65, 90 + 38, "ПОГОДНАЯ СТАНЦИЯ", LEFT);

        display.display(false);
    }
    void displayHost() {
        u8g2Fonts.setFont(big_gluon_font_20);

        display.drawBitmap(65 - 15, 90 + 38 + 44, wifi_bmp, wifi_w, wifi_h, GxEPD_BLACK);

        if (wifi.isAccessPoint()) {
            u8g2Fonts.setFont(big_gluon_font_20);
            drawString(65 + 38 - 15, 90 + 38 + 54, wifi.getSsid(), LEFT);

            u8g2Fonts.setFont(medium_gluon_font);
            drawString(65 + 38 - 15, 90 + 38 + 54 - 24, "ЗАПУЩЕНА ТОЧКА ДОСТУПА", LEFT);
            drawString(65 + 38 - 15, 90 + 38 + 54 + 22, "ПАРОЛЬ: " + String(settings.pass_ap), LEFT);

            display.display(true);
            delay(3000);
        } else {
            drawString(65 + 38 - 15, 90 + 38 + 54, "\x2A//:" + WiFi.localIP().toString(), LEFT);
            display.display(true);
            delay(1000);
        }
    }

    void displayOTA() {
        return;
        display.fillScreen(GxEPD_WHITE);
        u8g2Fonts.setFont(big_gluon_font_20);

        drawString(65, 90 + 38 + 54, "OTA UPDATE STARTED", LEFT);
        displayLogo();
    }
    // #########################################################################################
    const char* windDegToDirection(float winddirection) {
        int dir = int((winddirection / 22.5) + 0.5);
        static const char* Ord_direction[16] = {
            TXT_N.c_str(), TXT_NNE.c_str(), TXT_NE.c_str(), TXT_ENE.c_str(),
            TXT_E.c_str(), TXT_ESE.c_str(), TXT_SE.c_str(), TXT_SSE.c_str(),
            TXT_S.c_str(), TXT_SSW.c_str(), TXT_SW.c_str(), TXT_WSW.c_str(),
            TXT_W.c_str(), TXT_WNW.c_str(), TXT_NW.c_str(), TXT_NNW.c_str()};
        return Ord_direction[(dir % 16)];
    }

   private:
    // #########################################################################################
    void drawHeadingSection() {
        u8g2Fonts.setFont(medium_gluon_font);
        int16_t x = 0;
        if (status.weather_error) {
            display.fillCircle(4, 4, 4, GxEPD_RED);
            x += 12;
        }

        char heading[96];
        snprintf(heading, sizeof(heading), "%s  %s", time_str.c_str(), settings.city_om);
        drawString(x, 0, heading, LEFT);

        if (settings.show_weather_source) {
            const char* source_name = getWeatherSourceName(WxConditions[0].WeatherSource);
            if (source_name[0]) {
                // Источник выводим отдельным элементом: X считаем по ширине заголовка
                // (время + город) в пикселях с учётом UTF-8.
                const int16_t heading_width = u8g2Fonts.getUTF8Width(heading);
                const int16_t source_x = x + heading_width + WEATHER_SOURCE_GAP_PX;
                drawString(source_x, WEATHER_SOURCE_Y_OFFSET_PX, source_name, LEFT);
            }
        }
        drawString(SCREEN_WIDTH, 0, date_str, RIGHT);
    }
    // #########################################################################################
    void drawMainWeatherSection(int x, int y) {
        y += 4;
        displayDisplayWindSection(348, y - 6, WxConditions[0].Winddir, WxConditions[0].Windspeed, 40);
        displayWXicon(75, y + 4, WxConditions[0].Icon, LargeIcon);

        // u8g2Fonts.setFont(u8g2_font_7Segments_26x42_mn);//big_gluon_font_42
        u8g2Fonts.setFont(big_gluon_font_52);
        int8_t outside_temp = WxConditions[0].Temperature;
        drawTemperatureOutside(SCREEN_WIDTH / 2 + 8, y + 2, outside_temp);

        status.updateSensors();
        u8g2Fonts.setFont(medium_gluon_font);
        uint16_t pressure_mmHg = status.get_press();  // round(WxConditions[0].Pressure * 0.75006);

        drawPressureAndTrend(SCREEN_WIDTH / 2, y + 22, pressure_mmHg, WxConditions[0].Trend);  // тренд один фиг из погоды
    }
    // #########################################################################################
    void drawForecastSection(int x, int y) {
        // почасовой прогноз
        for (int r = 0; r < max_readings; r++) {
            hourly_rain_readings[r] = WxForecast[r].Precipitation;
            hourly_temperature_readings[r] = WxForecast[r].Temperature;
            //  hourly_snow_readings[r] = WxForecast[r].Snowfall;
            //  hourly_pressure_readings[r] = WxForecast[r].Pressure;
        }
        // подневной прогноз
        for (int r = 0; r < max_dayly_readings; r++) {
            daily_rain_readings[r] = Daily[r].Precipitation;
            // daily_snow_readings[r] = Daily[r].Snowfall;
            daily_max_temperature_readings[r] = round(Daily[r].High);
            daily_min_temperature_readings[r] = round(Daily[r].Low);
        }

        // display.drawLine(0, y + 172, SCREEN_WIDTH, y + 172, GxEPD_BLACK);
        //  u8g2Fonts.setFont(u8g2_font_cu12_t_cyrillic);
        //  drawString(SCREEN_WIDTH / 2, y + 180, TXT_FORECAST_VALUES, CENTER);
        // u8g2Fonts.setFont(u8g2_font_tom_thumb_4x6_mf );
        // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);

        if (precipTestMode != 0) {
            float test_vals[5] = {0};
            if (precipTestMode == 1) {
                for (int i = 0; i < 5; i++) test_vals[i] = settings.precip_hour[i];

                drawHourlyTempChart(20, 134, 178, 90, 10, 30, hourly_temperature_readings, max_readings, autoscale_on, false);

                display.drawFastVLine(200, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(201, 134, 90, GxEPD_BLACK);

                drawHourlyRainChart(200, 134, 175, 90, 0, 5, test_vals, 5, false, true, true);
            } else {
                for (int i = 0; i < 5; i++) test_vals[i] = settings.precip_day[i];

                drawTempChart(20, 134, 178, 90, 10, 30, TXT_TEMPERATURE_C, daily_max_temperature_readings, daily_min_temperature_readings, max_dayly_readings, autoscale_on, false);

                display.drawFastVLine(200, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(201, 134, 90, GxEPD_BLACK);

                drawRainChart(200, 134, 175, 90, 0, 5, TXT_RAINFALL_MM, test_vals, 5, false, true, true);
            }
            return;
        }

        if (settings.hourly_weather_charts) {
            if (WxConditions[0].WeatherSource == WEATHER_SOURCE_7TIMER) {
                // 7Timer CIVIL отдаёт точки с шагом 3 часа — рисуем отдельные
                // графики на ближайшие 24 часа (до 8 точек).
                float st_temp[8] = {0};
                float st_rain[8] = {0};
                int st_dt[8] = {0};
                int st_count = 0;
                const int tzOffset = settings.timeZone * 3600;
                const int nowLocal = weatherPseudoLocalNow(tzOffset, WxConditions[0].Dt);
                const int cutoff = weatherLocalHourStart(nowLocal);
                for (int r = 0; r < max_readings && st_count < 8; r++) {
                    const int dt = WxForecast[r].Dt;
                    if (dt <= 0) continue;
                    if (cutoff > 0 && dt < cutoff) continue;
                    st_dt[st_count] = dt;
                    st_temp[st_count] = WxForecast[r].Temperature;
                    st_rain[st_count] = WxForecast[r].Precipitation;
                    st_count++;
                }
                if (st_count == 0) {
                    // Запасной вариант, если текущее время ещё не известно.
                    for (int r = 0; r < max_readings && st_count < 8; r++) {
                        if (WxForecast[r].Dt <= 0) continue;
                        st_dt[st_count] = WxForecast[r].Dt;
                        st_temp[st_count] = WxForecast[r].Temperature;
                        st_rain[st_count] = WxForecast[r].Precipitation;
                        st_count++;
                    }
                }

                if (st_count >= 2) {
                    drawThreeHourTempChart(20, 134, 178, 90, 10, 30, st_temp, st_dt, st_count, autoscale_on, false);
                }

                // display.drawFastVLine(199, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(200, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(201, 134, 90, GxEPD_BLACK);

                if (st_count >= 2) {
                    drawThreeHourRainChart(200, 134, 175, 90, 0, 0, st_rain, st_dt, st_count, autoscale_on, true);
                }
            } else {
                drawHourlyTempChart(20, 134, 178, 90, 10, 30, hourly_temperature_readings, max_readings, autoscale_on, false);

                // display.drawFastVLine(199, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(200, 134, 90, GxEPD_BLACK);
                display.drawFastVLine(201, 134, 90, GxEPD_BLACK);

                drawHourlyRainChart(200, 134, 175, 90, 0, 0, hourly_rain_readings, max_readings, autoscale_on, true);
            }
        } else {
            drawTempChart(20, 134, 178, 90, 10, 30, TXT_TEMPERATURE_C, daily_max_temperature_readings, daily_min_temperature_readings, max_dayly_readings, autoscale_on, false);

            // display.drawFastVLine(199, 134, 90, GxEPD_BLACK);
            display.drawFastVLine(200, 134, 90, GxEPD_BLACK);
            display.drawFastVLine(201, 134, 90, GxEPD_BLACK);

            drawRainChart(200, 134, 175, 90, 0, 0, TXT_RAINFALL_MM, daily_rain_readings, max_dayly_readings, autoscale_on, true);
        }
    }

    String getRainLevelStr(float mm) {
        if (mm < 1.0) return "";            // почти нет
        if (mm < 5.0) return "СЛАБЫЙ";      // 1–5 мм
        if (mm < 15.0) return "УМЕРЕННЫЙ";  // 5–15 мм
        if (mm < 30.0) return "СИЛЬНЫЙ";    // 15–30 мм
        return "ЛИВЕНЬ";                    // 30+ мм
    }
    //- 0 - почти нет
    //- 1 - СЛАБЫЙ
    //- 2 - УМЕРЕННЫЙ
    //- 3 - СИЛЬНЫЙ
    //- 4 - ЛИВЕНЬ
    uint8_t getRainLevel(float mm) {
        if (mm < 1.0) return 0;   // почти нет
        if (mm < 5.0) return 1;   // 1–5 мм
        if (mm < 15.0) return 2;  // 5–15 мм
        if (mm < 30.0) return 3;  // 15–30 мм
        return 4;                 // 30+ мм
    }

    const char* getPrecipDescription(float precip_mm, float rain_mm, float snow_mm) {
        const float* rain_thr = settings.precip_text;
        const float* snow_thr = settings.precip_snow;

        // В некоторых источниках Rainfall хранит общие осадки вместе со снегом.
        // В этом случае вычитаем снег в водном эквиваленте (Snowfall / 10).
        if (snow_mm > 0.0f && fabsf(rain_mm - precip_mm) < 0.01f) {
            rain_mm = precip_mm - snow_mm / 10.0f;
            if (rain_mm < 0.0f) rain_mm = 0.0f;
        }

        const bool snow_present = snow_mm >= snow_thr[0];
        const bool rain_present = rain_mm >= rain_thr[0];

        if (!snow_present && !rain_present) return "БЕЗ ОСАДКОВ";
        if (snow_present && rain_present) return "СНЕГ С ДОЖДЁМ";

        if (snow_present) {
            if (snow_mm >= snow_thr[3]) return "СИЛЬНЫЙ СНЕГОПАД";
            if (snow_mm >= snow_thr[2]) return "СНЕГОПАД";
            if (snow_mm >= snow_thr[1]) return "УМЕРЕННЫЙ СНЕГ";
            return "СЛАБЫЙ СНЕГ";
        }

        // Только дождь.
        if (rain_mm >= rain_thr[4]) return "ЛИВЕНЬ";
        if (rain_mm >= rain_thr[3]) return "СИЛЬНЫЙ ДОЖДЬ";
        if (rain_mm >= rain_thr[2]) return "УМЕРЕННЫЙ ДОЖДЬ";
        if (rain_mm >= rain_thr[1]) return "СЛАБЫЙ ДОЖДЬ";
        return "ДОЖДИК";
    }

    // Уровень осадков по порогам: 0 — ниже первого, 1..5 — уровни.
    uint8_t precipLevel(float mm, const float* thr) {
        for (uint8_t i = 0; i < 5; i++) {
            if (mm < thr[i]) return i;
        }
        return 5;
    }

    // #########################################################################################
    void drawHomeSection() {
        drawHome(7, 295);
        // drawString(x, y, "\x27", LEFT, true);

        u8g2Fonts.setFont(big_gluon_font_42);
        int16_t pos_x = 67;

        int8_t inside_temp = status.get_temp();
        drawTemperatureInside(pos_x, 245 + 42, inside_temp);

        char tmp_str[16];
        snprintf(tmp_str, sizeof(tmp_str), "%d \x24", (int)inside_temp);
        int16_t w_x = u8g2Fonts.getUTF8Width(tmp_str);

        int8_t inside_hum = status.get_hum();
        drawHumunditiInside(w_x + pos_x, 245 + 42, inside_hum);

        u8g2Fonts.setFont(big_gluon_font_20);
        int16_t inside_co2 = status.get_co2();
        drawCo2Inside(400 - 6, 245 + 20, inside_co2);

        char co2str[24];
        snprintf(co2str, sizeof(co2str), "\x27 %d \x23", (int)inside_co2);

        uint8_t w = u8g2Fonts.getUTF8Width(co2str);

        display.drawFastHLine(400 - 6 - w, 245 + 32, w + 1, GxEPD_RED);
        display.drawFastHLine(400 - 6 - w, 245 + 32 + 1, w + 1, GxEPD_RED);

        /////////////////////// ===================
        drawAstronomySection(400 - 11 - w, 274);
    }
    // x/y - координаты нижнего левого угла
    void drawHome(int x, int y) {
        y -= 42;
        // Время в секундах с начала эпохи (локальное, уже с учётом часового пояса)
        time_t now = (time_t)getDayNightUnix();    // + settings.timeZone * 3600;
                                                   // time_t now = time(NULL);
        time_t sunrise = WxConditions[0].Sunrise;  // + WxConditions[0].Timezone;
        time_t sunset = WxConditions[0].Sunset;    // + WxConditions[0].Timezone;
                                                   //
                                                   // // Получаем сегодняшнюю полночь (начало текущих суток)
                                                   // struct tm* tm_now = localtime(&now);
                                                   // tm_now->tm_hour = 0;
                                                   // tm_now->tm_min = 0;
                                                   // tm_now->tm_sec = 0;
                                                   // time_t today_midnight = mktime(tm_now);
                                                   //
                                                   // now += WxConditions[0].Timezone;

        // Определяем состояние
        uint8_t night_state;
        DEBUG(SIMBOL_CUSTOM, "------ Время ------");
        DEBUG(SIMBOL_INFO, "NTP: ", ConvertUnixTime(now));
        DEBUG(SIMBOL_INFO, "weather: ", ConvertUnixTime(WxConditions[0].Dt));
        DEBUG(SIMBOL_INFO, "sunrise: ", ConvertUnixTime(sunrise));
        DEBUG(SIMBOL_INFO, "sunset: ", ConvertUnixTime(sunset));
        DEBUG(SIMBOL_CUSTOM, "-------------------");

        if (now >= sunrise && now < sunset) {
            night_state = 0;  // День
            DEBUG("[День]");
        } else if (now >= sunset) {
            night_state = 1;  // После заката (вечер + ночь до полуночи)
            DEBUG("[Вечер]");
        } else {
            // now < sunrise  →  это уже после полуночи сегодняшнего дня
            night_state = 2;  // Раннее утро / до восхода
            DEBUG("[Ночь]");
        }

        bool icy_cold = (WxConditions[0].Temperature < 0);
        bool heat = (WxConditions[0].Temperature > 25);
        bool stuffy = (status.get_co2() > 1000);
        bool is_new_year = false;

        icy_cold ? y -= 10 : y += 0;

        if (icy_cold) {
            switch (night_state) {
                    // день
                case 0: {
                    if (stuffy)
                        display.drawBitmap(x, y, home_cold_day_stuffy, home_cold_w, home_cold_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_cold_day, home_cold_w, home_cold_h, GxEPD_BLACK);
                } break;
                // вечер
                case 1: {
                    if (stuffy)
                        display.drawBitmap(x, y, home_cold_evening_stuffy, home_cold_w, home_cold_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_cold_evening, home_cold_w, home_cold_h, GxEPD_BLACK);
                } break;
                // ночь
                case 2: {
                    if (stuffy)
                        display.drawBitmap(x, y, home_cold_night_stuffy, home_cold_w, home_cold_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_cold_night, home_cold_w, home_cold_h, GxEPD_BLACK);
                } break;
                default:
                    break;
            }

            if (is_new_year) display.drawBitmap(x, y, new_year, new_year_w, new_year_h, GxEPD_RED);
        } else {
            switch (night_state) {
                    // день
                case 0: {
                    if (heat) {
                        display.drawBitmap(x, y - 10, beach_heat, beach_heat_w, beach_heat_h, GxEPD_BLACK);
                        break;
                    }
                    if (stuffy)
                        display.drawBitmap(x, y, home_day_stuffy, home_w, home_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_day, home_w, home_h, GxEPD_BLACK);

                } break;
                // вечер
                case 1: {
                    if (stuffy)
                        display.drawBitmap(x, y, home_evening_stuffy, home_w, home_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_evening, home_w, home_h, GxEPD_BLACK);
                } break;
                // ночь
                case 2: {
                    if (stuffy)
                        display.drawBitmap(x, y, home_night_stuffy, home_w, home_h, GxEPD_BLACK);
                    else
                        display.drawBitmap(x, y, home_night, home_w, home_h, GxEPD_BLACK);
                } break;
                default:
                    break;
            }

            if (is_new_year) display.drawBitmap(x, y - 10, new_year, new_year_w, new_year_h, GxEPD_RED);
        }
    }
    // #########################################################################################

    // #########################################################################################
    void displayDisplayWindSection(int x, int y, float angle, float windspeed, int Cradius) {
        arrow(x, y, Cradius - 24, angle, 10, 12, true);  // Show wind direction on outer circle of width and length
        u8g2Fonts.setFont(gluon_font);
        int dxo, dyo, dxi, dyi;

        // display.fillCircle(x, y, Cradius + 1, GxEPD_BLACK); // Draw compass circle
        // display.fillCircle(x, y, Cradius - 2, GxEPD_WHITE); // Draw compass circle

        // display.drawCircle(x, y, Cradius - 1, GxEPD_BLACK); // Draw compass circle
        // display.drawCircle(x, y, Cradius, GxEPD_BLACK);     // Draw compass circle
        // display.drawCircle(x, y, Cradius + 1, GxEPD_BLACK); // Draw compass circle

        display.fillCircle(x, y, Cradius * 0.7, GxEPD_BLACK);      // Draw compass circle
        display.fillCircle(x, y, Cradius * 0.7 - 2, GxEPD_WHITE);  // Draw compass circle

        display.drawCircle(x, y, Cradius * 0.7 - 6, GxEPD_BLACK);  // Draw compass inner circle
        // display.drawCircle(x, y, Cradius * 0.7, GxEPD_BLACK); // Draw compass inner circle
        // display.drawCircle(x, y, Cradius * 0.7 - 2, GxEPD_BLACK); // Draw compass inner circle

        for (float a = 0; a < 360; a = a + 22.5) {
            dxo = Cradius * cos((a - 90) * PI / 180);
            dyo = Cradius * sin((a - 90) * PI / 180);
            dxi = dxo * 0.9;
            dyi = dyo * 0.9;
            display.drawLine(dxo + x, dyo + y, dxi + x, dyi + y, GxEPD_BLACK);
            switch ((uint16_t)a) {
                case 0:
                    display.drawLine(dxo + x + 1, dyo + y + 2, dxi + x + 1, dyi + y + 2, GxEPD_BLACK);
                    break;
                case 90:
                    display.drawLine(dxo + x - 2, dyo + y - 1, dxi + x - 2, dyi + y - 1, GxEPD_BLACK);
                    break;
                case 180:
                    display.drawLine(dxo + x - 1, dyo + y - 2, dxi + x - 1, dyi + y - 2, GxEPD_BLACK);
                    break;
                case 270:
                    display.drawLine(dxo + x + 2, dyo + y + 1, dxi + x + 2, dyi + y + 1, GxEPD_BLACK);
                    break;

                default:
                    break;
            }
            dxo = dxo * 0.7;
            dyo = dyo * 0.7;
            dxi = dxo * 0.9;
            dyi = dyo * 0.9;
            display.drawLine(dxo + x, dyo + y, dxi + x, dyi + y, GxEPD_BLACK);
        }
        drawString(x, y - Cradius - 11, TXT_N, CENTER);
        drawString(x, y + Cradius + 2, TXT_S, CENTER);
        drawString(x - Cradius - 6, y - 5, TXT_W, CENTER);
        drawString(x + Cradius + 6, y - 6, TXT_E, CENTER);
        // drawString(x - 2, y - 20, windDegToDirection(angle), CENTER);
        // drawString(x + 3, y + 12, String(angle, 0) + "°", CENTER);
        u8g2Fonts.setFont(medium_gluon_font);
        drawString(x, y - 4, String(round(windspeed), 0) + " м/с", CENTER, true);
    }

    // #########################################################################################
    void drawTemperatureOutside(int x, int y, int8_t temp) {
        char text[24];
        snprintf(text, sizeof(text), "%s%d\x24", temp > 0 ? "+" : "", temp);
        drawString(x, y, text, CENTER, true);
    }
    // #########################################################################################
    void drawPressureAndTrend(int x, int y, uint16_t pressure, const char* slope) {
        bool hasPressure = pressure > 0;
        char text[32];
        if (hasPressure)
            snprintf(text, sizeof(text), "%u мм", pressure);
        else
            strlcpy(text, "--", sizeof(text));
        drawString(x, y, text, CENTER);
        if (!hasPressure) return;

        uint16_t w = u8g2Fonts.getUTF8Width(text);

        // x = x + 44;
        x += w / 2 + 8;
        y += 4;

        if (strcmp(slope, "+") == 0) {
            display.drawLine(x, y, x + 4, y - 4, GxEPD_BLACK);
            display.drawLine(x + 1, y, x + 4 + 1, y - 4, GxEPD_BLACK);

            display.drawLine(x + 4, y - 4, x + 8, y, GxEPD_BLACK);
            display.drawLine(x + 4 + 1, y - 4, x + 8 + 1, y, GxEPD_BLACK);
        } else if (strcmp(slope, "0") == 0) {
            display.drawLine(x + 4, y - 4, x + 8, y, GxEPD_BLACK);
            display.drawLine(x + 4 + 1, y - 4, x + 8 + 1, y, GxEPD_BLACK);

            display.drawLine(x + 4, y + 4, x + 8, y, GxEPD_BLACK);
            display.drawLine(x + 4 + 1, y + 4, x + 8 + 1, y, GxEPD_BLACK);
        } else if (strcmp(slope, "-") == 0) {
            display.drawLine(x, y, x + 4, y + 4, GxEPD_BLACK);
            display.drawLine(x + 1, y, x + 4 + 1, y + 4, GxEPD_BLACK);

            display.drawLine(x + 4, y + 4, x + 8, y, GxEPD_BLACK);
            display.drawLine(x + 4 + 1, y + 4, x + 8 + 1, y, GxEPD_BLACK);
        }
    }
    // #########################################################################################
    void displayPrecipitationSection(int x, int y) {
        display.drawRect(x, y - 1, 167, 56, GxEPD_BLACK);  // precipitation outline
        // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);
        if (WxForecast[1].Rainfall > 0.005) {                                           // Ignore small amounts
            drawString(x + 5, y + 15, String(WxForecast[1].Rainfall, 2) + "mm", LEFT);  // Only display rainfall total today if > 0
            addraindrop(x + 65, y + 16, 7);
        }
        if (WxForecast[1].Snowfall > 0.005)                                                      // Ignore small amounts
            drawString(x + 5, y + 35, String(WxForecast[1].Snowfall, 2) + "mm" + " * *", LEFT);  // Only display snowfall total today if > 0
    }
    // #########################################################################################
    void drawAstronomySection(int x, int y) {
        u8g2Fonts.setFont(gluon_font);
        char sunrise[6];
        char sunset[6];
        char line[32];
        ConvertUnixTime(WxConditions[0].Sunrise, sunrise, sizeof(sunrise));
        ConvertUnixTime(WxConditions[0].Sunset, sunset, sizeof(sunset));
        snprintf(line, sizeof(line), "%s %s", sunrise, TXT_SUNRISE.c_str());
        drawString(400 - 6, y + 4, line, RIGHT);
        snprintf(line, sizeof(line), "%s %s", sunset, TXT_SUNSET.c_str());
        drawString(400 - 6, y + 11, line, RIGHT);
        // time_t now = time(NULL);
        //
        // struct tm* now_utc = gmtime(&now);
        // const int day_utc = now_utc->tm_mday;
        // const int month_utc = now_utc->tm_mon + 1;
        // const int year_utc = now_utc->tm_year + 1900;

        const int day_utc = day;
        const int month_utc = month;
        const int year_utc = year;

        drawString(400 - 6, y + 18, moonPhase(day_utc, month_utc, year_utc), RIGHT);

        int8_t _hemisphere = settings.latitude > 0 ? NORTH : SOUTH;  //

        drawMoon(x, y, day_utc, month_utc, year_utc, (settings.internet_time == 0 || settings.internet_time == 3) ? _hemisphere : settings.hemisphere);
    }
    // #########################################################################################
    void drawMoon(int x, int y, int dd, int mm, int yy, int8_t hemisphere) {
        const int diameter = 16;
        double Phase = NormalizedMoonPhase(dd, mm, yy);

        if (hemisphere == SOUTH) Phase = 1 - Phase;
        // Draw dark part of moon
        display.fillCircle(x + diameter - 1, y + diameter, diameter / 2 + 1, GxEPD_RED);
        const int number_of_lines = 90;
        for (double Ypos = 0; Ypos <= 45; Ypos++) {
            double Xpos = sqrt(45 * 45 - Ypos * Ypos);
            // Determine the edges of the lighted part of the moon
            double Rpos = 2 * Xpos;
            double Xpos1, Xpos2;
            if (Phase < 0.5) {
                Xpos1 = -Xpos;
                Xpos2 = (Rpos - 2 * Phase * Rpos - Xpos);
            } else {
                Xpos1 = Xpos;
                Xpos2 = (Xpos - 2 * Phase * Rpos + Rpos);
            }
            // Draw light part of moon
            double pW1x = (Xpos1 + number_of_lines) / number_of_lines * diameter + x;
            double pW1y = (number_of_lines - Ypos) / number_of_lines * diameter + y;
            double pW2x = (Xpos2 + number_of_lines) / number_of_lines * diameter + x;
            double pW2y = (number_of_lines - Ypos) / number_of_lines * diameter + y;
            double pW3x = (Xpos1 + number_of_lines) / number_of_lines * diameter + x;
            double pW3y = (Ypos + number_of_lines) / number_of_lines * diameter + y;
            double pW4x = (Xpos2 + number_of_lines) / number_of_lines * diameter + x;
            double pW4y = (Ypos + number_of_lines) / number_of_lines * diameter + y;
            display.drawLine(pW1x, pW1y, pW2x, pW2y, GxEPD_WHITE);
            display.drawLine(pW3x, pW3y, pW4x, pW4y, GxEPD_WHITE);
        }
        display.drawCircle(x + diameter - 1, y + diameter, diameter / 2 + 1, GxEPD_RED);
    }
    // #########################################################################################
    const char* moonPhase(int d, int m, int y) {
        int c, e;
        double jd;
        int b;
        if (m < 3) {
            y--;
            m += 12;
        }
        ++m;
        c = 365.25 * y;
        e = 30.6 * m;
        jd = c + e + d - 694039.09; /* jd is total days elapsed */
        jd /= 29.53059;             /* divide by the moon cycle (29.53 days) */
        b = jd;                     /* int(jd) -> b, take integer part of jd */
        jd -= b;                    /* subtract integer part to leave fractional part of original jd */
        b = jd * 8 + 0.5;           /* scale fraction from 0-8 and round by adding 0.5 */
        b = b & 7;                  /* 0 and 8 are the same phase so modulo 8 for 0 */

        int8_t _hemisphere = settings.latitude > 0 ? NORTH : SOUTH;  //
        // if (settings.internet_time != 0 && settings.internet_time != 3) _hemisphere = settings.hemisphere;

        if (_hemisphere == SOUTH) b = 7 - b;
        if (b == 0) return TXT_MOON_NEW.c_str();              // New;              0%  illuminated
        if (b == 1) return TXT_MOON_WAXING_CRESCENT.c_str();  // Waxing crescent; 25%  illuminated
        if (b == 2) return TXT_MOON_FIRST_QUARTER.c_str();    // First quarter;   50%  illuminated
        if (b == 3) return TXT_MOON_WAXING_GIBBOUS.c_str();   // Waxing gibbous;  75%  illuminated
        if (b == 4) return TXT_MOON_FULL.c_str();             // Full;            100% illuminated
        if (b == 5) return TXT_MOON_WANING_GIBBOUS.c_str();   // Waning gibbous;  75%  illuminated
        if (b == 6) return TXT_MOON_THIRD_QUARTER.c_str();    // Third quarter;   50%  illuminated
        if (b == 7) return TXT_MOON_WANING_CRESCENT.c_str();  // Waning crescent; 25%  illuminated
        return "";
    }
    // #########################################################################################
    void arrow(int x, int y, int asize, float aangle, int pwidth, int plength, bool red) {
        float dx = (asize + 28) * cos((aangle - 90) * PI / 180) + x;  // calculate X position
        float dy = (asize + 28) * sin((aangle - 90) * PI / 180) + y;  // calculate Y position
        float x1 = 0;
        float y1 = plength;
        float x2 = pwidth / 2;
        float y2 = pwidth / 2;
        float x3 = -pwidth / 2;
        float y3 = pwidth / 2;
        float angle = aangle * PI / 180;
        float xx1 = x1 * cos(angle) - y1 * sin(angle) + dx;
        float yy1 = y1 * cos(angle) + x1 * sin(angle) + dy;
        float xx2 = x2 * cos(angle) - y2 * sin(angle) + dx;
        float yy2 = y2 * cos(angle) + x2 * sin(angle) + dy;
        float xx3 = x3 * cos(angle) - y3 * sin(angle) + dx;
        float yy3 = y3 * cos(angle) + x3 * sin(angle) + dy;
        display.fillTriangle(xx1, yy1, xx3, yy3, xx2, yy2, red ? GxEPD_RED : GxEPD_BLACK);
    }
    // #########################################################################################
    void displayWXicon(int x, int y, const char* IconName, bool IconSize) {
        DEBUG(IconName);
        if (strcmp(IconName, "01d") == 0 || strcmp(IconName, "01n") == 0)
            Sunny(x, y, IconSize, IconName);
        else if (strcmp(IconName, "02d") == 0 || strcmp(IconName, "02n") == 0)
            MostlySunny(x, y, IconSize, IconName);
        else if (strcmp(IconName, "03d") == 0 || strcmp(IconName, "03n") == 0)
            Cloudy(x, y, IconSize, IconName);
        else if (strcmp(IconName, "04d") == 0 || strcmp(IconName, "04n") == 0)
            MostlyCloudy(x, y, IconSize, IconName);
        else if (strcmp(IconName, "09d") == 0 || strcmp(IconName, "09n") == 0)
            ChanceRain(x, y, IconSize, IconName);
        else if (strcmp(IconName, "10d") == 0 || strcmp(IconName, "10n") == 0)
            Rain(x, y, IconSize, IconName);
        else if (strcmp(IconName, "11d") == 0 || strcmp(IconName, "11n") == 0)
            Tstorms(x, y, IconSize, IconName);
        else if (strcmp(IconName, "13d") == 0 || strcmp(IconName, "13n") == 0)
            Snow(x, y, IconSize, IconName);
        else if (strcmp(IconName, "50d") == 0)
            Haze(x, y, IconSize, IconName);
        else if (strcmp(IconName, "50n") == 0)
            Fog(x, y, IconSize, IconName);
        else
            Nodata(x, y, IconSize, IconName);
    }

    // #########################################################################################
    void drawTemperatureInside(int x, int y, int8_t temp) {
        char text[16];
        snprintf(text, sizeof(text), "%d\x24", (int)temp);
        drawString(x, y, text, LEFT, true);
    }
    void drawHumunditiInside(int x, int y, int8_t hum) {
        char text[16];
        snprintf(text, sizeof(text), "%d\x25", (int)hum);
        drawString(x, y, text, LEFT, false);
    }
    void drawCo2Inside(int x, int y, int16_t co_2) {
        char text[24];
        snprintf(text, sizeof(text), "\x27 %d \x23", (int)co_2);
        drawString(x, y, text, RIGHT, false);
    }

    // #########################################################################################
    void drawBattery(int x, int y) {
        uint8_t percentage = 100;
        float voltage = analogRead(35) / 4096.0 * 7.46;
        if (voltage > 1) {  // Only display if there is a valid reading
            DEBUG("Voltage = " + String(voltage));
            percentage = 2836.9625 * pow(voltage, 4) - 43987.4889 * pow(voltage, 3) + 255233.8134 * pow(voltage, 2) - 656689.7123 * voltage + 632041.7303;
            if (voltage >= 4.20) percentage = 100;
            if (voltage <= 3.50) percentage = 0;
            display.drawRect(x + 15, y - 12, 19, 10, GxEPD_BLACK);
            display.fillRect(x + 34, y - 10, 2, 5, GxEPD_BLACK);
            display.fillRect(x + 17, y - 10, 15 * percentage / 100.0, 6, GxEPD_BLACK);
            drawString(x + 65, y - 11, String(percentage) + "%", RIGHT);
            // drawString(x + 13, y + 5,  String(voltage, 2) + "v", CENTER);
        }
    }
    // #########################################################################################

    /* (C) D L BIRD
        Эта функция рисует график на бумажном/TFT/LCD дисплее, используя данные из массива, содержащего данные для отображения в виде графика.
        Переменная 'max_readings' определяет максимальное количество элементов данных для каждого массива. Вызовите его, используя следующие параметрические данные:
        x_pos - положение оси x в верхнем левом углу графика
        y_pos - положение графика в верхнем левом углу по оси y, например, 100, 200, при этом график будет отображаться на 100 пикселей вдоль и на 200 пикселей вниз от верхнего левого края экрана
        ширина - ширина графика в пикселях
        height - высота графика в пикселях
        Y1_Max - устанавливает масштаб отображаемых данных, например, значение 5000 означает масштабирование всех данных по оси Y не более чем на 5000
        data_array1 анализируется по значению, внешне они могут называться как угодно иначе, например, внутри процедуры это называется data_array1, но внешне может быть temperature_readings
        auto_scale - логическое значение (TRUE или FALSE), которое включает или выключает автоматическое масштабирование по оси Y
        barchart_on - логическое значение (TRUE или FALSE), которое переключает режим рисования между столбчатыми и линейчатыми графиками
        barchart_colour - задает цвет заголовка и построения графика
        Если вызывается со значением Y!_Max равным 500 и данные никогда не превышают 500, то автоматическое масштабирование сохранит масштаб 0-500 Y, если включено, масштаб увеличивается / уменьшается в соответствии с данными.
        auto_scale_margin, например, если установлено значение 1000, то автоматическое масштабирование увеличивает масштаб на 1000 шагов.
    */
    // Единый формат подписи порога осадков.
    String precipThresholdLabel(float value) {
        if (value < 5.0f) return String(value, 1);
        return String((int)round(value));
    }

    void drawRainChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max, String title, float DataArray[], int readings, boolean auto_scale, bool right, bool test_bands = false) {
        float current_percip = Daily[0].Precipitation;
        float current_rain = Daily[0].Rainfall;
        float current_snow = Daily[0].Snowfall;
        const char* percip_str = getPrecipDescription(current_percip, current_rain, current_snow);
        u8g2Fonts.setFont(medium_gluon_font);
        if (test_bands)
            drawString(x_pos + 4, y_pos - 10, "ТЕСТ: СУТОЧНЫЕ", LEFT);
        else
            drawString(x_pos + 4, y_pos - 10, percip_str, LEFT);

        // В тестовом режиме каждый порог занимает свою равную полосу:
        // верх столбца — граница следующего порога, поэтому видны все уровни.
        if (test_bands) {
            Y1Min = 0;
            Y1Max = (float)readings;
        }

#define auto_scale_margin 0  // Sets the autoscale increment, so axis steps up in units of e.g. 3
#define y_minor_axis 5       // 5 y-axis division markers
        float maxYscale = -10000;
        float minYscale = 10000;
        int last_x, last_y;
        float x1, y1, x2, y2;
        if (auto_scale == true && !test_bands) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] >= maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] <= minYscale) minYscale = DataArray[i];
            }
            maxYscale = round(maxYscale + auto_scale_margin);
            Y1Max = round(maxYscale + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale);
        }
        // Draw the graph
        last_x = x_pos + 1;
        last_y = y_pos + (Y1Max - constrain(DataArray[1], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight;

        u8g2Fonts.setFont(gluon_font);  //

        // Draw the data
        for (int gx = 0; gx < readings; gx++) {
            uint8_t level;
            if (test_bands) {
                // Уровень и высота задаются номером полосы, а не значением в мм.
                level = (uint8_t)(gx + 1);
                y2 = y_pos + (float)(readings - level) * gheight / readings + 1;
            } else {
                y2 = y_pos + (Y1Max - constrain(DataArray[gx], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;
                level = precipLevel(DataArray[gx], settings.precip_day);
            }
            // Значение на нижней границе шкалы даёт y2 = y_pos + gheight + 1.
            // Ограничиваем верх столбца, чтобы высоты ниже не становились отрицательными.
            if (y2 > y_pos + gheight) y2 = y_pos + gheight - 2;

            x2 = x_pos + gx * (gwidth / readings) + 4;
            // gx==0 ? x2 + 2 : x2
            switch (level) {
                case 5: {  //  ливень: двойная красная рамка, чёрная заливка
                    int height_bar_rect = y_pos + gheight - y2 + 2;
                    int height_bar_rect2 = height_bar_rect - 1;
                    int height_bar_fill = height_bar_rect2 - 2;

                    display.drawRect(x2, y2, (gwidth / readings) - 4, height_bar_rect, GxEPD_RED);
                    display.drawRect(x2 + 1, y2 + 1, (gwidth / readings) - 6, height_bar_rect2, GxEPD_RED);
                    if (height_bar_fill > 0)
                        display.fillRect(x2 + 2, y2 + 2, (gwidth / readings) - 8, height_bar_fill, GxEPD_BLACK);

                    DEBUG(SIMBOL_INFO, "[CHART][" + String(gx) + "] Precipitation (mm): ", DataArray[gx]);
                } break;
                case 4: {  // сильный дождь: чёрная рамка, красная заливка
                    int height_bar_rect = y_pos + gheight - y2 + 2;
                    int height_bar_fill = height_bar_rect - 2;

                    if (height_bar_fill > 0)
                        display.fillRect(x2 + 1, y2 + 1, (gwidth / readings) - 6, height_bar_fill, GxEPD_RED);
                    display.drawRect(x2, y2, (gwidth / readings) - 4, height_bar_rect, GxEPD_BLACK);

                    DEBUG(SIMBOL_INFO, "[CHART][" + String(gx) + "] Precipitation (mm): ", DataArray[gx]);
                } break;
                case 3: {  // умеренный дождь
                    int height_bar_rect = y_pos + gheight - y2 + 2;
                    int height_bar_fill = height_bar_rect - 2;

                    display.drawRect(x2, y2, (gwidth / readings) - 4, height_bar_rect, GxEPD_BLACK);
                    if (height_bar_fill > 0)
                        drawGridBar(x2, y2 + 1, (gwidth / readings) - 4 - 1, height_bar_fill, GxEPD_RED, 3);

                    DEBUG(SIMBOL_INFO, "[CHART][" + String(gx) + "] Precipitation (mm): ", DataArray[gx]);
                } break;
                case 2: {  // слабый дождь
                    int height_bar_rect = y_pos + gheight - y2 + 2;
                    int height_bar_fill = height_bar_rect - 2;

                    display.drawRect(x2, y2, (gwidth / readings) - 4, height_bar_rect, GxEPD_BLACK);
                    if (height_bar_fill > 0)
                        drawGridBar(x2, y2 + 1, (gwidth / readings) - 4 - 1, height_bar_fill, GxEPD_BLACK, 8);

                    DEBUG(SIMBOL_INFO, "[CHART][" + String(gx) + "] Precipitation (mm): ", DataArray[gx]);
                } break;
                case 1: {  // почти нет дождя
                    int height_bar_rect = y_pos + gheight - y2 + 2;

                    display.drawRect(x2, y2, (gwidth / readings) - 4, height_bar_rect, GxEPD_BLACK);

                    DEBUG(SIMBOL_INFO, "[CHART][" + String(gx) + "] Precipitation (mm): ", DataArray[gx]);
                } break;
            }
            // display.drawRect(x2, y2, (gwidth / readings) - 4, y_pos + gheight - y2 + 2, GxEPD_BLACK);

            last_x = x2;
            last_y = y2;
        }
// Draw the Y-axis scale
#define number_of_dashes 30
        int16_t right_offset = 0;
        if (right)
            right_offset += (gwidth + 20);
        else
            right_offset = -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) display.drawFastHLine((x_pos + 8 + j * gwidth / number_of_dashes), y_pos + (gheight * spacing / y_minor_axis), gwidth / (2 * number_of_dashes), GxEPD_BLACK);
            }
            if (test_bands) {
                // Границы полос подписываем значениями порогов: сверху вниз t5..t1.
                int idx = readings - spacing;
                if (spacing > 0 && idx >= 0 && idx < readings) {
                    drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5,
                               precipThresholdLabel(DataArray[idx]), RIGHT);
                }
                continue;
            }
            if ((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing) < 5 || title == TXT_PRESSURE_IN) {
                drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01), 1), RIGHT);
                // DEBUG(SIMBOL_CUSTOM, "------------------------------------------------ 1 ",    String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01) ));
            } else {
                if (Y1Min < 1 && Y1Max < 10) {
                    drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01), 1), RIGHT);
                    // DEBUG(SIMBOL_CUSTOM, "------------------------------------------------ 2 ", String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01) ));
                } else {
                    drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01), 0), RIGHT);
                    // DEBUG(SIMBOL_CUSTOM, "------------------------------------------------ 3 ", String((Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing + 0.01) ));
                }
            }
        }

        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        if (test_bands) {
            // Под каждым столбцом — нижняя граница его уровня.
            int slot = gwidth / readings;
            for (int gx = 0; gx < readings; gx++) {
                int x_label = x_pos + gx * slot + 4 + (slot - 4) / 2;
                drawString(x_label, y_pos + gheight + 3, precipThresholdLabel(DataArray[gx]), CENTER);
            }
            return;
        }

        uint8_t day_for_print = weekDay;
        for (int i = 1; i < 8; i++) {
            int step = gwidth / 6 - 4;
            int x_label = (x_pos + 14) + ((i - 1) * step);

            if (i > 1 && ++day_for_print > 7) {
                day_for_print = 1;
            }

            drawString(x_label, y_pos + gheight + 3, weekday_D_shorty[day_for_print], CENTER);
        }
    }
    void drawGridBar(int rectX, int rectY, int rectW, int rectH, uint16_t color, int step = 3) {
        if (rectW <= 0 || rectH <= 0 || step <= 0) return;

        // границы прямоугольника
        int xStart = rectX;
        int yStart = rectY;
        int xEnd = rectX + rectW;
        int yEnd = rectY + rectH;

        // 1. линии, начинающиеся сверху
        for (int x = xStart; x <= xEnd; x += step) {
            int x1 = x;
            int y1 = yStart;

            int x2 = x;
            int y2 = yStart;

            // ведём линию вниз-вправо пока не выйдем за границы
            while (x2 < xEnd && y2 < yEnd) {
                x2++;
                y2++;
            }

            display.drawLine(x1, y1, x2, y2, color);
        }

        // 2. линии, начинающиеся слева
        for (int y = yStart; y <= yEnd; y += step) {
            int x1 = xStart;
            int y1 = y;

            int x2 = xStart;
            int y2 = y;

            while (x2 < xEnd && y2 < yEnd) {
                x2++;
                y2++;
            }

            display.drawLine(x1, y1, x2, y2, color);
        }
    }

    void drawTempChartMax(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max, String title, int16_t DataArray[], int readings, boolean auto_scale, boolean barchart_mode, bool right = false) {
#define auto_scale_margin 0
#define y_minor_axis 5

        float maxYscale = -10000;
        float minYscale = 10000;

        // === Автоматическое масштабирование ===
        if (auto_scale == true) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] > maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] < minYscale) minYscale = DataArray[i];
            }
            Y1Max = round(maxYscale + auto_scale_margin + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale) - 2.0;
        }

        u8g2Fonts.setFont(gluon_font);

        // === Линейный режим — теперь просто линия по дням ===
        float last_x = x_pos + 1;
        float last_y = y_pos + (Y1Max - constrain(DataArray[0], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

        for (int i = 1; i < readings; i++) {
            float x2 = x_pos + (float)i * gwidth / (readings - 1) + 1;
            float y2 = y_pos + (Y1Max - constrain(DataArray[i], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

            // Красная линия (максимумы/значения)
            display.drawLine(last_x, last_y, x2, y2, GxEPD_RED);
            display.drawLine(last_x + 1, last_y, x2 + 1, y2, GxEPD_RED);

            last_x = x2;
            last_y = y2;
        }

        // === Шкала Y (ось ординат) ===
#define number_of_dashes 30
        int16_t right_offset = -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            // Горизонтальные штрихи
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            // Значение на шкале
            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;

            String label;
            int int_value = round(raw_value);
            label = String(int_value);

            drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, label, RIGHT);
        }

        // === Нижняя линия графика ===
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        // === Подписи дней недели снизу ===
        uint8_t day_for_print = weekDay;

        for (int i = 1; i < 8; i++) {
            int step = gwidth / 6 - 4;
            int x_label = (x_pos + 14) + ((i - 1) * step);

            if (i > 1 && ++day_for_print > 7) {
                day_for_print = 1;
            }

            drawString(x_label, y_pos + gheight + 3, weekday_D_shorty[day_for_print], CENTER);
        }
    }

    void drawTempChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max, String title, int16_t DataArray[], int16_t DataMinArray[], int readings, boolean auto_scale, bool right = false) {
#define auto_scale_margin 0
#define y_minor_axis 5

        float maxYscale = -10000;
        float minYscale = 10000;

        // === Автоматическое масштабирование (по обоим массивам) ===
        if (auto_scale == true) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] > maxYscale) maxYscale = DataArray[i];
                if (DataMinArray[i] > maxYscale) maxYscale = DataMinArray[i];
                if (DataArray[i] < minYscale) minYscale = DataArray[i];
                if (DataMinArray[i] < minYscale) minYscale = DataMinArray[i];
            }
            Y1Max = round(maxYscale + auto_scale_margin + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale) - 2.0;
        }

        u8g2Fonts.setFont(gluon_font);

        // === Рисуем две линии по дням ===

        float last_max_x = x_pos + 1;
        float last_max_y = y_pos + (Y1Max - constrain(DataArray[0], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

        float last_min_x = x_pos + 1;
        float last_min_y = y_pos + (Y1Max - constrain(DataMinArray[0], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

        for (int i = 1; i < readings; i++) {
            float x2 = x_pos + (float)i * gwidth / (readings - 1) + 1;

            float y_max = y_pos + (Y1Max - constrain(DataArray[i], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;
            float y_min = y_pos + (Y1Max - constrain(DataMinArray[i], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

            // Красная линия — максимальная температура
            display.drawLine(last_max_x, last_max_y, x2, y_max, GxEPD_RED);
            display.drawLine(last_max_x + 1, last_max_y, x2 + 1, y_max, GxEPD_RED);

            // Чёрная линия — минимальная температура
            display.drawLine(last_min_x, last_min_y, x2, y_min, GxEPD_BLACK);
            display.drawLine(last_min_x + 1, last_min_y, x2 + 1, y_min, GxEPD_BLACK);

            last_max_x = x2;
            last_max_y = y_max;
            last_min_x = x2;
            last_min_y = y_min;
        }

        // === Шкала Y (ось ординат) ===
#define number_of_dashes 30
        int16_t right_offset = right ? (gwidth + 20) : -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            // Горизонтальные штрихи сетки
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            // Значение на шкале (всегда целое число для температуры)
            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;
            int16_t int_value = round(raw_value);
            String label = String(int_value);

            drawString(x_pos + right_offset,
                       y_pos + gheight * spacing / y_minor_axis - 5,
                       label, RIGHT);
        }

        // === Нижняя жирная линия графика ===
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        // === Подписи дней недели снизу ===
        uint8_t day_for_print = weekDay;

        for (int i = 1; i < 8; i++) {
            int step = gwidth / 6 - 4;
            int x_label = (x_pos + 14) + ((i - 1) * step);

            if (i > 1 && ++day_for_print > 7) {
                day_for_print = 1;
            }

            drawString(x_label, y_pos + gheight + 3, weekday_D_shorty[day_for_print], CENTER);
        }
    }

    // #########################################################################################
    // Подпись часа на оси почасового графика: текущий локальный час + смещение в часах.
    void drawHourlyAxisLabel(int x, int y, int hourOffset) {
        char label[4];
        int h = ((int)hour + hourOffset) % 24;
        if (h < 0) h += 24;
        snprintf(label, sizeof(label), "%02d", h);
        drawString(x, y, label, CENTER);
    }

    // Отдельный график температуры на ближайшие 24 часа.
    // Размеры и положение совпадают с недельным графиком.
    void drawHourlyTempChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max,
                             float DataArray[], int readings, boolean auto_scale, bool right = false) {
#define auto_scale_margin 0
#define y_minor_axis 5
#define number_of_dashes 30

        if (!DataArray || readings <= 1) return;

        float maxYscale = -10000;
        float minYscale = 10000;

        if (auto_scale == true) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] > maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] < minYscale) minYscale = DataArray[i];
            }
            Y1Max = round(maxYscale + auto_scale_margin + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale) - 2.0;
        }
        if (Y1Max <= Y1Min) Y1Max = Y1Min + 1.0f;

        u8g2Fonts.setFont(gluon_font);

        // Линия температуры по 24 почасовым точкам.
        float last_x = x_pos + 1;
        float last_y = y_pos + (Y1Max - constrain(DataArray[0], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

        for (int i = 1; i < readings; i++) {
            float x2 = x_pos + (float)i * gwidth / (readings - 1) + 1;
            float y2 = y_pos + (Y1Max - constrain(DataArray[i], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

            display.drawLine(last_x, last_y, x2, y2, GxEPD_RED);
            display.drawLine(last_x + 1, last_y, x2 + 1, y2, GxEPD_RED);

            last_x = x2;
            last_y = y2;
        }

        // Шкала Y и горизонтальная сетка.
        int16_t right_offset = right ? (gwidth + 20) : -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;
            char label[8];
            snprintf(label, sizeof(label), "%d", (int)round(raw_value));
            drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, label, RIGHT);
        }

        // Нижняя ось.
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        // Подписи снизу: каждая вторая часовая точка, начиная с текущего часа.
        for (int i = 0; i < readings; i += 2) {
            int x_label = (int)round(x_pos + (float)i * gwidth / (readings - 1) + 1);
            drawHourlyAxisLabel(x_label, y_pos + gheight + 3, i);
        }
    }

    // Отдельный график осадков на ближайшие 24 часа.
    // Размеры и положение совпадают с недельным графиком.
    void drawHourlyRainChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max,
                             float DataArray[], int readings, boolean auto_scale, bool right, bool test_bands = false) {
#define auto_scale_margin 0
#define y_minor_axis 5
#define number_of_dashes 30

        if (!DataArray || readings <= 0) return;

        float current_percip = Daily[0].Precipitation;
        float current_rain = Daily[0].Rainfall;
        float current_snow = Daily[0].Snowfall;
        const char* percip_str = getPrecipDescription(current_percip, current_rain, current_snow);
        u8g2Fonts.setFont(medium_gluon_font);
        if (test_bands)
            drawString(x_pos + 4, y_pos - 10, "ТЕСТ: ЧАСОВЫЕ", LEFT);
        else
            drawString(x_pos + 4, y_pos - 10, percip_str, LEFT);

        float maxYscale = -10000;
        float minYscale = 10000;
        if (auto_scale == true && !test_bands) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] >= maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] <= minYscale) minYscale = DataArray[i];
            }
            maxYscale = round(maxYscale + auto_scale_margin);
            Y1Max = round(maxYscale + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale);
        }
        // В тестовом режиме каждый порог занимает свою равную полосу:
        // верх столбца — граница следующего порога, поэтому видны все уровни.
        if (test_bands) {
            Y1Min = 0;
            Y1Max = (float)readings;
        }
        if (Y1Max <= Y1Min) Y1Max = Y1Min + 1.0f;

        u8g2Fonts.setFont(gluon_font);

        const int slot = gwidth / readings;
        if (slot <= 0) return;
        const int barWidth = slot > 2 ? slot - 2 : 1;

        // Столбцы осадков на каждый час.
        for (int gx = 0; gx < readings; gx++) {
            float val = DataArray[gx];
            uint8_t level;
            float y2f;
            if (test_bands) {
                level = (uint8_t)(gx + 1);
                y2f = y_pos + (float)(readings - level) * gheight / readings + 1;
            } else {
                level = precipLevel(val, settings.precip_hour);
                y2f = y_pos + (Y1Max - constrain(val, Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;
            }
            if (level == 0) continue;

            int y2 = (int)y2f;
            int x2 = x_pos + 4 + gx * slot;
            int barH = y_pos + gheight - y2 + 2;
            if (barH < 1) barH = 1;

            switch (level) {
                case 5:  // ливень: двойная красная рамка, чёрная заливка
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_RED);
                    if (barWidth > 2 && barH > 1) {
                        display.drawRect(x2 + 1, y2 + 1, barWidth - 2, barH - 1, GxEPD_RED);
                    }
                    if (barWidth > 4 && barH > 3) {
                        display.fillRect(x2 + 2, y2 + 2, barWidth - 4, barH - 3, GxEPD_BLACK);
                    }
                    break;
                case 4:  // сильный дождь: чёрная рамка, красная заливка
                    display.fillRect(x2, y2, barWidth, barH, GxEPD_RED);
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    break;
                case 3:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    if (barWidth > 2 && barH > 2) drawGridBar(x2 + 1, y2 + 1, barWidth - 2, barH - 2, GxEPD_RED, 3);
                    break;
                case 2:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    if (barWidth > 2 && barH > 2) drawGridBar(x2 + 1, y2 + 1, barWidth - 2, barH - 2, GxEPD_BLACK, 8);
                    break;
                case 1:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    break;
            }
        }

        // Шкала Y и горизонтальная сетка.
        int16_t right_offset = 0;
        if (right)
            right_offset += (gwidth + 20);
        else
            right_offset = -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            if (test_bands) {
                // Границы полос подписываем значениями порогов: сверху вниз t5..t1.
                int idx = readings - spacing;
                if (spacing > 0 && idx >= 0 && idx < readings) {
                    drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5,
                               precipThresholdLabel(DataArray[idx]), RIGHT);
                }
                continue;
            }

            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;
            char label[16];
            if (raw_value < 5.0f || (Y1Min < 1 && Y1Max < 10)) {
                snprintf(label, sizeof(label), "%.1f", raw_value + 0.01f);
            } else {
                snprintf(label, sizeof(label), "%d", (int)round(raw_value + 0.01f));
            }
            drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, label, RIGHT);
        }

        // Нижняя ось.
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        if (test_bands) {
            // Под каждым столбцом — нижняя граница его уровня.
            for (int i = 0; i < readings; i++) {
                int x_label = x_pos + 4 + i * slot + barWidth / 2;
                drawString(x_label, y_pos + gheight + 3, precipThresholdLabel(DataArray[i]), CENTER);
            }
        } else {
            // Подписи снизу: каждая вторая часовая точка, начиная с текущего часа.
            for (int i = 0; i < readings; i += 2) {
                int x_label = x_pos + 4 + i * slot + barWidth / 2;
                drawHourlyAxisLabel(x_label, y_pos + gheight + 3, i);
            }
        }
    }

    // #########################################################################################
    // 7Timer CIVIL отдаёт прогноз с шагом 3 часа, поэтому для него рисуем
    // отдельные графики: до 8 точек (ближайшие 24 часа) с подписями по
    // фактическому времени точки.
    void drawThreeHourAxisLabel(int x, int y, int pseudoLocalDt) {
        int h = 0;
        if (pseudoLocalDt > 0) h = (int)((pseudoLocalDt / 3600) % 24);
        char label[4];
        snprintf(label, sizeof(label), "%02d", h);
        drawString(x, y, label, CENTER);
    }

    void drawThreeHourTempChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max,
                                float DataArray[], int DtArray[], int readings, boolean auto_scale, bool right = false) {
#define auto_scale_margin 0
#define y_minor_axis 5
#define number_of_dashes 30

        if (!DataArray || !DtArray || readings <= 1) return;

        float maxYscale = -10000;
        float minYscale = 10000;

        if (auto_scale == true) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] > maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] < minYscale) minYscale = DataArray[i];
            }
            Y1Max = round(maxYscale + auto_scale_margin + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale) - 2.0;
        }
        if (Y1Max <= Y1Min) Y1Max = Y1Min + 1.0f;

        u8g2Fonts.setFont(gluon_font);

        // Линия температуры по 3-часовым точкам.
        float last_x = x_pos + 1;
        float last_y = y_pos + (Y1Max - constrain(DataArray[0], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

        for (int i = 1; i < readings; i++) {
            float x2 = x_pos + (float)i * gwidth / (readings - 1) + 1;
            float y2 = y_pos + (Y1Max - constrain(DataArray[i], Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;

            display.drawLine(last_x, last_y, x2, y2, GxEPD_RED);
            display.drawLine(last_x + 1, last_y, x2 + 1, y2, GxEPD_RED);

            last_x = x2;
            last_y = y2;
        }

        // Шкала Y и горизонтальная сетка.
        int16_t right_offset = right ? (gwidth + 20) : -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;
            char label[8];
            snprintf(label, sizeof(label), "%d", (int)round(raw_value));
            drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, label, RIGHT);
        }

        // Нижняя ось.
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        // Подписи снизу: фактическое время каждой 3-часовой точки.
        // Последнюю подпись сдвигаем левее, чтобы она не заходила на разделитель.
        for (int i = 0; i < readings; i++) {
            int x_label = (int)round(x_pos + (float)i * gwidth / (readings - 1) + 1);
            if (i == readings - 1) x_label = x_pos + gwidth - 9;
            drawThreeHourAxisLabel(x_label, y_pos + gheight + 3, DtArray[i]);
        }
    }

    void drawThreeHourRainChart(int x_pos, int y_pos, int gwidth, int gheight, float Y1Min, float Y1Max,
                                float DataArray[], int DtArray[], int readings, boolean auto_scale, bool right) {
#define auto_scale_margin 0
#define y_minor_axis 5
#define number_of_dashes 30

        if (!DataArray || !DtArray || readings <= 0) return;

        float current_percip = Daily[0].Precipitation;
        float current_rain = Daily[0].Rainfall;
        float current_snow = Daily[0].Snowfall;
        const char* percip_str = getPrecipDescription(current_percip, current_rain, current_snow);
        u8g2Fonts.setFont(medium_gluon_font);
        drawString(x_pos + 4, y_pos - 10, percip_str, LEFT);

        float maxYscale = -10000;
        float minYscale = 10000;
        if (auto_scale == true) {
            for (int i = 0; i < readings; i++) {
                if (DataArray[i] >= maxYscale) maxYscale = DataArray[i];
                if (DataArray[i] <= minYscale) minYscale = DataArray[i];
            }
            maxYscale = round(maxYscale + auto_scale_margin);
            Y1Max = round(maxYscale + 0.5);
            if (minYscale != 0) minYscale = round(minYscale - auto_scale_margin);
            Y1Min = round(minYscale);
        }
        if (Y1Max <= Y1Min) Y1Max = Y1Min + 1.0f;

        u8g2Fonts.setFont(gluon_font);

        const int slot = gwidth / readings;
        if (slot <= 0) return;
        const int barWidth = slot > 2 ? slot - 2 : 1;

        // Столбцы осадков за каждый 3-часовой интервал.
        for (int gx = 0; gx < readings; gx++) {
            float val = DataArray[gx];
            uint8_t level = precipLevel(val / 3.0f, settings.precip_hour);
            if (level == 0) continue;

            float y2f = y_pos + (Y1Max - constrain(val, Y1Min, Y1Max)) / (Y1Max - Y1Min) * gheight + 1;
            int y2 = (int)y2f;
            int x2 = x_pos + 4 + gx * slot;
            int barH = y_pos + gheight - y2 + 2;
            if (barH < 1) barH = 1;

            switch (level) {
                case 5:  // ливень: двойная красная рамка, чёрная заливка
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_RED);
                    if (barWidth > 2 && barH > 1) {
                        display.drawRect(x2 + 1, y2 + 1, barWidth - 2, barH - 1, GxEPD_RED);
                    }
                    if (barWidth > 4 && barH > 3) {
                        display.fillRect(x2 + 2, y2 + 2, barWidth - 4, barH - 3, GxEPD_BLACK);
                    }
                    break;
                case 4:  // сильный дождь: чёрная рамка, красная заливка
                    display.fillRect(x2, y2, barWidth, barH, GxEPD_RED);
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    break;
                case 3:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    if (barWidth > 2 && barH > 2) drawGridBar(x2 + 1, y2 + 1, barWidth - 2, barH - 2, GxEPD_RED, 3);
                    break;
                case 2:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    if (barWidth > 2 && barH > 2) drawGridBar(x2 + 1, y2 + 1, barWidth - 2, barH - 2, GxEPD_BLACK, 8);
                    break;
                case 1:
                    display.drawRect(x2, y2, barWidth, barH, GxEPD_BLACK);
                    break;
            }
        }

        // Шкала Y и горизонтальная сетка.
        int16_t right_offset = 0;
        if (right)
            right_offset += (gwidth + 20);
        else
            right_offset = -4;

        for (int spacing = 0; spacing <= y_minor_axis; spacing++) {
            for (int j = 0; j < number_of_dashes; j++) {
                if (spacing < y_minor_axis) {
                    display.drawFastHLine(
                        x_pos + 8 + j * gwidth / number_of_dashes,
                        y_pos + (gheight * spacing / y_minor_axis),
                        gwidth / (2 * number_of_dashes),
                        GxEPD_BLACK);
                }
            }

            float raw_value = Y1Max - (float)(Y1Max - Y1Min) / y_minor_axis * spacing;
            char label[16];
            if (raw_value < 5.0f || (Y1Min < 1 && Y1Max < 10)) {
                snprintf(label, sizeof(label), "%.1f", raw_value + 0.01f);
            } else {
                snprintf(label, sizeof(label), "%d", (int)round(raw_value + 0.01f));
            }
            drawString(x_pos + right_offset, y_pos + gheight * spacing / y_minor_axis - 5, label, RIGHT);
        }

        // Нижняя ось.
        display.drawFastHLine(x_pos, y_pos + gheight, gwidth + 3, GxEPD_BLACK);
        display.drawFastHLine(x_pos, y_pos + gheight + 1, gwidth + 3, GxEPD_BLACK);

        // Подписи снизу: фактическое время каждой 3-часовой точки.
        for (int i = 0; i < readings; i++) {
            int x_label = x_pos + 4 + i * slot + barWidth / 2;
            drawThreeHourAxisLabel(x_label, y_pos + gheight + 3, DtArray[i]);
        }
    }

    // #########################################################################################
    void drawString(int x, int y, const char* text, alignment align, bool RED = false) {
        int16_t x1, y1;  // the bounds of x,y and w and h of the variable 'text' in pixels.
        uint16_t w, h;
        display.setTextWrap(false);
        display.getTextBounds(text, x, y, &x1, &y1, &w, &h);

        w = u8g2Fonts.getUTF8Width(text);
        if (align == RIGHT) x = x - w;
        if (align == CENTER) x = x - w / 2;
        u8g2Fonts.setCursor(x, y + h);

        if (RED) {
            u8g2Fonts.setForegroundColor(GxEPD_RED);
        }
        u8g2Fonts.print(text);
        u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    }
    void drawString(int x, int y, const String& text, alignment align, bool RED = false) {
        drawString(x, y, text.c_str(), align, RED);
    }
    // #########################################################################################
    void drawStringMaxWidth(int x, int y, unsigned int text_width, String text, alignment align) {
        int16_t x1, y1;  // the bounds of x,y and w and h of the variable 'text' in pixels.
        uint16_t w, h;
        display.getTextBounds(text, x, y, &x1, &y1, &w, &h);
        w = u8g2Fonts.getUTF8Width(text.c_str());

        if (align == RIGHT) x = x - w;
        if (align == CENTER) x = x - w / 2;
        u8g2Fonts.setCursor(x, y);
        if (text.length() > text_width * 2) {
            // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);
            text_width = 42;
            y = y - 3;
        }
        u8g2Fonts.println(text.substring(0, text_width));
        if (text.length() > text_width) {
            u8g2Fonts.setCursor(x, y + h + 15);
            String secondLine = text.substring(text_width);
            secondLine.trim();  // Remove any leading spaces
            u8g2Fonts.println(secondLine);
        }
    }

    // #########################################################################################
    //  Symbols are drawn on a relative 10x10grid and 1 scale unit = 1 drawing unit
    void addcloud(int x, int y, int scale, int linesize) {
        // Draw cloud outer
        display.fillCircle(x - scale * 3, y, scale, GxEPD_BLACK);                               // Left most circle
        display.fillCircle(x + scale * 3, y, scale, GxEPD_BLACK);                               // Right most circle
        display.fillCircle(x - scale, y - scale, scale * 1.4, GxEPD_BLACK);                     // left middle upper circle
        display.fillCircle(x + scale * 1.5, y - scale * 1.3, scale * 1.75, GxEPD_BLACK);        // Right middle upper circle
        display.fillRect(x - scale * 3 - 1, y - scale, scale * 6, scale * 2 + 1, GxEPD_BLACK);  // Upper and lower lines
        // Clear cloud inner
        display.fillCircle(x - scale * 3, y, scale - linesize, GxEPD_WHITE);                                                    // Clear left most circle
        display.fillCircle(x + scale * 3, y, scale - linesize, GxEPD_WHITE);                                                    // Clear right most circle
        display.fillCircle(x - scale, y - scale, scale * 1.4 - linesize, GxEPD_WHITE);                                          // left middle upper circle
        display.fillCircle(x + scale * 1.5, y - scale * 1.3, scale * 1.75 - linesize, GxEPD_WHITE);                             // Right middle upper circle
        display.fillRect(x - scale * 3 + 2, y - scale + linesize - 1, scale * 5.9, scale * 2 - linesize * 2 + 2, GxEPD_WHITE);  // Upper and lower lines
    }
    // #########################################################################################
    void addraindrop(int x, int y, int scale) {
        display.fillCircle(x, y, scale / 2, GxEPD_BLACK);
        display.fillTriangle(x - scale / 2, y, x, y - scale * 1.2, x + scale / 2, y, GxEPD_BLACK);
        x = x + scale * 1.6;
        y = y + scale / 3;
        display.fillCircle(x, y, scale / 2, GxEPD_BLACK);
        display.fillTriangle(x - scale / 2, y, x, y - scale * 1.2, x + scale / 2, y, GxEPD_BLACK);
    }
    // #########################################################################################
    void addrain(int x, int y, int scale, bool IconSize) {
        if (IconSize == SmallIcon) scale *= 1.34;
        for (int d = 0; d < 4; d++) {
            addraindrop(x + scale * (7.8 - d * 1.95) - scale * 5.2, y + scale * 2.1 - scale / 6, scale / 1.6);
        }
    }
    // #########################################################################################
    void addsnow(int x, int y, int scale, bool IconSize) {
        int dxo, dyo, dxi, dyi;
        for (int flakes = 0; flakes < 5; flakes++) {
            for (int i = 0; i < 360; i = i + 45) {
                dxo = 0.5 * scale * cos((i - 90) * 3.14 / 180);
                dxi = dxo * 0.1;
                dyo = 0.5 * scale * sin((i - 90) * 3.14 / 180);
                dyi = dyo * 0.1;
                display.drawLine(dxo + x + flakes * 1.5 * scale - scale * 3, dyo + y + scale * 2, dxi + x + 0 + flakes * 1.5 * scale - scale * 3, dyi + y + scale * 2, GxEPD_BLACK);
            }
        }
    }
    // #########################################################################################
    void addtstorm(int x, int y, int scale) {
        y = y + scale / 2;
        for (int i = 0; i < 5; i++) {
            display.drawLine(x - scale * 4 + scale * i * 1.5 + 0, y + scale * 1.5, x - scale * 3.5 + scale * i * 1.5 + 0, y + scale, GxEPD_BLACK);
            if (scale != Small) {
                display.drawLine(x - scale * 4 + scale * i * 1.5 + 1, y + scale * 1.5, x - scale * 3.5 + scale * i * 1.5 + 1, y + scale, GxEPD_BLACK);
                display.drawLine(x - scale * 4 + scale * i * 1.5 + 2, y + scale * 1.5, x - scale * 3.5 + scale * i * 1.5 + 2, y + scale, GxEPD_BLACK);
            }
            display.drawLine(x - scale * 4 + scale * i * 1.5, y + scale * 1.5 + 0, x - scale * 3 + scale * i * 1.5 + 0, y + scale * 1.5 + 0, GxEPD_BLACK);
            if (scale != Small) {
                display.drawLine(x - scale * 4 + scale * i * 1.5, y + scale * 1.5 + 1, x - scale * 3 + scale * i * 1.5 + 0, y + scale * 1.5 + 1, GxEPD_BLACK);
                display.drawLine(x - scale * 4 + scale * i * 1.5, y + scale * 1.5 + 2, x - scale * 3 + scale * i * 1.5 + 0, y + scale * 1.5 + 2, GxEPD_BLACK);
            }
            display.drawLine(x - scale * 3.5 + scale * i * 1.4 + 0, y + scale * 2.5, x - scale * 3 + scale * i * 1.5 + 0, y + scale * 1.5, GxEPD_BLACK);
            if (scale != Small) {
                display.drawLine(x - scale * 3.5 + scale * i * 1.4 + 1, y + scale * 2.5, x - scale * 3 + scale * i * 1.5 + 1, y + scale * 1.5, GxEPD_BLACK);
                display.drawLine(x - scale * 3.5 + scale * i * 1.4 + 2, y + scale * 2.5, x - scale * 3 + scale * i * 1.5 + 2, y + scale * 1.5, GxEPD_BLACK);
            }
        }
    }
    // #########################################################################################
    void addsun(int x, int y, int scale, bool IconSize) {
        int linesize = 3;
        if (IconSize == SmallIcon) linesize = 1;
        display.fillRect(x - scale * 2, y, scale * 4, linesize, GxEPD_RED);
        display.fillRect(x, y - scale * 2, linesize, scale * 4, GxEPD_RED);
        display.drawLine(x - scale * 1.3, y - scale * 1.3, x + scale * 1.3, y + scale * 1.3, GxEPD_RED);
        display.drawLine(x - scale * 1.3, y + scale * 1.3, x + scale * 1.3, y - scale * 1.3, GxEPD_RED);
        if (IconSize == LargeIcon) {
            display.drawLine(1 + x - scale * 1.3, y - scale * 1.3, 1 + x + scale * 1.3, y + scale * 1.3, GxEPD_RED);
            display.drawLine(2 + x - scale * 1.3, y - scale * 1.3, 2 + x + scale * 1.3, y + scale * 1.3, GxEPD_RED);
            display.drawLine(3 + x - scale * 1.3, y - scale * 1.3, 3 + x + scale * 1.3, y + scale * 1.3, GxEPD_RED);
            display.drawLine(1 + x - scale * 1.3, y + scale * 1.3, 1 + x + scale * 1.3, y - scale * 1.3, GxEPD_RED);
            display.drawLine(2 + x - scale * 1.3, y + scale * 1.3, 2 + x + scale * 1.3, y - scale * 1.3, GxEPD_RED);
            display.drawLine(3 + x - scale * 1.3, y + scale * 1.3, 3 + x + scale * 1.3, y - scale * 1.3, GxEPD_RED);
        }
        display.fillCircle(x, y, scale * 1.3, GxEPD_WHITE);
        display.fillCircle(x, y, scale, GxEPD_RED);
        display.fillCircle(x, y, scale - linesize, GxEPD_WHITE);
    }
    // #########################################################################################
    void addfog(int x, int y, int scale, int linesize, bool IconSize) {
        if (IconSize == SmallIcon) {
            y -= 10;
            linesize = 1;
        }
        for (int i = 0; i < 6; i++) {
            display.fillRect(x - scale * 3, y + scale * 1.5, scale * 6, linesize, GxEPD_BLACK);
            display.fillRect(x - scale * 3, y + scale * 2.0, scale * 6, linesize, GxEPD_BLACK);
            display.fillRect(x - scale * 3, y + scale * 2.5, scale * 6, linesize, GxEPD_BLACK);
        }
    }
    // #########################################################################################
    void Sunny(int x, int y, bool IconSize, const char* IconName) {
        int scale = Small, offset = 3;
        if (IconSize == LargeIcon) {
            scale = Large;
            y = y - 8;
            offset = 18;
        } else
            y = y - 3;  // Shift up small sun icon
        if (IconName[2] == 'n') addmoon(x, y + offset, scale, IconSize);
        scale = scale * 1.6;
        addsun(x, y, scale, IconSize);
    }
    // #########################################################################################
    void MostlySunny(int x, int y, bool IconSize, const char* IconName) {
        int scale = Small, linesize = 3, offset = 3;
        if (IconSize == LargeIcon) {
            scale = Large;
            offset = 10;
        } else
            linesize = 1;

        if (IconName[2] == 'n') addmoon(x, y + offset, scale, IconSize);
        addcloud(x, y + offset, scale, linesize);
        addsun(x - scale * 1.8, y - scale * 1.8 + offset, scale + 3, IconSize);
    }
    // #########################################################################################
    void MostlyCloudy(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addsun(x - scale * 1.8, y - scale * 1.8, scale, IconSize);
        addcloud(x, y, scale, linesize);
    }
    // #########################################################################################
    void Cloudy(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
            linesize = 1;
            addcloud(x, y, scale, linesize);
        } else {
            y += 10;
            if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
            addcloud(x + 30, y - 35, 5, linesize);  // Cloud top right
            addcloud(x - 20, y - 25, 7, linesize);  // Cloud top left
            addcloud(x, y, scale, linesize);        // Main cloud
        }
    }
    // #########################################################################################
    void Rain(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y + 10, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addrain(x, y, scale, IconSize);
    }
    // #########################################################################################
    void ExpectRain(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addsun(x - scale * 1.8, y - scale * 1.8, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addrain(x, y, scale, IconSize);
    }
    // #########################################################################################
    void ChanceRain(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addsun(x - scale * 1.8, y - scale * 1.8, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addrain(x, y, scale, IconSize);
    }
    // #########################################################################################
    void Tstorms(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addtstorm(x, y, scale);
    }
    // #########################################################################################
    void Snow(int x, int y, bool IconSize, const char* IconName) {
        int scale = Large, linesize = 3;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y + 15, scale, IconSize);
        addcloud(x, y, scale, linesize);
        addsnow(x, y, scale, IconSize);
    }
    // #########################################################################################
    void Fog(int x, int y, bool IconSize, const char* IconName) {
        int linesize = 3, scale = Large;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addcloud(x, y - 5, scale, linesize);
        addfog(x, y - 5, scale, linesize, IconSize);
    }
    // #########################################################################################
    void Haze(int x, int y, bool IconSize, const char* IconName) {
        int linesize = 3, scale = Large;
        if (IconSize == SmallIcon) {
            scale = Small;
            linesize = 1;
        }
        if (IconName[2] == 'n') addmoon(x, y, scale, IconSize);
        addsun(x, y - 5, scale * 1.4, IconSize);
        addfog(x, y - 5, scale * 1.4, linesize, IconSize);
    }
    // #########################################################################################
    void CloudCover(int x, int y, int CCover) {
        addcloud(x - 9, y - 3, Small * 0.5, 2);  // Cloud top left
        addcloud(x + 3, y - 3, Small * 0.5, 2);  // Cloud top right
        addcloud(x, y, Small * 0.5, 2);          // Main cloud
                                                 // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);
        drawString(x + 15, y - 5, String(CCover) + "%", LEFT);
    }
    // #########################################################################################
    void Visibility(int x, int y, String Visi) {
        y = y - 3;  //
        float start_angle = 0.52, end_angle = 2.61;
        int r = 10;
        for (float i = start_angle; i < end_angle; i = i + 0.05) {
            display.drawPixel(x + r * cos(i), y - r / 2 + r * sin(i), GxEPD_BLACK);
            display.drawPixel(x + r * cos(i), 1 + y - r / 2 + r * sin(i), GxEPD_BLACK);
        }
        start_angle = 3.61;
        end_angle = 5.78;
        for (float i = start_angle; i < end_angle; i = i + 0.05) {
            display.drawPixel(x + r * cos(i), y + r / 2 + r * sin(i), GxEPD_BLACK);
            display.drawPixel(x + r * cos(i), 1 + y + r / 2 + r * sin(i), GxEPD_BLACK);
        }
        display.fillCircle(x, y, r / 4, GxEPD_BLACK);
        // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);
        drawString(x + 12, y - 3, Visi, LEFT);
    }
    // #########################################################################################
    void addmoon(int x, int y, int scale, bool IconSize) {
        if (IconSize == LargeIcon) {
            x = x + 12;
            y = y + 12;
            display.fillCircle(x - 50, y - 55, scale, GxEPD_BLACK);
            display.fillCircle(x - 35, y - 55, scale * 1.6, GxEPD_WHITE);
        } else {
            display.fillCircle(x - 20, y - 12, scale, GxEPD_BLACK);
            display.fillCircle(x - 15, y - 12, scale * 1.6, GxEPD_WHITE);
        }
    }
    // #########################################################################################
    void Nodata(int x, int y, bool IconSize, const char* IconName) {
        if (IconSize == LargeIcon)
            u8g2Fonts.setFont(big_gluon_font_42);
        else
            u8g2Fonts.setFont(medium_gluon_font);
        drawString(x - 3, y - 8, "?", CENTER);
        // u8g2Fonts.setFont(u8g2_font_6x13_t_cyrillic);
    }

} gluon;

// Пороги должны возрастать; заодно отсекаем отрицательные значения.
void precipSortThresholds(float* thr, int count = 5) {
    for (int i = 0; i < count; i++) {
        if (thr[i] < 0.0f) thr[i] = 0.0f;
    }
    for (int i = 1; i < count; i++) {
        float v = thr[i];
        int j = i - 1;
        while (j >= 0 && thr[j] > v) {
            thr[j + 1] = thr[j];
            j--;
        }
        thr[j + 1] = v;
    }
}

//==================== Снимок экрана и перерисовка ====================//
struct DisplaySnapshot {
    char date[64];
    uint8_t night_state;
    uint8_t weather_error;
    uint8_t weather_source;
    uint8_t hourly_charts;
    uint8_t precip_test;
    int8_t inside_temp;
    int8_t inside_hum;
    uint16_t inside_press;
    uint16_t inside_co2;
    WeatherRecordCache weather[1];
    WeatherRecordCache forecast[max_readings];
    WeatherRecordCache daily[max_dayly_readings];
};

uint32_t fnv1aHash(const uint8_t* data, size_t len) {
    uint32_t hash = 2166136261UL;
    for (size_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 16777619UL;
    }
    return hash;
}

uint32_t displaySnapshotHash() {
    static DisplaySnapshot snap;
    memset(&snap, 0, sizeof(snap));
    strlcpy(snap.date, date_str.c_str(), sizeof(snap.date));
    time_t now = (time_t)getDayNightUnix();
    if (now >= WxConditions[0].Sunrise && now < WxConditions[0].Sunset)
        snap.night_state = 0;
    else if (now >= WxConditions[0].Sunset)
        snap.night_state = 1;
    else
        snap.night_state = 2;
    snap.weather_error = status.weather_error ? 1 : 0;
    snap.weather_source = settings.show_weather_source ? WxConditions[0].WeatherSource : static_cast<uint8_t>(WEATHER_SOURCE_NONE);
    snap.hourly_charts = settings.hourly_weather_charts ? 1 : 0;
    snap.precip_test = precipTestMode;
    snap.inside_temp = status.get_temp();
    snap.inside_hum = status.get_hum();
    snap.inside_press = status.get_press();
    snap.inside_co2 = status.get_co2();
    cacheRecordTo(WxConditions[0], snap.weather[0]);
    snap.weather[0].Dt = 0;
    for (int i = 0; i < max_readings; i++) {
        cacheRecordTo(WxForecast[i], snap.forecast[i]);
        snap.forecast[i].Dt = 0;
    }
    for (int i = 0; i < max_dayly_readings; i++) {
        cacheRecordTo(Daily[i], snap.daily[i]);
        snap.daily[i].Dt = 0;
    }
    return fnv1aHash(reinterpret_cast<const uint8_t*>(&snap), sizeof(snap));
}

void displayUpdate(bool force = false) {
    updt_time();
    uint32_t hash = displaySnapshotHash();
    bool changed = !rtc_display_hash_valid || hash != rtc_display_hash;
    if (!force && settings.redraw_only_on_change && !changed) {
        DEBUG(SIMBOL_INFO, "[DISPLAY] Данные не изменились, перерисовка пропущена");
        return;
    }
    printHeap("[DISPLAY] перед отрисовкой");
    gluon.Display();
    if (precipTestMode) precipTestMode = 0;
    rtc_display_hash = hash;
    rtc_display_hash_valid = true;
    printHeap("[DISPLAY] после отрисовки");
}

void appendDebugToLCD(const __FlashStringHelper* msg, bool new_line) {
    //  gluon.appendDebug(msg, new_line);
}
void appendDebugToLCD(const char* msg, bool new_line) {
    //  gluon.appendDebug(msg, new_line);
}
void appendDebugToLCD(int value, bool new_line) {
    // char buffer[16];
    // snprintf(buffer, sizeof(buffer), "%d", value);
    // gluon.appendDebug(buffer, new_line);
}
void appendDebugToLCD(long value, bool new_line) {
    // char buffer[16];
    // snprintf(buffer, sizeof(buffer), "%ld", value);
    // gluon.appendDebug(buffer, new_line);
}
void appendDebugToLCD(float value, bool new_line) {
    // char buffer[16];
    //  snprintf(buffer, sizeof(buffer), "%f", value);
    // gluon.appendDebug(buffer, new_line);
}
void appendDebugToLCD(const String& msg, bool new_line) {
    // gluon.appendDebug(msg.c_str(), new_line);
}
void appendDebugToLCD(const su::Text& msg, bool new_line) {
    // gluon.appendDebug(msg.toString(), new_line);
}
void appendDebugToLCD(unsigned int value, bool new_line) {
    // char buffer[16];
    // snprintf(buffer, sizeof(buffer), "%u", value);
    //  gluon.appendDebug(buffer, new_line);
    //  if (new_line) gluon.appendDebug("\n", new_line);
}
void appendDebugToLCD(unsigned long value, bool new_line) {
    // char buffer[16];
    // snprintf(buffer, sizeof(buffer), "%u", value);
    //  gluon.appendDebug(buffer, new_line);
    //  if (new_line) gluon.appendDebug("\n", new_line);
}
void printOta() {
    gluon.displayOTA();
}
const char welcome_message[] PROGMEM = R"rawliteral(
    <div class="hello" >
        <span class="hello-message">
            Я погодная станиция GLUONiCA!<br>
            Для продолжения требуется первоначальная настройка.<br>
            Тут есть инструкция: 🌐 <a href="https://github.com/TonTon-Macout/GLUONiCA-WS/blob/main/help/first_start.md" target="_blank" rel="noopener noreferrer">github.com</a>
        </span>
        <br>
    </div>
    )rawliteral";
const char weatherHtmlTemplate[] PROGMEM = R"rawliteral(
  <div class="weather-container">
    <div class="header-bar">
      <div>%CITY%</div>
      <div>%DATE% • %TIME%</div>
    </div>
    <div class="top-row">
      <div class="current-main">
        <div class="weather-icon">%CURRENT_ICON%</div>
      </div>
      <div class="current-temp-big">
        <div class="temp-main">
          <div><div class="big-temp">%CURRENT_TEMP%</div></div>
        </div>
        <div class="day-night" style="margin-top: auto;">
          <strong>%DAY_TEMP%</strong><strong>%NIGHT_TEMP%</strong>
        </div>
      </div>
      <div class="info-column">
        <div class="info-box">Давление: %PRESSURE%</div>
        <div class="info-box">Ветер: %WIND%</div>
        <div class="info-box">УФ-индекс: %UV%</div>
        <div class="info-box">Восход: %SUNRISE%</div>
        <div class="info-box">Закат: %SUNSET%</div>
      </div>
    </div>
    <div class="forecast-grid">
      %FORECAST_DAYS%
    </div>
  </div>
)rawliteral";  // CO₂ 1200 ppm
const char insideHtmlTemplate[] PROGMEM = R"rawliteral( 
  <div class="inside-container">
    <div class="top-row">

        <div class="inside-temp-container">
          <div class="inside-temp-big">
            <div class="inside-home">%CINSIDE_ICON%</div>
          </div>
          <div class="inside-temp-big">
            <div class="temp-main">%INSIDE_TEMP%</div>
          </div>
          <div class="inside-temp-big">
            <div class="temp-main">%INSIDE_HUM%</div>
          </div>
        </div>
        <div class="inside-extra_container">
          <div class="extra-one">
            <div><div class="inside-extra">%INSIDE_EXTRA_ONE%</div></div>
          </div>
          <div class="extra-two">
            <div><div class="inside-extra">%INSIDE_EXTRA_TWO%</div></div>
          </div>
        </div>
    </div>
  </div>
)rawliteral";

void appendForecastDay(String& forecast, const String& day, const String& icon, const String& temp) {
    forecast += "<div class=\"forecast-day\">";
    forecast += "<div class=\"forecast-day-name\">";
    forecast += day;
    forecast += "</div>";
    forecast += "<div class=\"forecast-icon\">";
    forecast += icon;
    forecast += "</div>";
    forecast += "<div class=\"forecast-temp\">";
    forecast += temp;
    forecast += "</div>";
    forecast += "</div>";
}
const String& generateWeatherHTML() {
    static String html;
    html.reserve(2048);
    html.remove(0, html.length());
    html += FPSTR(weatherHtmlTemplate);

    html.replace("%CITY%", settings.city_om);
    html.replace("%DATE%", date_str);

    html.replace("%TIME%", time_str);

    html.replace("%CURRENT_ICON%", IconToEmoji(WxConditions[0].Icon));

    // w_text.reserve(50);
    int8_t outside_temp = round(WxConditions[0].Temperature);
    static String w_text;
    w_text.reserve(64);
    w_text.remove(0, w_text.length());
    if (outside_temp > 0) w_text += "+";
    w_text += (int)outside_temp;
    w_text += "°";
    // DEBUG(SIMBOL_CUSTOM, "CURRENT_TEMP w_text: ", w_text);
    html.replace("%CURRENT_TEMP%", w_text);

    outside_temp = round(Daily[0].High);
    w_text.remove(0, w_text.length());
    if (outside_temp > 0) w_text += "+";
    w_text += (int)outside_temp;
    w_text += "°";
    // DEBUG(SIMBOL_CUSTOM, "DAY_TEMP w_text: ", w_text);
    html.replace("%DAY_TEMP%", w_text);

    outside_temp = round(Daily[0].Low);
    w_text.remove(0, w_text.length());
    if (outside_temp > 0) w_text += "+";
    w_text += (int)outside_temp;
    w_text += "°";
    // DEBUG(SIMBOL_CUSTOM, "NIGHT_TEMP w_text: ", w_text);
    html.replace("%NIGHT_TEMP%", w_text);

    w_text.remove(0, w_text.length());
    w_text += (int)round(WxConditions[0].Windspeed);
    w_text += " м/с, ";
    w_text += gluon.windDegToDirection(WxConditions[0].Winddir);
    // DEBUG(SIMBOL_CUSTOM, "WIND w_text: ", w_text);
    html.replace("%WIND%", w_text);

    w_text.remove(0, w_text.length());
    if (status.get_press() > 0) {
        w_text += status.get_press();
        w_text += "мм.рт.ст.";
    } else {
        w_text += "н/д";
    }
    // DEBUG(SIMBOL_CUSTOM, "PRESSURE w_text: ", w_text);
    html.replace("%PRESSURE%", w_text);

    w_text.remove(0, w_text.length());
    w_text += (int)round(WxConditions[0].UVI);
    // DEBUG(SIMBOL_CUSTOM, "UVI w_text: ", w_text);
    html.replace("%UV%", w_text);

    char sunrise[6];
    char sunset[6];
    ConvertUnixTime(WxConditions[0].Sunrise, sunrise, sizeof(sunrise));
    ConvertUnixTime(WxConditions[0].Sunset, sunset, sizeof(sunset));
    html.replace("%SUNRISE%", sunrise);
    html.replace("%SUNSET%", sunset);

    static String forecast;
    forecast.reserve(1024);
    forecast.remove(0, forecast.length());

    uint8_t day_for_print = weekDay;

    for (int r = 0; r < 7; r++) {
        if (r > 0 && ++day_for_print > 7) {
            day_for_print = 1;
        }

        const String& dayName = weekday_D_shorty[day_for_print];
        outside_temp = round(Daily[r].High);
        static String temp;
        temp.reserve(16);
        temp.remove(0, temp.length());
        if (outside_temp > 0) temp += "+";
        temp += (int)outside_temp;
        temp += "°";

        static String icon;
        icon.reserve(8);
        icon.remove(0, icon.length());
        icon += IconToEmoji(Daily[r].Icon);

        appendForecastDay(forecast, dayName, icon, temp);
    }

    html.replace("%FORECAST_DAYS%", forecast);

    return html;
}

String generateInsideHTML() {
    String html = FPSTR(insideHtmlTemplate);

    html.replace("%CINSIDE_ICON%", "🏡");

    int8_t inside_t = status.get_temp();
    String w_text = inside_t > 0 ? "+" : "";
    w_text += inside_t;
    w_text += "°";
    html.replace("%INSIDE_TEMP%", w_text);

    inside_t = status.get_hum();
    w_text = inside_t;
    w_text += "%";
    html.replace("%INSIDE_HUM%", w_text);

    int16_t extra_d_1 = status.get_co2();
    w_text = "co₂ ";
    w_text += extra_d_1;
    w_text += " ppm";
    html.replace("%INSIDE_EXTRA_ONE%", w_text);

    html.replace("%INSIDE_EXTRA_TWO%", "&nbsp");

    return html;
}
void reset_settings() {
    LittleFS.remove("/settings.dat");
    delay(500);
    ESP.restart();
}
class BUILD_UI {
   public:
    bool fine_tuning = true;  // показать скрыть тонкие настройки
    bool flag_reload_ui = false;
    void alert(const char* text) {
        alertStr = text ? text : "";
        show_alert = true;
    }
    void alert(const String& text) {
        alertStr = text;
        show_alert = true;
    }
    void notif(const char* text) {
        notifStr = text ? text : "";
        show_notif = true;
    }
    void notif(const String& text) {
        notifStr = text;
        show_notif = true;
    }
    void confReset() {
    }

    void reload(sets::Builder& b) {
        if (b.Button("Обновить интерфейс")) {
            static unsigned long lastCallTime = 0;
            if (millis() - lastCallTime < 2000) {
                alert("Слишком часто");
                return;
            } else {
                notif("OK");
                printHeap("Куча");
                b.reload();
            }
            lastCallTime = millis();
            // lcd_print = true;
            b.reload();
        }
    }

    void printDebugInfo() {
        static uint8_t count_ = 0;
        count_++;

        DEBUG(SIMBOL_ERR, "------------- STATUS " + (String)count_ + " ------------");

        if (settings.debug_lvl > Debug::DBG_LVL_INFO) {
            DEBUG(SIMBOL_ERR, "необходим уровень дебага - INFO");
            return;
        }

        DEBUG(SIMBOL_WAR, "--- процессор ---");
        // процессор
        DEBUG(SIMBOL_INFO, "Частота процессора: ", ESP.getCpuFreqMHz(), " МГц");
        DEBUG(SIMBOL_INFO, "Количество ядер: ", ESP.getChipCores());
        DEBUG(SIMBOL_INFO, "Модель чипа: ", ESP.getChipModel());
        DEBUG(SIMBOL_INFO, "Ревизия чипа: ", ESP.getChipRevision());
        DEBUG(SIMBOL_INFO, "Версия SDK: ", ESP.getSdkVersion());
        float temp = temperatureRead();
        DEBUG(SIMBOL_INFO, "Температура: ", temp, " °C");
        uint8_t raw = temprature_sens_read();
        float temp2 = (raw - 32) / 1.8;  // конвертация из °F в °C
        DEBUG(SIMBOL_INFO, "Температура 2: ", temp2, " °C");
        DEBUG(SIMBOL_INFO, "          raw: ", raw);

        // память
        DEBUG(SIMBOL_WAR, "--- оперативная память ---");
        DEBUG(SIMBOL_INFO, "Свободная куча: ", ESP.getFreeHeap(), " байт");
        DEBUG(SIMBOL_INFO, "Общий размер кучи: ", ESP.getHeapSize(), " байт");
        DEBUG(SIMBOL_INFO, "Минимальная свободная куча: ", ESP.getMinFreeHeap(), " байт");
        //  DEBUG(SIMBOL_INFO, "Максимальный блок кучи (Max Alloc Heap): ", ESP.getMaxAllocHeap(), " байт");
        DEBUG(SIMBOL_WAR, "--- флеш память ---");
        DEBUG(SIMBOL_INFO, "Общий размер флэш-памяти : ", ESP.getFlashChipSize(), " байт");
        DEBUG(SIMBOL_INFO, "Размер скетча : ", ESP.getSketchSize(), " байт");
        DEBUG(SIMBOL_INFO, "Свободное место для скетча: ", ESP.getFreeSketchSpace(), " байт");
        DEBUG(SIMBOL_INFO, "Частота флэш-памяти (Flash Chip Speed): ", ESP.getFlashChipSpeed(), " Гц");
        DEBUG(SIMBOL_INFO, "Режим флэш-памяти (Flash Chip Mode): ", ESP.getFlashChipMode() == FM_QIO ? "QIO" : ESP.getFlashChipMode() == FM_QOUT ? "QOUT"
                                                                                                           : ESP.getFlashChipMode() == FM_DIO    ? "DIO"
                                                                                                           : ESP.getFlashChipMode() == FM_DOUT   ? "DOUT"
                                                                                                                                                 : "UNKNOWN");
        DEBUG(SIMBOL_WAR, "--- внешняя память ---");
// Вывод информации о PSRAM (если поддерживается)
#ifdef CONFIG_SPIRAM_SUPPORT
        DEBUG(SIMBOL_INFO, "Общий размер PSRAM (PSRAM Size): ", ESP.getPsramSize(), " байт");
        DEBUG(SIMBOL_INFO, "Свободный PSRAM (Free PSRAM): ", ESP.getFreePsram(), " байт");
#else
        DEBUG(SIMBOL_INFO, "PSRAM: ", "Не поддерживается на этом модуле");
#endif

        // Вывод информации о LittleFS
        DEBUG(SIMBOL_WAR, "--- файловая система LittleFS ---");

        // if (LittleFS.begin()) {
        DEBUG(SIMBOL_INFO, "Общий размер: ", LittleFS.totalBytes(), " байт");
        DEBUG(SIMBOL_INFO, "Использовано: ", LittleFS.usedBytes(), " байт");
        DEBUG(SIMBOL_INFO, "Свободно: ", LittleFS.totalBytes() - LittleFS.usedBytes(), " байт");
        DEBUG(SIMBOL_INFO, F("[LittleFS] Список файлов:"));
        listFiles("/");
        //} else {
        //    DEBUG(SIMBOL_INFO, "LittleFS: ", "Не удалось инициализировать");
        //}
        DEBUG(SIMBOL_WAR, "--- Время ---");
        DEBUG(SIMBOL_CUSTOM, "NTP Date: " + NTP.dateToString());
        DEBUG(SIMBOL_CUSTOM, "NTP Time: " + NTP.timeToString());
        DEBUG(SIMBOL_CUSTOM, "RTC Date: " + rtc.dateToString());
        DEBUG(SIMBOL_CUSTOM, "RTC Time: " + rtc.timeToString());
        DEBUG(SIMBOL_CUSTOM, "Время системы:" + String(hour) + ":" + String(minute) + ":" + String(second));

        DEBUG(SIMBOL_INFO, "RTC Temp: ", rtc.getTempInt(), "°C");

        // Датчики
        DEBUG(SIMBOL_WAR, "--- Датчики ---");
        if (settings.sht_snsr && status.available_sht) {
            sht.readSample();
            DEBUG(SIMBOL_INFO, "SHT Temp: ", sht.getTemperature(), "°C");
            DEBUG(SIMBOL_INFO, "SHT Hum: ", sht.getHumidity(), "%");
        }
        if (settings.aht_snsr && status.available_aht) {
            DEBUG(SIMBOL_INFO, "AHT Temp: ", aht.readTemperature(), "°C");
            DEBUG(SIMBOL_INFO, "AHT Hum: ", aht.readHumidity(), "%");
        }
        if (settings.bmep_snsr && status.available_bmep) {
            DEBUG(SIMBOL_INFO, "BME/BMP Temp: ", bme.readTemperature(), "°C");
            DEBUG(SIMBOL_INFO, "BME/BMP Hum: ", bme.readHumidity(), "%");
            DEBUG(SIMBOL_INFO, "BME Press: ", round(bme.readPressure() * 0.00750061683f), "мм рт.ст.");
        }
        if (settings.scd40_snsr && status.available_scd40) {
            co2.readMeasurement();
            DEBUG(SIMBOL_INFO, "SCD40 Temp: ", round(co2.getTemperature()), "°C");
            DEBUG(SIMBOL_INFO, "SCD40 Hum: ", round(co2.getHumidity()), "%");
            DEBUG(SIMBOL_INFO, "SCD40 CO2: ", co2.getCO2(), "ppm");
        }
        // if (settings.ina_snsr && status.available_ina) {  //
        //     DEBUG(SIMBOL_INFO, "INA Current: ", int(round(ina.getCurrent() * 1000)), "mA");
        //     DEBUG(SIMBOL_INFO, "INA Voltage: ", ina.getVoltage(), "v");
        // }

        if (settings.weather) {
            // status.getWeather();
            DEBUG(SIMBOL_WAR, "--- Погода ---");

            if (settings.weather == 1) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: openweathermap.org");
                // DEBUG(SIMBOL_INFO, "Город: ", settings.city_owm);

            } else if (settings.weather == 2) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: open-meteo.com");
                DEBUG(SIMBOL_INFO, "Город: ", settings.city_om);
                DEBUG(SIMBOL_INFO, "Широта: ", settings.latitude);
                DEBUG(SIMBOL_INFO, "Долгота: ", settings.longitude);
            } else if (settings.weather == 3) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: met.no");
                DEBUG(SIMBOL_INFO, "Город: ", settings.city_om);
                DEBUG(SIMBOL_INFO, "Широта: ", settings.latitude);
                DEBUG(SIMBOL_INFO, "Долгота: ", settings.longitude);
            } else if (settings.weather == 4) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: 7timer.info");
                DEBUG(SIMBOL_INFO, "Город: ", settings.city_om);
                DEBUG(SIMBOL_INFO, "Широта: ", settings.latitude);
                DEBUG(SIMBOL_INFO, "Долгота: ", settings.longitude);
            } else if (settings.weather == 5) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: weatherapi.com");
                DEBUG(SIMBOL_INFO, "Город: ", settings.city_om);
                DEBUG(SIMBOL_INFO, "Широта: ", settings.latitude);
                DEBUG(SIMBOL_INFO, "Долгота: ", settings.longitude);
            } else if (settings.weather == 6) {
                DEBUG(SIMBOL_INFO, "Поставщик погоды: visualcrossing.com");
                DEBUG(SIMBOL_INFO, "Город: ", settings.city_om);
                DEBUG(SIMBOL_INFO, "Широта: ", settings.latitude);
                DEBUG(SIMBOL_INFO, "Долгота: ", settings.longitude);
            } else
                DEBUG(SIMBOL_ERR, "Неизвестный поставщик погоды!");

            DEBUG(SIMBOL_NONE, "Temp: ", WxConditions[0].Temperature, "°C");  // status.get_outside_temp()
            DEBUG(SIMBOL_NONE, "Hum: ", WxConditions[0].Humidity, "%");       //
            if (WxConditions[0].Pressure > 0.0f)
                DEBUG(SIMBOL_NONE, "Press: ", String(WxConditions[0].Pressure * 0.75006), "мм рт.ст.");  //
            else
                DEBUG(SIMBOL_NONE, "Press: н/д (источник погоды не отдаёт давление)");
            DEBUG(SIMBOL_NONE, "Wind: ", WxConditions[0].Windspeed, "м/с");       //
            DEBUG(SIMBOL_NONE, "Облачность: ", WxConditions[0].Cloudcover, "%");  //
            // DEBUG(SIMBOL_NONE, "Погода: ", WxConditions[0]);//status.get_outside_weather()
        }

        if (settings.mqtt) {
            DEBUG(SIMBOL_WAR, "--- MQTT ---");
            DEBUG(SIMBOL_INFO, "MQTT Сonnected: ", ha.isConnected() ? "Ok" : "No");
            DEBUG(SIMBOL_INFO, "MQTT Temp: ", status.mqtt_temperature, "°C");
            DEBUG(SIMBOL_INFO, "MQTT Hum: ", status.mqtt_humidity, "%");
            DEBUG(SIMBOL_INFO, "MQTT Press: ", status.mqtt_pressure, "мм рт.ст.");
            DEBUG(SIMBOL_INFO, "MQTT CO2: ", status.mqtt_co2, "ppm");
            DEBUG(SIMBOL_INFO, "MQTT PM1: ", status.mqtt_pm1, "ppm");
            DEBUG(SIMBOL_INFO, "MQTT PM2.5: ", status.mqtt_pm25, "ppm");
            DEBUG(SIMBOL_INFO, "MQTT PM10: ", status.mqtt_pm10, "ppm");
        }

        DEBUG(SIMBOL_ERR, "^^^^^^^^^^^^^^^^^^^^^^^^^^");

        sett.reload();
    }

    bool show_notif = false;         // показать уведомление
    String notifStr = "";            // текст уведомления
    bool show_alert = false;         // показать уведомление с ошибкой
    String alertStr = "";            // текст уведомления с ошибкой
    bool show_cnfrm_reset = false;   // сброс
    bool show_cnfrm_delete = false;  // удалить
    String cnfrmStr = "";            // текст в окне подтверждения

    bool show_display_button = false;
    uint8_t precip_test_redraw = 0;  // 1 — показать возврат после теста часовых порогов, 2 — суточных

   private:
} ui;
void build(sets::Builder& b) {
    if (settings.welcome_message) {
        sets::Group g(b, "🖖 ПРИВЕТ!");  //<span class="hello-h">Привет!</span><br>

        b.HTML("", welcome_message);
        //

        if (b.Button("больше не показывать", sets::Colors::Orange)) {
            settings.welcome_message = false;
            b.reload();
        }
    }

    b.HTML("", generateWeatherHTML());

    b.HTML("", generateInsideHTML());  //

    auto wifi_group = [&]() {
        static int16_t scanSelectedNetwork = -1;
        static bool scanUseReserve = false;
        static char scanPassword[20] = {0};
        {
            {
                sets::Group g(b, "WIFI");
                if (wifi.connectionAttempts >= wifi.MAX_ATTEMPTS) {
                    b.Label("Осталось попыток подключения", "0", sets::Colors::Red);
                    b.Label("Для сброса нажмите кнопку \"подключиться\"");
                }
                if (b.Input("имя", AnyPtr(settings.ssid, 25))) {
                    status.save_mem(true);
                    b.reload();
                }
                if (b.PassTip("пароль", "минимум 8 латинских символа", AnyPtr(settings.password, 20))) {
                    if (strcmp(settings.pass_ap, "appassword") == 0) {
                        if (settings.ap == wifi.AP_NO_PASS) {
                            if (strlen(settings.pass_ap) >= 8) {
                                strncpy(settings.pass_ap, settings.password, sizeof(settings.pass_ap) - 1);
                                settings.pass_ap[sizeof(settings.pass_ap) - 1] = '\0';

                                settings.ap = wifi.AP_PASS;
                            }
                        }
                    }
                    status.save_mem(true);
                    b.reload();
                }

                if (wifi.getError() != -2) b.Label("WiFi", wifi.getErrorStr(), wifi.getError() == 0 ? sets::Colors::Green : sets::Colors::Red);
                if (!settings.switchWifi && b.Button("подключиться")) {
                    wifi.connectionAttempts = 0;
                    // wifi.begin();
                    wifi.retryNow();
                }
            }

            {
                sets::Group g(b, "WIFI Резервный");
                if (b.Switch("сначала искать резервный", &settings.switchWifi)) b.reload();
                if (b.Input("имя", AnyPtr(settings.ssid_reserv, 25))) {
                    status.save_mem(true);
                    b.reload();
                }
                if (b.PassTip("пароль", "минимум 8 латинских символа", AnyPtr(settings.password_reserv, 20))) {
                    status.save_mem(true);
                    b.reload();
                }
                if (wifi.getReservError() != -2) b.Label("WiFi", wifi.getReservErrorStr(), wifi.getReservError() == 0 ? sets::Colors::Green : sets::Colors::Red);
                if (settings.switchWifi && b.Button("подключиться")) {
                    wifi.connectionAttempts = 0;
                    wifi.retryNow();
                    // wifi.begin();
                }
            }

            {
                sets::Group g(b, "Точка доступа");

                if (b.SelectTip("Запуск", "Когда будет запущена точка доступа", "НИКОДА;При отсутсвии сетей, без пароля;При отсутсвии сетей, с паролем;Всегда, без пароля;Всегда, с паролем;", &settings.ap)) {
                    b.reload();
                }
                if (settings.ap == wifi.ALWAYS_AP_NO_PASS || settings.ap == wifi.ALWAYS_AP_PASS) {
                    b.Label(" ", "Внимание!!!", sets::Colors::Orange);
                    b.Paragraph("", "wifi всегда будет работать в режиме точки доступа!");
                }

                if (settings.ap == wifi.ALWAYS_AP_NO_PASS || settings.ap == wifi.AP_NO_PASS) {
                    b.Label(" ", "Внимание!!!", sets::Colors::Red);
                    b.Paragraph("", "Кто угодно может подключиться к точке доступа и получить доступ к паролю wifi!");
                }

                if (b.InputTip("сетевое имя", "WiFi SSID, Имя точки доступа, Имя MQTT", AnyPtr(settings.ssid_ap, 25))) {
                    status.save_mem(true);
                    b.reload();
                }
                if (strlen(settings.pass_ap) < 8) b.Label(" ", "Пароль короче 8 символов!!!", sets::Colors::Red);
                if (b.PassTip("пароль", "Пароль минимум 8 латинских символов или цифр", AnyPtr(settings.pass_ap, 20))) {
                    status.save_mem(true);
                    b.reload();
                }
            }

            {
                sets::Group searchGroup(b, "Поиск сетей");
                if (b.Button("Сканировать")) {
                    int16_t found = wifi.scanAllNetworks();
                    ui.flag_reload_ui = true;
                    scanSelectedNetwork = -1;
                    scanPassword[0] = '\0';
                    if (found < 0)
                        ui.alert("Ошибка сканирования: " + wifi.getScanErrorText(found));
                    else if (found == 0)
                        ui.alert("Сети не найдены");
                    else
                        ui.notif("Найдено сетей: " + String(found));
                }

                if (wifi.scannedNetworkCount == 0) {
                    b.Paragraph(" ", "Нажмите «Сканировать», чтобы найти доступные сети");
                } else {
                    if (scanSelectedNetwork >= (int16_t)wifi.scannedNetworkCount) scanSelectedNetwork = -1;

                    String options;
                    options.reserve((size_t)wifi.scannedNetworkCount * 48);
                    for (uint8_t i = 0; i < wifi.scannedNetworkCount; i++) {
                        options += wifi.scannedNetworks[i].option;
                        options += ';';
                    }

                    if (b.SelectTextTip("Найденные сети", "Выберите сеть для подключения (сортировка по уровню сигнала)", options)) {
                        String chosen = b.build.value.toString();
                        int16_t found = -1;
                        for (uint8_t i = 0; i < wifi.scannedNetworkCount; i++) {
                            if (chosen == wifi.scannedNetworks[i].option) {
                                found = (int16_t)i;
                                break;
                            }
                        }
                        if (found >= 0 && found != scanSelectedNetwork) {
                            scanSelectedNetwork = found;
                            scanPassword[0] = '\0';
                        }
                        b.reload();
                    }

                    if (scanSelectedNetwork >= 0) {
                        const WiFiConnector::ScannedNetwork& net = wifi.scannedNetworks[scanSelectedNetwork];
                        b.Label("Выбрана сеть", net.ssid, sets::Colors::Green);
                        if (b.SwitchTip("Резервный", "Записать SSID и пароль в резервные настройки WiFi", &scanUseReserve)) b.reload();
                        b.PassTip("пароль", "минимум 8 латинских символа", AnyPtr(scanPassword, sizeof(scanPassword)));
                        if (b.Button("Подключиться", sets::Colors::Green)) {
                            const bool isOpen = (net.auth == WIFI_AUTH_OPEN);
                            if (!isOpen && strlen(scanPassword) < 8) {
                                ui.alert("Пароль должен быть не короче 8 символов");
                            } else {
                                char* ssidDst = scanUseReserve ? settings.ssid_reserv : settings.ssid;
                                char* passDst = scanUseReserve ? settings.password_reserv : settings.password;
                                const size_t ssidSize = scanUseReserve ? sizeof(settings.ssid_reserv) : sizeof(settings.ssid);
                                const size_t passSize = scanUseReserve ? sizeof(settings.password_reserv) : sizeof(settings.password);
                                strncpy(ssidDst, net.ssid.c_str(), ssidSize - 1);
                                ssidDst[ssidSize - 1] = '\0';
                                strncpy(passDst, scanPassword, passSize - 1);
                                passDst[passSize - 1] = '\0';
                                status.save_mem(true);
                                wifi.connectionAttempts = 0;
                                wifi.retryNow();
                                ui.notif(scanUseReserve ? "Резервная сеть сохранена, подключаемся" : "Сеть сохранена, подключаемся");
                            }
                            b.reload();
                        }
                    }
                }
            
            ui.reload(b);
            }
        }
    };

    //  WIFI
    if (wifi.isInAPMode()) {
        wifi_group();
    }

    {
        sets::Group g(b, "⚙️ НАСТРОЙКИ");
        // if (b.SwitchTip("ТОНКИЕ НАСТРОЙКИ", "Покажет дополнительные настройки", &ui.fine_tuning)) b.reload();
        

        b.SwitchTip("Экран загрузки", "Показывать экран загрузки", &settings.show_logo_screen);
        if (settings.show_logo_screen) b.SwitchTip("Выводить IP", "Показывать выданный IP на экране загрузки", &settings.show_ip_in_logo_screen);
        if (b.SwitchTip("Отображать источник погоды", "Показывать название выбранного источника погоды в строке заголовка экрана после города", &settings.show_weather_source)) {
        }
        if (b.Switch("Секунды в часах", &settings.seconds_on_clock))
            ;
        String txt_weather_label = settings.sleep ? "Интервал сна и получения погоды, минут" : "Интервал получения погоды, минут";
        b.NumberTip(txt_weather_label, "и обновления экрана", &settings.sleep_duration);
        b.NumberTip("Интервал опроса датчиков, минут", "и обновления экрана", &settings.sensor_duration);
        b.SwitchTip("Обновлять при изменении", "Перерисовывать экран только если изменились отображаемые данные", &settings.redraw_only_on_change);
        if (b.SwitchTip("Почасовые графики", "Вкл. — графики температуры и осадков на ближайшие 24 часа. Выкл. — недельный прогноз.", &settings.hourly_weather_charts)) {
            status.save_mem(true);
            displayUpdate(true);
            b.reload();
        }

        ui.reload(b);
    }
    ///////////////////////////////////////////////////////
    // ====================================================
    // расписание
    {
        sets::Group g(b, "🌙 НОЧНОЙ РЕЖИМ");  //
        String txt_sleep_label = settings.sleep ? "Увеличеный интервал сна" : "Увеличеный интервал обновления экрана и получения погоды";
        if (b.SwitchTip("Включить", txt_sleep_label, &settings.quiet_mode)) {
            b.reload();
        }
        if (settings.quiet_mode) {
            {
                sets::Row g(b);

                if (b.Time("Начало", &settings.start_mute)) {
                }
                if (b.Time("Конец", &settings.end_mute)) {
                }
            }
            String txt_sleep_label_dur = settings.sleep ? "Интервал сна и получения погоды, минут" : "Интервал получения погоды, минут";
            b.NumberTip(txt_sleep_label_dur, "Интервал получения погоды и обновления экрана в ночном режиме", &settings.sleep_duration_quiet_mode);
            b.NumberTip("Интервал опроса датчиков, минут", "Интервал опроса датчиков и обновления экрана в ночном режиме", &settings.sensor_duration_quiet_mode);
        }
    }
    ///////////////////////////////////////////////////////
    // ====================================================

    ///////////////////////////////////////////////////////
    // ====================================================
    // погода
    {
        sets::Menu g(b, "⛅ ПОГОДА", "sett");
        {
            sets::Group g1(b, "Источник погоды");
        // if (b.Switch(F("openweathermap.org"), &settings.weather)) {
        //
        //     // status.refresh_date = true;
        //     b.reload();
        // }

        if (b.Select("Источник", "НЕТ;openweathermap.org;open-meteo.com;met.no;7timer.info;weatherapi.com;visual-crossing", &settings.weather)) {
            printHeap("[WEATHER] источник переключён");
            status.owm_weather_error = 0;
            status.om_weather_error = 0;
            status.om_weather_error_str = "";
            status.clearWeatherError();
            b.reload();
        }

        auto showWeatherError = [&](bool always_show = false) {
            if (settings.weather == WEATHER_SOURCE_NONE) return;

            bool has_error = status.weather_error;
            if (settings.weather == WEATHER_SOURCE_WEATHERAPI || settings.weather == WEATHER_SOURCE_VISUAL_CROSSING) {
                has_error = has_error || status.om_weather_error != 0;
            }
            if (!always_show && !has_error) return;

            String msg;
            if (settings.weather == WEATHER_SOURCE_OPENWEATHERMAP) {
                msg = "Источник openweathermap.org пока в разработке и не поддерживается. Выберите другой источник погоды.";
            } else {
                msg = "Не удалось получить погоду.\n";
                int16_t err_code = 0;
                String detail;
                if (status.weather_error_source < WEATHER_SOURCE_COUNT &&
                    status.weather_error_source == settings.weather) {
                    err_code = status.weather_error_code;
                    detail = status.weather_error_str;
                }
                if (settings.weather == WEATHER_SOURCE_WEATHERAPI || settings.weather == WEATHER_SOURCE_VISUAL_CROSSING) {
                    if (err_code == 0) err_code = status.om_weather_error;
                    if (!detail.length()) detail = status.om_weather_error_str;
                }
                if (err_code == 0) {
                    err_code = (WiFi.status() != WL_CONNECTED) ? WEATHER_ERR_WIFI : WEATHER_ERR_UNKNOWN;
                }

                if (err_code == WEATHER_ERR_WIFI) {
                    msg += " Устройство не подключено к Wi-Fi. Проверьте настройки сети и повторите попытку.";
                } else if (err_code == WEATHER_ERR_HTTP_BEGIN) {
                    msg += " Не удалось подготовить подключение к серверу погоды. Проверьте адрес источника и подключение к интернету.";
                } else if (err_code == WEATHER_ERR_NO_MEMORY || err_code == WEATHER_ERR_JSON_NO_MEMORY ||
                           err_code == HTTPC_ERROR_TOO_LESS_RAM) {
                    msg += " Недостаточно оперативной памяти для получения или обработки ответа сервера. Перезагрузите устройство и повторите попытку.";
                } else if (err_code == WEATHER_ERR_PAYLOAD_TOO_LARGE) {
                    msg += " Ответ сервера слишком большой (больше 48 КБ) и не может быть обработан.";
                } else if (err_code == WEATHER_ERR_PAYLOAD_READ) {
                    msg += " Не удалось полностью прочитать ответ сервера — соединение было прервано.";
                } else if (err_code == WEATHER_ERR_JSON_PARSE) {
                    msg += " Сервер вернул ответ в неверном формате (ошибка разбора JSON).";
                } else if (err_code == WEATHER_ERR_BAD_DATA) {
                    msg += " Сервер вернул неполные или некорректные данные погоды.";
                } else if (err_code == WEATHER_ERR_UNSUPPORTED) {
                    msg += " Выбранный источник погоды не поддерживается.";
                } else if (err_code == WEATHER_ERR_UNKNOWN) {
                    msg += " Произошла неизвестная ошибка при получении данных.";
                } else if (err_code < 0) {
                    if (err_code == HTTPC_ERROR_CONNECTION_REFUSED) {
                        msg += " Сервер погоды отклонил подключение.";
                    } else if (err_code == HTTPC_ERROR_SEND_HEADER_FAILED || err_code == HTTPC_ERROR_SEND_PAYLOAD_FAILED) {
                        msg += " Не удалось отправить запрос серверу погоды.";
                    } else if (err_code == HTTPC_ERROR_NOT_CONNECTED || err_code == HTTPC_ERROR_NO_HTTP_SERVER) {
                        msg += " Не удалось подключиться к серверу погоды. Проверьте подключение к интернету и адрес источника.";
                    } else if (err_code == HTTPC_ERROR_CONNECTION_LOST) {
                        msg += " Соединение с сервером погоды было потеряно.";
                    } else if (err_code == HTTPC_ERROR_NO_STREAM) {
                        msg += " Сервер не передал данные (нет потока ответа).";
                    } else if (err_code == HTTPC_ERROR_ENCODING) {
                        msg += " Сервер использует неподдерживаемый формат сжатия ответа.";
                    } else if (err_code == HTTPC_ERROR_STREAM_WRITE) {
                        msg += " Не удалось сохранить полученный ответ (ошибка записи данных).";
                    } else if (err_code == HTTPC_ERROR_READ_TIMEOUT) {
                        msg += " Превышено время ожидания ответа от сервера (таймаут). Проверьте подключение к интернету и повторите попытку.";
                    } else {
                        msg += " Ошибка связи с сервером погоды (код " + String(err_code) + ").";
                    }
                } else if (err_code == 400) {
                    msg += " Сервер отклонил запрос (код 400). Проверьте координаты (широту и долготу) и настройки источника.";
                } else if (err_code == 401) {
                    msg += " Ошибка авторизации: API-ключ не указан или неверен.";
                } else if (err_code == 403) {
                    msg += " Доступ запрещён (код 403). Проверьте API-ключ и тариф.";
                } else if (err_code == 404) {
                    msg += " Сервис не нашёл данные для указанных координат (код 404). Проверьте широту и долготу.";
                } else if (err_code == 408) {
                    msg += " Превышено время ожидания запроса (код 408). Повторите попытку позже.";
                } else if (err_code == 429) {
                    msg += " Превышен лимит запросов к сервису (код 429). Попробуйте позже.";
                } else if (err_code >= 500 && err_code <= 599) {
                    msg += " Сервис погоды временно недоступен (код " + String(err_code) + "). Попробуйте позже.";
                } else if (settings.weather == WEATHER_SOURCE_WEATHERAPI && err_code >= 1000) {
                    if (err_code == 1006) {
                        msg += " WeatherAPI не нашёл данные для указанных координат. Проверьте широту и долготу.";
                    } else if (err_code == 2006) {
                        msg += " WeatherAPI: неверный API-ключ. Проверьте ключ в настройках.";
                    } else if (err_code == 2007) {
                        msg += " WeatherAPI: превышен месячный лимит запросов по тарифу.";
                    } else if (err_code == 2008) {
                        msg += " WeatherAPI: API-ключ отключён.";
                    } else if (err_code == 2009) {
                        msg += " WeatherAPI: доступ к запросу запрещён.";
                    } else {
                        msg += " Сервис WeatherAPI сообщил об ошибке (код " + String(err_code) + ").";
                    }
                } else {
                    msg += " Сервер вернул ошибку (код " + String(err_code) + ").";
                }

                detail.trim();
                if (detail.length() &&
                    detail != String("HTTP ") + String(err_code) &&
                    !detail.startsWith("WeatherAPI HTTP") &&
                    !(err_code == WEATHER_ERR_HTTP_BEGIN && detail.indexOf("HTTP begin") >= 0)) {
                    msg += "\nПодробности: ";
                    msg += detail;
                    if (!detail.endsWith(".")) msg += ".";
                }
            }
            b.Paragraph("Ошибка получения погоды", msg);
        };

        if (settings.weather) {
            if (settings.weather == WEATHER_SOURCE_OPENWEATHERMAP) {
                // b.Link("Сайт", "", "https://openweathermap.org/");
                b.HTML("", R"(<a href="https://openweathermap.org/">openweathermap.org</a>)");
                showWeatherError(true);
                // if (b.Input("Город", AnyPtr(settings.city_owm, 31))) {
                //     replaceSpaces(settings.city_owm, SPACE_START_END);
                //     b.reload();
                // }
                if (b.Input("ключ API", AnyPtr(settings.owm_api_key, 36))) {
                    replaceSpaces(settings.owm_api_key, SPACE_TO_NONE);

                    b.reload();
                }
            } else if (settings.weather == WEATHER_SOURCE_OPEN_METEO) {
                // b.Link("Сайт", "", "https://open-meteo.com/");
                b.HTML("", R"(<a href="https://open-meteo.com/">open-meteo.com</a>)");
                showWeatherError();
                b.HTML("", R"(
                            <b>Open-Meteo</b> — API-ключ не требуется<br>
                            • <b>Лимит:</b> менее 10 000 запросов/сутки.<br>
                            • <b>Прогноз:</b> 7 дней; почасовой — 24 часа.<br>
                            • <b>Комментарий:</b> Основной источник, наиболее стабильный и полный. 
                            )");

            } else if (settings.weather == WEATHER_SOURCE_MET_NO) {
                // b.Link("Сайт", "", "https://open-meteo.com/");
                b.HTML("", R"(<a href="https://met.no/">met.no</a>)");
                showWeatherError();
                b.HTML("", R"(
                            <b>MET Norway</b> — API-ключ не требуется<br>
                            • <b>Лимит:</b> не более 20 запросов/сек, но часто бесмысленно нормальное значение - раз в 30 минут/раз в 1 час. <br>
                            • <b>Прогноз:</b> 7 дней, почасовой — 24 часа.<br>
                            • <b>Нет данных:</b> УФ-индекс, видимость, восход и закат.<br>
                            • <b>Обновление прогноза:</b> примерно раз в час.<br>
                            • <b>Комментарий:</b> Хороший вариант. 
                            )");

            } else if (settings.weather == WEATHER_SOURCE_7TIMER) {
                b.HTML("", R"(<a href="https://www.7timer.info/">7timer.info</a>)");
                showWeatherError();
                b.HTML("", R"(
                            <b>7Timer! CIVIL</b> — API-ключ не требуется<br>
                            • <b>Лимит:</b> публичный API, фиксированная квота запросов не опубликована.<br>
                            • <b>Прогноз:</b> 7 дней; почасовой — с шагом 3 часа.<br>
                            • <b>Нет данных:</b> давление, УФ-индекс, видимость, ощущаемая температура и вероятность осадков, восхода и заката.<br>
                            • <b>Обновление:</b> 4 раза в сутки (по документации сервиса).<br>
                            • <b>Комментарий:</b> Как вариант, если устраивает, особо не тестировал 
                            )");

            } else if (settings.weather == WEATHER_SOURCE_WEATHERAPI) {
                b.HTML("", R"(<a href="https://www.weatherapi.com/">weatherapi.com</a>)");
                showWeatherError();
                b.HTML("", R"(
                            <b>WeatherAPI.com</b> — требуется API-ключ, бесплатный ключ доступен после регистрации<br>
                            • <b>Бесплатный тариф:</b> 100 000 запросов/месяц, прогноз на 3 дня.<br>
                            • <b>Прогноз на 7 дней:</b> платный тариф Starter.<br>
                            • <b>Обновление:</b> текущая погода — каждые 10–15 минут; прогноз — каждые 4–6 часов.<br>
                            • <b>Комментарий:</b> Как вариант, если устраивает, особо не тестировал 
                            )");

            } else if (settings.weather == WEATHER_SOURCE_VISUAL_CROSSING) {
                b.HTML("", R"(<a href="https://www.visualcrossing.com/">visualcrossing.com</a>)");
                showWeatherError();
                b.HTML("", R"(
                            <b>Visual Crossing</b> — запрос без API-ключа нереализован, бесплатный ключ доступен после регистрации<br>
                            • <b>Без ключа:</b> бесплатный доступ с ограничениями по IP и интенсивности запросов; фиксированная квота не опубликована.<br>
                            • <b>С аккаунтом:</b> до 1000 погодных записей в сутки бесплатно.<br>
                            • <b>Прогноз:</b> 7 дней; почасовой — 24 часа.<br>
                            • <b>Обновление:</b> в Европе ближайший прогноз обновляется примерно каждые 3 часа; дальний — реже, по циклам метеомоделей.<br>
                            • <b>Комментарий:</b> Экспериментальный, получение не стабильно, для тестирования 
                            )");

                if (b.Input("Visual Crossing API Key", AnyPtr(settings.visualcrossing_api_key, 40))) {
                    replaceSpaces(settings.visualcrossing_api_key, SPACE_TO_NONE);
                    b.reload();
                }
                if (b.SwitchTip("Использовать API Key", "Отправлять запросы Visual Crossing с указанным ключом. Если выключено, запросы идут без ключа.", &settings.use_visualcrossing_api_key)) {
                    b.reload();
                }
            }
        }

        /////////////////////////////////////////////////
        // if (settings.internet_time != 0 && settings.internet_time != 3)
        // if (b.SelectTip("Полушарие", "Для фазы луны", "Северное;Южное", &settings.hemisphere)) b.reload();
        ////////////////////////////////////////////////
        }
        {
            sets::Group g2(b, "Координаты для погоды");
        b.LabelTip("Коордианты для погоды", "Погода получается для указанных координат.\nМожно ввести вручную или искать по названию города.\nВвести название или часть названия, нажать - искать.\nЕсли город нашелся - нажать получить, и обновить экран.");
        static uint8_t last_sity = 0;
        {
            sets::Row r(b);
            if (b.InputTip("Город", "Имя города отображаемое в строке даты.\nТакже используется для поиска координат.\nМожно писать кирилицей, иногда нужно между словами писать тире, например \"Санкт-Петербург\".", AnyPtr(settings.city_om, 61))) {
                b.reload();
            }

            if (b.Button("искать")) {
                bool ok = status.getCityCoordinates(settings.city_om);
                if (ok) {
                    last_sity = 0;
                    base.updateNow();
                    ui.notif("Отлично! Город нашелся.");
                    ui.flag_reload_ui = true;
                } else {
                    ui.alert("Ошибка получения координат");
                    ui.flag_reload_ui = true;
                }
            }
        }
        char city_str[5 * sizeof(settings.last_city_owm[0]) + 5];
        size_t city_pos = 0;
        city_str[0] = '\0';
        for (int i = 0; i < 5; i++) {
            size_t len = strlen(settings.last_city_owm[i]);
            if (city_pos + len + 1 >= sizeof(city_str)) break;
            memcpy(city_str + city_pos, settings.last_city_owm[i], len);
            city_pos += len;
            city_str[city_pos++] = ';';
        }
        city_str[city_pos] = '\0';

        if (b.SelectTip("Города", "Последние найденные города.", city_str, &last_sity)) {
            if (last_sity < 5) {
                strncpy(settings.city_om, settings.last_city_owm[last_sity], 60);
                settings.city_om[60] = '\0';  // гарантируем завершающий ноль
                settings.latitude = settings.last_city_lat[last_sity];
                settings.longitude = settings.last_city_lon[last_sity];
                base.updateNow();
            }
            b.reload();
        }
        b.Number("Широта", &settings.latitude);
        b.Number("Долгота", &settings.longitude);

        //////////////////////////////////////////

        if (settings.weather) {
            sets::Buttons g(b);
            if (b.Button("получить погоду")) {
                // b.reload();
                // count();
                ui.flag_reload_ui = true;
                if (status.getWeather()) {
                    ui.show_display_button = true;
                    ui.notif("Погода получена!");
                    DEBUG(SIMBOL_INFO, "Погода получена");
                } else {
                    ui.alert("Ошибка получения погоды!");
                    DEBUG(SIMBOL_ERR, "Ошибка получения погоды");
                    ui.show_display_button = false;
                }
                // b.reload();
            }

            if (ui.show_display_button && b.Button("на экран")) {
                ui.show_display_button = false;

                ui.notif("OK");
                b.reload();
                count();
                displayUpdate(true);
                // b.reload();
                ui.flag_reload_ui = true;
            }
        }
        }
        {
            sets::Group g5(b, "Пороги: текст осадков");
            bool changed = false;
            if (b.NumberTip("Текст: порог 1", "Нижняя граница дождя, мм за сутки.\nНиже — без дождя, от порога — «ДОЖДИК» или «СНЕГ С ДОЖДЁМ».", &settings.precip_text[0], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Текст: порог 2", "Нижняя граница текста «СЛАБЫЙ ДОЖДЬ», мм за сутки.", &settings.precip_text[1], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Текст: порог 3", "Нижняя граница текста «УМЕРЕННЫЙ ДОЖДЬ», мм за сутки.", &settings.precip_text[2], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Текст: порог 4", "Нижняя граница текста «СИЛЬНЫЙ ДОЖДЬ», мм за сутки.", &settings.precip_text[3], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Текст: порог 5", "Нижняя граница текста «ЛИВЕНЬ», мм за сутки.", &settings.precip_text[4], 0.0f, 1000.0f)) changed = true;
            if (changed) {
                precipSortThresholds(settings.precip_text);
                status.save_mem(true);
                b.reload();
            }
        }
        {
            sets::Group g6(b, "Пороги: текст снега");
            bool changed = false;
            if (b.NumberTip("Снег: порог 1", "Нижняя граница снега, мм за сутки.\nНиже — без снега, от порога — «СЛАБЫЙ СНЕГ» или «СНЕГ С ДОЖДЁМ» (вместе с дождём выше его порога 1).", &settings.precip_snow[0], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Снег: порог 2", "Нижняя граница текста «УМЕРЕННЫЙ СНЕГ», мм за сутки.", &settings.precip_snow[1], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Снег: порог 3", "Нижняя граница текста «СНЕГОПАД», мм за сутки.", &settings.precip_snow[2], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Снег: порог 4", "Нижняя граница текста «СИЛЬНЫЙ СНЕГОПАД», мм за сутки.", &settings.precip_snow[3], 0.0f, 1000.0f)) changed = true;
            if (changed) {
                precipSortThresholds(settings.precip_snow, 4);
                status.save_mem(true);
                b.reload();
            }
        }
        {
            sets::Group g4(b, "Пороги: суточный график");
            bool changed = false;
            if (b.NumberTip("Сутки: порог 1", "Нижняя граница 1-го уровня, мм за сутки.\nНа экране: чёрная рамка, без заливки и штриховки.", &settings.precip_day[0], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Сутки: порог 2", "Нижняя граница 2-го уровня, мм за сутки.\nНа экране: чёрная рамка, чёрная редкая штриховка.", &settings.precip_day[1], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Сутки: порог 3", "Нижняя граница 3-го уровня, мм за сутки.\nНа экране: чёрная рамка, красная частая штриховка.", &settings.precip_day[2], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Сутки: порог 4", "Нижняя граница 4-го уровня, мм за сутки.\nНа экране: чёрная рамка, красная сплошная заливка.", &settings.precip_day[3], 0.0f, 1000.0f)) changed = true;
            if (b.NumberTip("Сутки: порог 5", "Нижняя граница 5-го уровня, мм за сутки.\nНа экране: двойная красная рамка, чёрная сплошная заливка.", &settings.precip_day[4], 0.0f, 1000.0f)) changed = true;
            if (changed) {
                precipSortThresholds(settings.precip_day);
                status.save_mem(true);
                b.reload();
            }
            if (b.Button("Тест графика")) {
                precipTestMode = 2;
                ui.precip_test_redraw = 2;
                b.reload();
                displayUpdate(true);
            }
            if (ui.precip_test_redraw == 2 && b.Button("Перерисовать экран")) {
                ui.precip_test_redraw = 0;
                b.reload();
                displayUpdate(true);
            }
        }
    
        {
            sets::Group g3(b, "Пороги: часовой график");
            bool changed = false;
            if (b.NumberTip("Час: порог 1", "Нижняя граница 1-го уровня, мм/ч;\nНа экране: чёрная рамка, без заливки и штриховки.", &settings.precip_hour[0], 0.0f, 200.0f)) changed = true;
            if (b.NumberTip("Час: порог 2", "Нижняя граница 2-го уровня, мм/ч;\nНа экране: чёрная рамка, чёрная редкая штриховка.", &settings.precip_hour[1], 0.0f, 200.0f)) changed = true;
            if (b.NumberTip("Час: порог 3", "Нижняя граница 3-го уровня, мм/ч;\nНа экране: чёрная рамка, красная частая штриховка.", &settings.precip_hour[2], 0.0f, 200.0f)) changed = true;
            if (b.NumberTip("Час: порог 4", "Нижняя граница 4-го уровня, мм/ч;\nНа экране: чёрная рамка, красная сплошная заливка.", &settings.precip_hour[3], 0.0f, 200.0f)) changed = true;
            if (b.NumberTip("Час: порог 5", "Нижняя граница 5-го уровня, мм/ч;\nНа экране: двойная красная рамка, чёрная сплошная заливка.", &settings.precip_hour[4], 0.0f, 200.0f)) changed = true;
            if (changed) {
                precipSortThresholds(settings.precip_hour);
                status.save_mem(true);
                b.reload();
            }
            if (b.Button("Тест графика")) {
                precipTestMode = 1;
                ui.precip_test_redraw = 1;
                b.reload();
                displayUpdate(true);
            }
            if (ui.precip_test_redraw == 1 && b.Button("Перерисовать экран")) {
                ui.precip_test_redraw = 0;
                b.reload();
                displayUpdate(true);
            }
        }

    
    }
    ///////////////////////////////////////////////////////
    // ====================================================
    //  MQTT
    {
        sets::Menu g(b, "📡 MQTT", "sett");
        // sets::Group gr(b, "MQTT");
        if (b.SwitchTip("MQTT", "Получение и отправка данных на MQTT сервер Home Assistant, только данные датчиков", &settings.mqtt)) {
            if (settings.mqtt) {
                if (mqtt_init())
                    ui.notif("MQTT Подключено!");
                else
                    ui.alert("Ошибка подключения MQTT!");
            } else {
                ha.end();
                ui.notif("ОК");
            }

            b.reload();
            // status.refresh_roomEnvironment = true;
        }
        if (settings.mqtt) {
            if (b.Input("Сервер", AnyPtr(settings.mqtt_server, sizeof(settings.mqtt_server)))) {
                replaceSpaces(settings.mqtt_server, SPACE_TO_DOT);
                // status.mqtt_connected = false;
                if (mqtt_init())
                    ui.notif("MQTT Подключено!");
                else
                    ui.alert("Ошибка подключения MQTT!");

                // set_mqtt_server();
                // reconnect_mqtt(true);
                b.reload();
            }
            if (ui.fine_tuning)
                if (b.Input("Логин", AnyPtr(settings.mqtt_user, sizeof(settings.mqtt_user)))) {
                    replaceSpaces(settings.mqtt_user, SPACE_TO_UNDERSCORE);
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    // status.mqtt_connected = false;
                    //  reconnect_mqtt(true);
                    b.reload();
                }
            if (ui.fine_tuning)
                if (b.Pass("Пароль", AnyPtr(settings.mqtt_pass, sizeof(settings.mqtt_pass)))) {
                    replaceSpaces(settings.mqtt_pass, SPACE_TO_NONE);
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");
                    // status.mqtt_connected = false;

                    // reconnect_mqtt(true);
                    b.reload();
                }
            {
                if (b.Number("Порт", &settings.mqtt_port)) {
                    // status.mqtt_connected = false;
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    //  reconnect_mqtt(true);

                    b.reload();
                }
            }
            if (ui.fine_tuning) {
                if (b.Input("Имя клиента", AnyPtr(settings.mqtt_client_name, sizeof(settings.mqtt_client_name)))) {
                    // replaceSpaces(settings.mqtt_client_name, SPACE_TO_UNDERSCORE);
                    //  status.mqtt_connected = false;
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    //  reconnect_mqtt(true);
                    b.reload();
                }
            }
            if (ui.fine_tuning) {
                if (b.InputTip("Подписка", "Топик на который подписываемся", AnyPtr(settings.mqtt_topic_sub, sizeof(settings.mqtt_topic_sub)))) {
                    // replaceSpaces(settings.mqtt_topic_sub, SPACE_TO_SLASH);
                    // toLower_Case(settings.mqtt_topic_sub);
                    //  status.mqtt_connected = false;
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    //  reconnect_mqtt(true);
                    b.reload();
                }
                static uint8_t _devise = 0;
                if (ha.getDevicesCount() > 0)
                    if (b.SelectTip("Доступные устройства", "Выберите устройство, для подписки", ha.getDevicesString(), &_devise)) {
                        DEBUG(SIMBOL_INFO, "Топик этого устройства: ", settings.mqtt_topic_pub);
                        DEBUG(SIMBOL_INFO, "Текущий топик подписки : ", settings.mqtt_topic_sub);

                        if (ha.getTopic(_devise) == settings.mqtt_topic_pub) {
                            DEBUG(SIMBOL_INFO, "Топик выбранного устройства: ", ha.getTopic(_devise));
                            DEBUG(SIMBOL_ERR, "Нельзя выбирать самого себя");
                            ui.alert("Нельзя выбирать самого себя");
                        } else {
                            strncpy(settings.mqtt_topic_sub, ha.getTopic(_devise).c_str(), 60);
                            ui.notif("ОК");
                            DEBUG(SIMBOL_INFO, "Новый топик для подписки: ", settings.mqtt_topic_sub);
                            mqtt_init();
                        }

                        b.reload();
                    }
            }

            if (ui.fine_tuning) {
                if (b.InputTip("Отправлять", "Топик для отправки сообщения", AnyPtr(settings.mqtt_topic_pub, sizeof(settings.mqtt_topic_pub)))) {
                    // replaceSpaces(settings.mqtt_topic_pub, SPACE_TO_SLASH);
                    // toLower_Case(settings.mqtt_topic_pub);
                    //  status.mqtt_connected = false;
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    //  reconnect_mqtt(true);
                    b.reload();
                }
            }

            if (b.SwitchTip("отправлять данные", "Отправлять данные с датчиков. Температура, влажность, co2 и т.д.", &settings.send_mqtt)) {
                b.reload();
            }
            if (ui.fine_tuning) {
                if (b.NumberTip("Попыток подключения", "Максимум неудачных. Сбрасывается раз в час или - включить выключить мктт. 0 - не ограничивать", &settings.count_mqtt)) {
                    ha.setMaxAttempts(settings.count_mqtt);
                    b.reload();
                }
                b.LabelNumTip("Неудачных попыток подключения", "количество текущих неудачных попыток подключения", ha.getReconnectAttempts());
            }

            // if (b.Input("сообщение", "Сообщение о подключении", AnyPtr(settings.mqtt_topic_msg, sizeof(settings.mqtt_topic_msg)))) {
            //     // replaceSpaces(settings.mqtt_topic_msg, SPACE_TO_UNDERSCORE);
            //     status.mqtt_connected = false;
            //
            //    reconnect_mqtt(true);
            //    b.reload();
            //}

            // кнопки
            if (ha.isConnected()) {  // status.mqtt_connected
                if (settings.send_mqtt) {
                    if (b.Button("опубликовать ")) {
                        // send_ha_discovery();
                        if (sendMqttData())
                            ui.notif("OK");
                        else
                            ui.alert("Ошибка");

                        b.reload();
                    }
                }
            } else {
                if (b.Button("подключиться", status.mqtt_count >= settings.count_mqtt ? sets::Colors::Red : sets::Colors::Default)) {
                    //  set_mqtt_server();
                    if (mqtt_init())
                        ui.notif("MQTT Подключено!");
                    else
                        ui.alert("Ошибка подключения MQTT!");

                    // status.mqtt_connected = false;
                    //  reconnect_mqtt(true);
                    b.reload();
                }
            }
        }
    }
    ///////////////////////////////////////////////////////
    // ====================================================
    ///////////////////////////////////////////////////////
    // ====================================================
    // ДАТЧИКИ
    {
        sets::Menu g(b, "🌡️ ДАТЧИКИ", "sett");
        {
            {
                sets::Group gr(b, "Выбор источника данных");

                if (b.Select("Источник температуры в помещении", "BME/BMP;SHT;MQTT;SCD40;AHT", &settings.source_temp)) {
                    status.updateSensors();
                    b.reload();
                }
                if (b.Select("Источник влажности в помещении", "BME/BMP;SHT;MQTT;SCD40;AHT", &settings.source_hum)) {
                    status.updateSensors();
                    b.reload();
                }
                if (b.Select("Источник давления", "BME/BMP;MQTT;OUTSIDE", &settings.source_press)) {
                    status.updateSensors();
                    b.reload();
                }
                if (b.Select("Источник CO2", "MQTT;SCD40", &settings.source_co2)) {
                    status.updateSensors();
                    b.reload();
                }

                // if (b.Select("Источник PM", "", "MQTT;PMS", &settings.source_pm)) {
                //     if (settings.source_co2 == 1) status.pms_tick();
                //     b.reload();
                // }

                ui.reload(b);
            }

            {
                sets::Group gr(b, "Выбор и инициализация датчиков");
                b.Paragraph("", "• адрес в десятичном формате\n");
                {
                    sets::Row r(b);
                    b.LED("", status.available_bmep, sets::Colors::Gray, sets::Colors::Green);
                    if (b.Switch("BME/P280", &settings.bmep_snsr)) {
                        status.initBMP();

                        status.updateSensors();
                        base.updateNow();
                        b.reload();
                    }
                }

                if (b.Number("адрес bmp/bme*", &settings.ADDR_BME_P)) {
                    status.initBMP();

                    status.updateSensors();
                    base.updateNow();
                    b.reload();
                }
                {
                    sets::Row r(b);
                    b.LED("", status.available_sht, sets::Colors::Gray, sets::Colors::Green);
                    if (b.Switch("SHT | GXHT", &settings.sht_snsr)) {
                        status.initSHT();

                        status.updateSensors();
                        base.updateNow();
                        b.reload();
                    }
                }

                b.Label("адрес sht", "зашит в датчик, смотри лог");

                {
                    sets::Row r(b);
                    b.LED("", status.available_aht, sets::Colors::Gray, sets::Colors::Green);
                    if (b.Switch("AHT", &settings.aht_snsr)) {
                        status.initAHT();

                        status.updateSensors();
                        base.updateNow();
                        b.reload();
                    }
                }

                if (b.Number("адрес aht", &settings.ADDR_AHT)) {
                    status.initAHT();

                    status.updateSensors();
                    base.updateNow();
                    b.reload();
                }

                {
                    sets::Row r(b);
                    b.LED("", status.available_rtc, sets::Colors::Gray, sets::Colors::Green);
                    if (b.Switch("DS3231 (часы)", &settings.rtc_snsr)) {
                        status.initRTC();

                        status.updateSensors();
                        base.updateNow();
                        b.reload();
                    }
                }

                if (b.Number("адрес rtc", &settings.ADDR_RTC)) {
                    status.initRTC();

                    status.updateSensors();
                    base.updateNow();
                    b.reload();
                }

                {
                    sets::Row r(b);
                    b.LED("", status.available_scd40, sets::Colors::Gray, sets::Colors::Green);
                    if (b.Switch("SCD40", &settings.scd40_snsr)) {
                        status.initSCD40();

                        status.updateSensors();
                        base.updateNow();
                        b.reload();
                    }
                }

                if (b.Number("адрес SCD40", &settings.ADDR_SCD40)) {
                    status.initSCD40();

                    status.updateSensors();
                    base.updateNow();
                    b.reload();
                }

                if (b.Button("инициализация i2c")) {
                    if (settings.debug_lvl > Debug::DBG_LVL_ALL) DEBUG(SIMBOL_ERR, "Полный вывод в дебаг требует уровень - ALL");

                    status.I2C_Init();
                    b.reload();
                }
            }

            {
                sets::Group gr(b, "Данные датчиков");
                bool anyEnabled = false;

                if (settings.bmep_snsr) {
                    anyEnabled = true;
                    const bool dataOk = status.available_bmep && status.bmep_temp != -99 && status.bmep_hum > 0 && status.bme_press > 0;
                    if (dataOk) {
                        b.Label("BME/P280 температура", String(status.bmep_temp) + " °C");
                        b.Label("BME/P280 влажность", String(status.bmep_hum) + " %");
                        b.Label("BME/P280 давление", String(status.bme_press) + " мм рт. ст.");
                    } else {
                        b.Label("BME/P280", "Ошибка: нет данных от датчика", sets::Colors::Red);
                    }
                }

                if (settings.sht_snsr) {
                    anyEnabled = true;
                    const bool dataOk = status.available_sht && status.sht_temp != -99 && status.sht_hum > 0;
                    if (dataOk) {
                        b.Label("SHT | GXHT температура", String(status.sht_temp) + " °C");
                        b.Label("SHT | GXHT влажность", String(status.sht_hum) + " %");
                    } else {
                        b.Label("SHT | GXHT", "Ошибка: нет данных от датчика", sets::Colors::Red);
                    }
                }

                if (settings.aht_snsr) {
                    anyEnabled = true;
                    const bool dataOk = status.available_aht && status.aht_temp != -99 && status.aht_hum > 0;
                    if (dataOk) {
                        b.Label("AHT температура", String(status.aht_temp) + " °C");
                        b.Label("AHT влажность", String(status.aht_hum) + " %");
                    } else {
                        b.Label("AHT", "Ошибка: нет данных от датчика", sets::Colors::Red);
                    }
                }

                if (settings.rtc_snsr) {
                    anyEnabled = true;
                    if (status.available_rtc && rtc.isOK()) {
                        b.Label("DS3231 время", rtc.timeToString());
                        b.Label("DS3231 дата", rtc.dateToString());
                        b.Label("DS3231 температура", String(rtc.getTempInt()) + " °C");
                    } else {
                        b.Label("DS3231 (часы)", "Ошибка: нет данных от датчика", sets::Colors::Red);
                    }
                }

                if (settings.scd40_snsr) {
                    anyEnabled = true;
                    const bool dataOk = status.available_scd40 && status.scd40_co2 > 0 && status.scd40_temp != -99 && status.scd40_hum > 0;
                    if (dataOk) {
                        b.Label("SCD40 температура", String(status.scd40_temp) + " °C");
                        b.Label("SCD40 влажность", String(status.scd40_hum) + " %");
                        b.Label("SCD40 CO2", String(status.scd40_co2) + " ppm");
                    } else {
                        b.Label("SCD40", "Ошибка: нет данных от датчика", sets::Colors::Red);
                    }
                }

                if (!anyEnabled) {
                    b.Paragraph("", "Нет включённых датчиков");
                }
                if (b.Button("опросить датчики")) {
                    if (status.CheckSensors())
                        ui.notif("ОК");
                    else
                        ui.alert("Нет доступных датчиков");
                    b.reload();
                }
            }

            {
                sets::Group gr(b, "Коэффициенты");

                if (b.Number("Коэффициент температуры", &settings.temp_calibration_coeff)) {
                    b.reload();
                }
                if (b.Number("Коэффициент влажности", &settings.hum_calibration_coeff)) {
                    b.reload();
                }
                if (b.Number("Коэффициент co2", &settings.co2_calibration_coeff)) {
                    b.reload();
                }
            }
            ui.reload(b);
            /*
                    b.HTML("", "<span class=\"HR\"></span>");
                    if (b.Number("макс. температура процессора", "Порог температуры для уведомления", &settings.alert_cpu_temp, 0, 255)) {
                    }
                    if (b.Button("Тест перегрева")) {
                        // tele.send("🌡️ Внимание!\nПерегрев процессора часов!\n" + (String)status.esp_cpu_temp + "°C");
                        // if (settings.mode < MODE_SPACE) settings.previusMode = settings.mode;
                        // settings.mode = MODE_OVERHEATING_ANIM;
                        b.reload();
                    }
            */
        }
    }
    ///////////////////////////////////////////////////////

    ///////////////////////////////////////////////////////
    // ====================================================

    {
        sets::Menu g(b, "🛜 Веб интерфейс и WiFi", "wifi");
        {
            {
                sets::Group r(b, "Веб интерфейс");
                if (b.Select("Цветовая схема", "Black;Gray;White;Red;Orange;Yellow;Green;Mint;Aqua;Blue;Violet;Pink;", &settings.color_theme)) {
                    switch (settings.color_theme) {
                        case 0:
                            sett.config.theme = sets::Colors::Black;
                            break;
                        case 1:
                            sett.config.theme = sets::Colors::Gray;
                            break;
                        case 2:
                            sett.config.theme = sets::Colors::White;
                            break;
                        case 3:
                            sett.config.theme = sets::Colors::Red;
                            break;
                        case 4:
                            sett.config.theme = sets::Colors::Orange;
                            break;
                        case 5:
                            sett.config.theme = sets::Colors::Yellow;
                            break;
                        case 6:
                            sett.config.theme = sets::Colors::Green;
                            break;
                        case 7:
                            sett.config.theme = sets::Colors::Mint;
                            break;
                        case 8:
                            sett.config.theme = sets::Colors::Aqua;
                            break;
                        case 9:
                            sett.config.theme = sets::Colors::Blue;
                            break;
                        case 10:
                            sett.config.theme = sets::Colors::Violet;
                            break;
                        case 11:
                            sett.config.theme = sets::Colors::Pink;
                            break;
                        default:
                            sett.config.theme = sets::Colors::Default;
                            break;
                    }

                    b.reload();
                }
            }

            wifi_group();

            ui.reload(b);
        }
    }

    {
        sets::Menu g(b, "⚙️ Дополнительные настройки", "sett");

    if (b.SwitchTip("Сон", "Засыпать между обновлениями экрана", &settings.sleep)) b.reload();
    // время
    {
        sets::Group gr(b, "🕐 ВРЕМЯ");
        {
            String receivedSource = settings.weather_time_from_ntp ? "Получения погоды(интернет)" : "Получения погоды(rtc)";
            String timeSources = receivedSource + ";Из интернета;Часы;Обновления погоды";
            if (b.SelectTip("Источник времени", "Получения погоды(интернет/rtc) - время последнего получения данных погоды.\nИз интернета - синхронизированное с NTP сервером.\nЧасы - из встроенного модуля (RTC).\nОбновления погоды - время которое отдал сервер погоды (без хода часов).", timeSources, &settings.internet_time)) {
                ntp_init();
                // status.refresh_date = true;
                //  gluon.clock_tik ();
                b.reload();
            }
            bool rtcNeeded = (settings.internet_time == 2) ||
                             (settings.internet_time == 0 && !settings.weather_time_from_ntp);
            if (rtcNeeded) {
                if (!status.available_rtc) {
                    b.Label(" ", "МОДУЛЬ ЧАСОВ (RTC) НЕДОСТУПЕН", sets::Colors::Red);
                } else if (!isValidClockDatime(rtc.getTime())) {
                    b.Label(" ", "RTC НЕ ИНИЦИАЛИЗИРОВАН (УСТАНОВИТЕ ВРЕМЯ)", sets::Colors::Red);
                }
            }
            if (settings.internet_time == 0)
                if (b.SwitchTip("Время получения погоды из интернета", "Вкл. - время получения погоды берётся по NTP. Выкл. - по RTC (часам).", &settings.weather_time_from_ntp)) {
                    ntp_init();
                    b.reload();
                }
            if (ui.fine_tuning && settings.internet_time == 1)
                if (b.Input("Host", AnyPtr(settings.ntp_host, 30))) {
                    status.save_mem(true);
                    b.reload();
                }
            // установить часовой пояс
            if (settings.internet_time != 3) {
                if (b.NumberTip("Time zone", "Часовой пояс в часах, например 3 - Москва", &settings.timeZone)) {
                    NTP.setGMT(settings.timeZone);
                    b.reload();
                }
            } else {
                b.LabelNumTip("Часовой пояс", "Часовой пояс выбранной точки в часах, например 3 - Москва", WxConditions[0].Timezone / 3600);
            }

            // информер времени
            if (settings.internet_time == 1) {
                b.LabelTip("Время", "Время синхронизированное с NTP сервером", NTP.timeToString() + " " + NTP.dateToString());
            } else if (settings.internet_time == 0) {
                int32_t received = getWeatherReceivedUnix();
                String receivedStr = "--";
                if (received > 0) {
                    Datime dt((uint32_t)received);
                    receivedStr = dt.timeToString() + " " + dt.dateToString();
                }
                b.LabelTip("Время получения", "Время последнего получения данных погоды по выбранному источнику", receivedStr);
                Datime sourceDt;
                String sourceStr = "--";
                if (getSelectedClockDatime(sourceDt)) sourceStr = sourceDt.timeToString() + " " + sourceDt.dateToString();
                b.LabelTip("Текущее время источника", settings.weather_time_from_ntp ? "Текущее время NTP (интернет)" : "Текущее время RTC (часы)", sourceStr);
            } else if (settings.internet_time == 3) {
                b.LabelTip("Время обновления погоды", "Время обновления, полученное от сервера погоды", ConvertUnixTime(getLastWeatherUnix()));
            } else if (settings.internet_time == 2) {
                Datime dt = rtc.getTime();
                uint32_t _unix = dt.getUnix();
                if (b.DateTime("Установить", &_unix)) {
                    rtc.setUnix(_unix);
                    NTP.sync(_unix);
                    b.reload();
                }
            }
            {
                sets::Buttons r(b);

                switch (settings.internet_time) {
                    case 0:  // время получения погоды: одна кнопка для выбранного источника
                        if (b.Button("обновить время")) {
                            if (settings.weather_time_from_ntp) DEBUG(SIMBOL_INFO, "[NTP] Получаем время с сервера");
                            ntp_init();
                            b.reload();
                        }
                        break;
                    case 1:  // ntp сервер
                        if (b.Button(F("получить"))) {
                            DEBUG(SIMBOL_INFO, "[NTP] Получаем время с сервера");
                            NTP.updateNow();
                            b.reload();
                        }
                        break;
                    case 2:  // часы
                        if (b.Button("обновить время")) {
                            Datime dt = rtc.getTime();
                            uint32_t _unix = dt.getUnix();
                            rtc.setUnix(_unix);
                            NTP.sync(_unix);
                            b.reload();
                        }
                        break;
                    case 3:  // время обновления погоды
                        break;

                    default:
                        break;
                }
            }

        }  // группа ВРЕМЯ
    }
    



        {
            sets::Group r(b, "🐛 Дебаг");

            if (b.Select("Debug", "Нет;Serial;Logger;LCD;", &settings.debug)) {

                /////
                if (settings.debug == Debug::DBG_NO) {  //&& settings.mode == MODE_DEBUG
                    // settings.mode = MODE_BIG_SECONDS;
                    // settings.previusMode = MODE_BIG_SECONDS;
                }

                b.reload();
            }
            if (settings.debug == Debug::DBG_LCD) b.Label("Нереализорвано!"); 
            if (settings.debug == Debug::DBG_SERIAL) b.LabelNum("Скорость порта", SERIAL_SPEED);

            if (ui.fine_tuning && settings.debug && settings.debug != Debug::DBG_LCD)
                if (b.Switch("Метки", &settings.color_debug)) b.reload();
            if (settings.debug)
                if (b.Select("Debug Level", "All;Info;Warning;Error;", &settings.debug_lvl)) b.reload();

            if (settings.debug > 0) b.SwitchTip("Расширенное инфо в дебаг", "Будет выводить в дебаг больше информации", &settings.extra_debug);
            // if (settings.debug == Debug::DBG_LOGGER) {
            if (settings.debug == Debug::DBG_LOGGER) b.Log(logger);

            {
                sets::Buttons r(b);

                if (settings.debug == Debug::DBG_LOGGER || settings.debug == Debug::DBG_LCD)
                    if (b.Button("Очистить"))  //
                    {
                        logger.clear();

                        ui.notif("OK");
                        b.reload();
                    }

                if (b.Button("Инфо")) {
                    logger.clear();
                    ui.printDebugInfo();
                    ui.notif("OK");
                    b.reload();
                }
            }
            // }

        }  // sets::Group r(b, "Дебаг");

        if (ui.fine_tuning && !settings.welcome_message)
            if (b.Button("показать приветствие", sets::Colors::Orange)) {
                settings.welcome_message = true;
                b.reload();
            }

        if (b.Button("Перезагрузить", 0xEB5453)) {
            ui.notif("OK");
            b.reload();

            sett.tick();
            delay(200);
            ESP.restart();
        }  // 11337763
        if (b.Confirm(H(delete_sett), "сбросить до заводских и перезагрузить?")) {
            if (b.build.value.toBool()) {
                reset_settings();
            }
        }
        if (b.Button("сбросить настройки до заводских", 0xEB5453)) {
            ui.show_cnfrm_delete = true;
        }
    }

    ui.reload(b);
    // Перезагрузить // Обновить экран
    {
        sets::Buttons r(b);
        if (b.Button("Перезагрузить", 0xEB5453)) {
            ui.notif("OK");
            b.reload();

            sett.tick();
            delay(200);
            ESP.restart();
        }  // 11337763
        if (b.Button("На экран")) {
            static unsigned long lastCallTime = 0;
            ui.show_display_button = false;
            if (millis() - lastCallTime < 10000) {
                ui.alert("Слишком часто");
                return;
            } else {
                // display.clearScreen();

                displayUpdate(true);

                ui.notif("OK");
                b.reload();
            }
            lastCallTime = millis();

            b.reload();
        }
    }

}  // build
void update(sets::Updater& u) {
    if (ui.show_cnfrm_reset) {
        ui.show_cnfrm_reset = false;
        u.confirm(H(reset_sett));
    }
    if (ui.show_cnfrm_delete) {
        ui.show_cnfrm_delete = false;
        u.confirm(H(delete_sett));
    }
    if (ui.show_alert) {
        ui.show_alert = false;
        u.alert(ui.alertStr);
    }
    if (ui.show_notif) {
        ui.show_notif = false;
        u.notice(ui.notifStr);
    }
}
size_t sketchSize;
void sett_init() {
    String mdnsName = wifi.generateUniqueMDNSName(settings.ssid_ap);
    wifi.registerSettingsMdns(mdnsName);
    sett.begin(true, mdnsName.c_str());
    sett.onBuild(build);
    sett.onUpdate(update);
    switch (settings.color_theme) {
        case 0:
            sett.config.theme = sets::Colors::Black;
            break;
        case 1:
            sett.config.theme = sets::Colors::Gray;
            break;
        case 2:
            sett.config.theme = sets::Colors::White;
            break;
        case 3:
            sett.config.theme = sets::Colors::Red;
            break;
        case 4:
            sett.config.theme = sets::Colors::Orange;
            break;
        case 5:
            sett.config.theme = sets::Colors::Yellow;
            break;
        case 6:
            sett.config.theme = sets::Colors::Green;
            break;
        case 7:
            sett.config.theme = sets::Colors::Mint;
            break;
        case 8:
            sett.config.theme = sets::Colors::Aqua;
            break;
        case 9:
            sett.config.theme = sets::Colors::Blue;
            break;
        case 10:
            sett.config.theme = sets::Colors::Violet;
            break;
        case 11:
            sett.config.theme = sets::Colors::Pink;
            break;
        default:
            sett.config.theme = sets::Colors::Default;
            break;
    }

    sett.setProjectInfo("Погодная станция</br>" NAME "</br> Серийный номер: " SERIAL_NUMBER "</br>");  // , "https://github.com/TonTon-Macout/GLUONiCA";
    sett.setVersion(VERSION);
    sett.setUpdatePeriod(600);
    sett.setPopupTimeout(5500);

    sketchSize = ESP.getSketchSize();

    sett.onUpdateFWStart([]() {
        // led.on();
        DEBUG(SIMBOL_ERR, "==============================");
        DEBUG(SIMBOL_WAR, "==== OTA  UPDATE  STARTED ====");
        // printOta(223);
        printOta();
    });

    // sett.onUpdateFWProgress([](size_t current, size_t final) {
    //
    //    Serial.printf("progress: %u%%\r", (current / (sketchSize / 100)));
    //
    //    Serial.print("current ");
    //    Serial.println(current);
    //
    //    Serial.print("final ");
    //    Serial.println(final);
    //
    //    printOta(current / (sketchSize / 100));
    //});

    sett.onUpdateFWDone([](bool res) {
        // led.off();
        DEBUG(SIMBOL_INFO, "======== OTA FINISHED ========");
        DEBUG(SIMBOL_WAR, "========== RESTART  ==========");
        // printOta(225);
    });
}

//=========================================================================================//

//=========================================================================================//
void listFiles(const char* dirname, uint8_t level) {
    // Открываем директорию
    File root = LittleFS.open(dirname);
    if (!root) {
        DEBUG(SIMBOL_ERR, ("[LittleFS] Ошибка открытия директории: ") + String(dirname));
        return;
    }
    if (!root.isDirectory()) {
        DEBUG(SIMBOL_ERR, ("[LittleFS] Не является директорией: ") + String(dirname));
        return;
    }

    // Увеличиваем отступ для вложенных директорий
    String indent = "";
    for (uint8_t i = 0; i < level; i++) {
        indent += "  ";  // Два пробела для каждого уровня вложенности
    }

    // Обходим файлы в директории
    File file = root.openNextFile();
    while (file) {
        String fileName = file.name();
        if (file.isDirectory()) {
            DEBUG(SIMBOL_INFO, indent + F("[LittleFS] Директория: ") + fileName);
            // Рекурсивно обходим поддиректорию
            listFiles((String(dirname) + "/" + fileName).c_str(), level + 1);
        } else {
            DEBUG(SIMBOL_INFO, indent + ("[ФАЙЛ] ") + fileName + (", Размер: ") + String(file.size()) + (" байт"));
        }
        file = root.openNextFile();
    }
}
//=========================================================================================//
bool if_button() {
    if (knp_boot.click()) {
        DEBUG(SIMBOL_WAR, "КЛИК!");
        if (!_setup_) {
            settings.hourly_weather_charts = !settings.hourly_weather_charts;
            status.save_mem(true);
            ui.flag_reload_ui = true;
            displayUpdate(true);
        }
        return true;
    }

    return false;
}
void count() {
    esp_task_wdt_reset();
    if (_setup_) return;  // сюды не заходим - поломается
    bool nested = _countActive;
    if (!nested) _countActive = true;

    wifi.tick();
    ArduinoOTA.handle();
    sett.tick();
    if (WIFI && settings.mqtt) ha.loop();
    if_button();

    if (base.tick() == FD_WRITE) DEBUG(SIMBOL_INFO, "[BASE] Сохранили настройки");
    if (NTP.tick()) updt_time();

    if (nested) return;
    if (_weatherFetchActive) {
        _countActive = false;
        return;
    }

    bool wifi_reconnected = wifi.consumeReconnectEvent();
    if (wifi_reconnected) {
        DEBUG(SIMBOL_WAR, "[WIFI] Соединение восстановлено, принудительно обновляем погоду и дисплей");
    }

    uint16_t weather_minutes = weatherIntervalMinutes();
    uint16_t sensor_minutes = sensorIntervalMinutes();
    bool sensor_due = (uint32_t)(millis() - lastSensorMillis) >= (uint32_t)sensor_minutes * 60000UL;
    bool weather_due = wifi_reconnected || (uint32_t)(millis() - lastWeatherMillis) >= (uint32_t)weather_minutes * 60000UL;
    bool sensors_updated = false;
    bool weather_updated = false;

    if (sensor_due || weather_due) updt_time();

    if (sensor_due) {
        DEBUG(SIMBOL_WAR, "=== Пора опросить датчики ===");
        DEBUG(SIMBOL_INFO, status.get_quiet_mode() ? "тихий режим, интервал датчиков: " : "обычный режим, интервал датчиков: ", sensor_minutes * 60, " секунд");
        status.CheckSensors();
        lastSensorMillis = millis();
        rtc_since_sensor_s = 0;
        saveSensorCache();
        printHeap("[SENSORS] после опроса");
        sensors_updated = true;
    }

    if (weather_due) {
        DEBUG(SIMBOL_WAR, "=== Пора получить погоду ===");
        DEBUG(SIMBOL_INFO, status.get_quiet_mode() ? "тихий режим, интервал погоды: " : "обычный режим, интервал погоды: ", weather_minutes * 60, " секунд");
        if (WIFI) {
            if (status.getWeather())
                DEBUG(SIMBOL_INFO, "Погода получена");
            else
                DEBUG(SIMBOL_ERR, "Ошибка получения погоды");
        } else {
            if (settings.weather != 0)
                status.setWeatherError(WEATHER_ERR_WIFI, "нет подключения к Wi-Fi");
            else
                status.clearWeatherError();
            DEBUG(SIMBOL_ERR, "[WEATHER] Неудалось подключиться к вайфай");
        }
        lastWeatherMillis = millis();
        rtc_since_weather_s = 0;
        rtc_weather_error = status.weather_error;
        saveWeatherCache();
        printHeap("[WEATHER] кэш сохранён");
        weather_updated = true;
    }

    if (sensors_updated || weather_updated) {
        if (settings.mqtt && settings.send_mqtt) sendMqttData();
        displayUpdate(wifi_reconnected);
    }

    EVERY_S(10) {
        status.check_settings();
    };

    // раз в час
    static bool new_hour = false;
    if (minute == 0 && second <= 4 && !new_hour) {
        status.mqtt_count = 0;
        ha.resetReconnectAttempts();
        new_hour = true;
    } else if (new_hour && second > 4)
        new_hour = false;

    _countActive = false;

    static unsigned long reload_ui_start = 0;
    if (ui.flag_reload_ui) {
        if (reload_ui_start == 0) {
            reload_ui_start = millis();
        } else if (millis() - reload_ui_start >= 2000) {
            reload_ui_start = 0;
            ui.flag_reload_ui = false;
            sett.reload();
        }
    } else {
        reload_ui_start = 0;
    }
}

void setup() {
    esp_task_wdt_config_t twdt = {
        .timeout_ms = 60000,
        .idle_core_mask = (1 << 0),  // как в ядре по умолчанию: idle ядра 0
        .trigger_panic = true        // при срабатывании паника + бэктрейс
    };
    esp_task_wdt_reconfigure(&twdt);
    esp_task_wdt_add(NULL);  // подписываем loopTask

    StartTime = millis();
    Serial.begin(SERIAL_SPEED);
    bool first = false;

    // ======== FILE SYSTEM ========
#ifdef ESP32
    LittleFS.begin(true);
#else
    LittleFS.begin();
#endif

    base.addWithoutWipe(true);
    FDstat_t stat = base.read();

    DEBUG(SIMBOL_WAR, F("========== ЗАГРУЗКА =========="));
    DEBUG(("Прошивка: "), VERSION);
    DEBUG(("Имя: "), settings.name);
    DEBUG(("Сетевое имя: "), settings.ssid_ap);
    printHeap("[SETUP] старт");

    gluon.InitialiseDisplay();
    bool boot_flag = if_button();
    bool deep_sleep_wake = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) && !boot_flag;

    DEBUG(F("\n"));
    if (!settings.debug)
        DEBUG(SIMBOL_WAR, F("Дебаг выключен"));
    else {
        if (settings.debug == Debug::DBG_SERIAL) DEBUG(SIMBOL_INFO, "Дебаг включен, SERIAL: " + String(SERIAL_SPEED));
        if (settings.debug == Debug::DBG_LCD) DEBUG(SIMBOL_INFO, "Дебаг включен, LCD");
        if (settings.debug == Debug::DBG_LOGGER) DEBUG(SIMBOL_INFO, "Дебаг включен, LOGGER");
    }

    DEBUG(SIMBOL_WAR, F("--------- FILE SYSTEM ---------"));
    boot_flag = if_button();
    switch (stat) {
        case FD_FS_ERR:
            DEBUG(SIMBOL_ERR, F("[File system] file system error!!!"));
            break;
        case FD_FILE_ERR:
            DEBUG(SIMBOL_ERR, F("[File system] file error"));
            break;
        case FD_WRITE:
            DEBUG(SIMBOL_INFO, F("[File system] first start, data write!"));
            first = true;
            break;
        case FD_ADD:
            DEBUG(SIMBOL_INFO, F("[File system] data add"));
            break;
        case FD_READ:
            DEBUG(SIMBOL_INFO, F("[File system] data read ok"));
            break;

        default:
            DEBUG(SIMBOL_ERR, F("[File system] file system n/a error!!!"));
            break;
    }
    DEBUG(SIMBOL_INFO, F("[LittleFS] Список файлов:"));
    if (settings.debug > 0) listFiles("/");

    if (settings.show_logo_screen) gluon.displayLogo();
    // === I2C ===
    DEBUG(SIMBOL_WAR, F("------------ I2C ------------"));
    boot_flag = if_button();
    status.I2C_Init();
    status.I2C_sensors_init();
    printHeap("[SETUP] после I2C");

    bool restored_from_sleep = false;
    if (deep_sleep_wake && rtc_schedule_valid) {
        restoreWeatherCache();
        restoreSensorCache();
        if (rtc_last_weather_time <= 0 && WxConditions[0].Dt > 0)
            rtc_last_weather_time = WxConditions[0].Dt;
        status.weather_error = rtc_weather_error;
        rtc_since_weather_s += rtc_sleep_seconds;
        rtc_since_sensor_s += rtc_sleep_seconds;
        restored_from_sleep = true;
        DEBUG(SIMBOL_INFO, "[SLEEP] Пробуждение по таймеру, кэш восстановлен");
        DEBUG(SIMBOL_INFO, "[SLEEP] Прошло с погоды: " + String(rtc_since_weather_s) + " с; с датчиков: " + String(rtc_since_sensor_s) + " с");
        printHeap("[SLEEP] после восстановления кэша");
    } else {
        rtc_schedule_valid = false;
        rtc_since_weather_s = 0;
        rtc_since_sensor_s = 0;
        rtc_sleep_seconds = 0;
        rtc_display_hash_valid = false;
    }

    // ======== WIFI ========
    DEBUG(SIMBOL_WAR, F("------------ WIFI -----------"));
    boot_flag = if_button();
    wifi.begin();
    //
    if ((!settings.sleep && settings.show_logo_screen && settings.show_ip_in_logo_screen) ||
        first ||
        wifi.isAccessPoint() ||
        (boot_flag && settings.show_logo_screen && settings.show_ip_in_logo_screen))
        gluon.displayHost();

    // После заставки/экрана подключения основной экран должен быть перерисован
    rtc_display_hash_valid = false;

    // === NTP ===
    DEBUG(SIMBOL_WAR, F("------------ NTP ------------"));
    boot_flag = if_button();
    ntp_init();
    updt_time();
    printHeap("[SETUP] после NTP");

    // === WEATHER ===

    DEBUG(SIMBOL_WAR, F("------------ WEATHER ------------"));
    boot_flag = if_button();
    bool RxWeather = false;
    bool weather_updated = false;
    bool sensors_updated = false;
    bool sensr_avialable = false;

    uint32_t weather_interval_s = (uint32_t)weatherIntervalMinutes() * 60UL;
    uint32_t sensor_interval_s = (uint32_t)sensorIntervalMinutes() * 60UL;
    bool weather_due = !restored_from_sleep || rtc_since_weather_s >= weather_interval_s;
    bool sensor_due = !restored_from_sleep || rtc_since_sensor_s >= sensor_interval_s;

    if (weather_due) {
        if (WIFI) {
            RxWeather = status.getWeather();
        } else {
            if (settings.weather != 0)
                status.setWeatherError(WEATHER_ERR_WIFI, "нет подключения к Wi-Fi");
            else
                status.clearWeatherError();
            DEBUG(SIMBOL_ERR, "[WEATHER] Неудалось подключиться к вайфай");
        }
        if (RxWeather) DEBUG(SIMBOL_WAR, "[WEATHER] Погода получена!");
        weather_updated = true;
        lastWeatherMillis = millis();
        rtc_since_weather_s = 0;
        rtc_weather_error = status.weather_error;
        saveWeatherCache();
    } else {
        lastWeatherMillis = millis() - (unsigned long)rtc_since_weather_s * 1000UL;
        DEBUG(SIMBOL_INFO, "[WEATHER] Погода не просрочена, пропуск");
    }

    DEBUG(SIMBOL_WAR, F("------------ SENSORS ------------"));
    if (sensor_due) {
        sensr_avialable = status.CheckSensors();
        sensors_updated = true;
        lastSensorMillis = millis();
        rtc_since_sensor_s = 0;
        saveSensorCache();
    } else {
        lastSensorMillis = millis() - (unsigned long)rtc_since_sensor_s * 1000UL;
        DEBUG(SIMBOL_INFO, "[SENSORS] Датчики не просрочены, пропуск");
    }

    bool data_updated = weather_updated || sensors_updated;
    if (data_updated && (restored_from_sleep || RxWeather || sensr_avialable))
        displayUpdate();
    else if (!restored_from_sleep && !(RxWeather || sensr_avialable))
        DEBUG(SIMBOL_ERR, "[DISPLAY] Нет данных для отображения!");

    if (settings.sleep && !boot_flag) {
        if (WIFI && settings.mqtt) {
            mqtt_init(true);
            if (data_updated && settings.send_mqtt) sendMqttData();
        }
        BeginSleep();
    }

    wifi.setAutoDisableTimeout(settings.sleep_duration);
    wifi.resetActivityTimer();

    // === OTA ===
    ota_init();

    // === MQTT ===
    if (WIFI)
        if (settings.mqtt) {
            mqtt_init();
            if (data_updated && settings.send_mqtt) sendMqttData();
        }

    // ======== SETTINGS ========
    DEBUG(SIMBOL_WAR, "---------- SETTINGS ---------");
    sett_init();

    // ======== СТАРТУЕМ ========
    Datime dt = NTP.get();
    DEBUG(SIMBOL_WAR, "===============================");

    DEBUG(SIMBOL_ERR, "[START TIME] ", dt.dateToString() + " " + dt.timeToString());
    // if (settings.tele_start_message && !status.get_quiet_mode())
    //     tele.send("Стартууеем!!!\n" + String(settings.ssid_ap) + "\n" + dt.dateToString() + " " + dt.timeToString());

    Timer_print.start((uint32_t)weatherIntervalMinutes() * 60UL * 1000UL);

    DEBUG(SIMBOL_WAR, "======== СТАРТУУЕЕМ!!! ========");
    DEBUG(" \n");

    _setup_ = false;
}
// #########################################################################################
void loop() {
    count();
}

// #########################################################################################
void BeginSleep2() {
    updt_time();
    display.powerOff();
    ha.end();
    wifi.disableWiFi();

    long SleepTimer = settings.sleep_duration * 60;                  // theoretical sleep duration
    long offset = (minute % settings.sleep_duration) * 60 + second;  // number of seconds elapsed after last theoretical wake-up time point
    if (offset > settings.sleep_duration / 2 * 60) {                 // waking up too early will cause <offset> too large
        offset -= settings.sleep_duration * 60;                      // then we should make it negative, so as to extend this coming sleep duration
    }
    esp_sleep_enable_timer_wakeup((SleepTimer - offset) * 1000000LL);  // do compensation to cover ESP32 RTC timer source inaccuracies

    DEBUG("[SLEEP] Входим в " + String(SleepTimer) + " секундный период сна");
    DEBUG("[SLEEP] Бодрствовали: " + String((millis() - StartTime) / 1000.0, 3) + " секунд");
    DEBUG("[SLEEP] Запускаем период глубокого сна...");
    printHeap("[SLEEP] перед сном");
    DEBUG(SIMBOL_WAR, "[SLEEP] Бай - бай!");

    esp_deep_sleep_start();  //
}
// #########################################################################################

void BeginSleep() {
    updt_time();
    saveWeatherCache();
    saveSensorCache();
    rtc_weather_error = status.weather_error;

    uint32_t weather_interval_s = (uint32_t)weatherIntervalMinutes() * 60UL;
    uint32_t sensor_interval_s = (uint32_t)sensorIntervalMinutes() * 60UL;
    uint32_t elapsed_weather = (millis() - lastWeatherMillis) / 1000UL;
    uint32_t elapsed_sensor = (millis() - lastSensorMillis) / 1000UL;
    uint32_t remaining_weather = elapsed_weather >= weather_interval_s ? 0 : weather_interval_s - elapsed_weather;
    uint32_t remaining_sensor = elapsed_sensor >= sensor_interval_s ? 0 : sensor_interval_s - elapsed_sensor;
    uint32_t sleep_seconds = min(remaining_weather, remaining_sensor);
    if (sleep_seconds < 30) sleep_seconds = 30;

    rtc_since_weather_s = elapsed_weather;
    rtc_since_sensor_s = elapsed_sensor;
    rtc_sleep_seconds = sleep_seconds;
    rtc_schedule_valid = true;

    esp_sleep_enable_timer_wakeup((uint64_t)sleep_seconds * 1000000ULL);

    display.powerOff();
    ha.end();
    wifi.disableWiFi();

    DEBUG(SIMBOL_WAR, "[SLEEP] Город засыпает, просыпается мафия.");
    if (status.get_quiet_mode()) DEBUG(SIMBOL_WAR, "[SLEEP] Ночной режим активен, период сна увеличен");
    DEBUG("[SLEEP] Интервал погоды: " + String(weather_interval_s) + " сек, датчиков: " + String(sensor_interval_s) + " сек");
    DEBUG("[SLEEP] Прошло с погоды: " + String(elapsed_weather) + " сек, с датчиков: " + String(elapsed_sensor) + " сек");
    DEBUG("[SLEEP] Спим: " + String(sleep_seconds) + " сек");
    DEBUG("[SLEEP] Бодрствовали: " + String((millis() - StartTime) / 1000.0, 3) + " сек");
    printHeap("[SLEEP] перед сном");
    DEBUG(SIMBOL_WAR, "[SLEEP] Бай - бай!");

    esp_deep_sleep_start();
}
