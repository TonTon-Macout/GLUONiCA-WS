#pragma once

// Compatibility layer for the existing read-side JSON code.
// Parsing and storage are provided by GyverLibs/GSON; no ArduinoJson dependency.
#ifndef GSON_NO_LIMITS
#define GSON_NO_LIMITS
#endif
#include <string.h>
#include <GSON.h>

class JsonObject;
class JsonArray;

class JsonVariant {
 public:
  gson::Entry entry;
  JsonVariant() = default;
  JsonVariant(const gson::Entry& e) : entry(e) {}

  JsonVariant operator[](const char* key) const { return JsonVariant(entry[key]); }
  JsonVariant operator[](const String& key) const { return JsonVariant(entry[key]); }
  JsonVariant operator[](int index) const { return JsonVariant(entry[index]); }
  bool isNull() const { return !entry.valid() || entry.type() == gson::Type::Null; }
  bool containsKey(const char* key) const { return entry.has(key); }
  size_t size() const { return entry.length(); }
  template <typename T> bool is() const { return entry.valid(); }
  operator JsonObject() const;
  operator JsonArray() const;
  template <typename T> T as() const { return static_cast<T>(entry); }
  template <typename T> operator T() const { return static_cast<T>(entry); }
  template <typename T> T operator|(T fallback) const {
    if (!entry.valid() || entry.type() == gson::Type::Null) return fallback;
    return static_cast<T>(entry);
  }
  JsonVariant operator|(const JsonVariant& fallback) const { return (!entry.valid() || entry.type() == gson::Type::Null) ? fallback : *this; }
};

class JsonObject : public JsonVariant {
 public:
  using JsonVariant::JsonVariant;
};
class JsonArray : public JsonVariant {
 public:
  using JsonVariant::JsonVariant;
};
inline JsonVariant::operator JsonObject() const { return JsonObject(entry); }
inline JsonVariant::operator JsonArray() const { return JsonArray(entry); }

template <> inline bool JsonVariant::is<const char*>() const {
  return entry.valid() && entry.type() == gson::Type::String;
}
template <> inline String JsonVariant::as<String>() const { return entry.toString(); }
template <> inline JsonObject JsonVariant::as<JsonObject>() const { return JsonObject(entry); }
template <> inline JsonArray JsonVariant::as<JsonArray>() const { return JsonArray(entry); }


class JsonDocument {
 public:
  gson::Parser parser;
  String raw;                 // only for the Stream/String overloads
  const char* rawPtr = nullptr;  // external buffer; must outlive the parser
  JsonVariant operator[](const char* key) { return JsonVariant(parser[key]); }
  JsonVariant operator[](const String& key) { return JsonVariant(parser[key]); }
  bool containsKey(const char* key) { return parser[key].valid(); }
  bool parse(const String& input) {
    raw = input;
    rawPtr = raw.c_str();
    return parser.parse(raw);
  }
  bool parse(const char* input) {
    rawPtr = input;
    return parser.parse(input, strlen(input));
  }
  bool parse(const char* input, size_t length) {
    rawPtr = input;
    return parser.parse(input, (uint16_t)length);
  }
  void reserve(size_t entries) { parser.reserve(entries); }
};

class DeserializationError {
  bool failed_ = false;
  char message_[40] = "No error";
 public:
  DeserializationError() = default;
  DeserializationError(bool failed, const char* message) : failed_(failed) {
    if (message) {
      strncpy(message_, message, sizeof(message_) - 1);
      message_[sizeof(message_) - 1] = 0;
    }
  }
  DeserializationError(bool failed, const __FlashStringHelper* message) : failed_(failed) {
    if (message) {
      strncpy_P(message_, (PGM_P)message, sizeof(message_) - 1);
      message_[sizeof(message_) - 1] = 0;
    }
  }
  explicit operator bool() const { return failed_; }
  const char* c_str() const { return message_; }
};

inline DeserializationError deserializeJson(JsonDocument& doc, const String& input) {
  bool ok = doc.parse(input);
  return DeserializationError(!ok, ok ? nullptr : doc.parser.readError());
}
inline DeserializationError deserializeJson(JsonDocument& doc, const char* input) {
  bool ok = doc.parse(input);
  return DeserializationError(!ok, ok ? nullptr : doc.parser.readError());
}
inline DeserializationError deserializeJson(JsonDocument& doc, const char* input, size_t length) {
  bool ok = doc.parse(input, length);
  return DeserializationError(!ok, ok ? nullptr : doc.parser.readError());
}
inline DeserializationError deserializeJson(JsonDocument& doc, Stream& stream) {
  // Stream::readString() waits for the stream timeout instead of stopping
  // at a temporary gap between network packets.
  doc.raw = stream.readString();
  doc.rawPtr = doc.raw.c_str();
  bool ok = doc.parser.parse(doc.raw);
  return DeserializationError(!ok, ok ? nullptr : doc.parser.readError());
}
