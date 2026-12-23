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
  String raw;  // GSON references the original input; keep it alive as long as the parser.
  JsonVariant operator[](const char* key) { return JsonVariant(parser[key]); }
  JsonVariant operator[](const String& key) { return JsonVariant(parser[key]); }
  bool containsKey(const char* key) { return parser[key].valid(); }
  bool parse(const String& input) { return parser.parse(input); }
  bool parse(const char* input, size_t length) { raw = input; if (raw.length() > length) raw.remove(length); return parser.parse(raw); }
  String errorString() { return String(parser.readError()); }
};

class DeserializationError {
  bool failed_ = false;
  String message_ = "No error";
 public:
  DeserializationError() = default;
  DeserializationError(bool failed, const String& message) : failed_(failed), message_(message) {}
  explicit operator bool() const { return failed_; }
  const char* c_str() const { return message_.c_str(); }
};

inline DeserializationError deserializeJson(JsonDocument& doc, const String& input) {
  bool ok = doc.parse(input);
  return DeserializationError(!ok, ok ? String("No error") : doc.errorString());
}
inline DeserializationError deserializeJson(JsonDocument& doc, const char* input) {
  bool ok = doc.parse(input, strlen(input));
  return DeserializationError(!ok, ok ? String("No error") : doc.errorString());
}
inline DeserializationError deserializeJson(JsonDocument& doc, Stream& stream) {
  // Stream::readString() waits for the stream timeout instead of stopping
  // at a temporary gap between network packets.
  doc.raw = stream.readString();
  bool ok = doc.parser.parse(doc.raw);
  return DeserializationError(!ok, ok ? String("No error") : doc.errorString());
}
