#include "packetmux/sdk/Params.h"

#include <array>
#include <cstdio>
#include <locale>
#include <sstream>
#include <string_view>

#include "JsonReader.h"

namespace packetmux::sdk {
namespace {

// The largest whole number every language reads exactly.
constexpr int64_t MAX_INT = (1LL << 53U) - 1;

constexpr std::array<const char*, PARAM_TYPE_MAX> TYPE_NAMES = {
    "string", "bool", "float", "int"};

[[noreturn]] void failField(const ParamField& i_field) {
  throw InvalidParams(i_field.name + " is not a " +
                      TYPE_NAMES.at(i_field.type));
}

ParamValue checkInt(const ParamField& i_field, const ParamValue& i_value) {
  int64_t number = 0;
  if (const int64_t* const whole = std::get_if<int64_t>(&i_value)) {
    number = *whole;
  } else if (const double* const real = std::get_if<double>(&i_value)) {
    // Checked before the cast, which is undefined out of range.
    if (std::fabs(*real) > static_cast<double>(MAX_INT) ||
        std::trunc(*real) != *real) {
      failField(i_field);
    }
    number = static_cast<int64_t>(*real);
  } else {
    failField(i_field);
  }
  if (number > MAX_INT || number < -MAX_INT) {
    failField(i_field);
  }
  return number;
}

ParamValue checkFloat(const ParamField& i_field, const ParamValue& i_value) {
  if (const int64_t* const whole = std::get_if<int64_t>(&i_value)) {
    return static_cast<double>(*whole);
  }
  const double* const real = std::get_if<double>(&i_value);
  if (real == nullptr || !std::isfinite(*real)) {
    failField(i_field);
  }
  return *real;
}

ParamValue checkValue(const ParamField& i_field, const ParamValue& i_value) {
  if (std::holds_alternative<std::monostate>(i_value)) {
    if (!i_field.nullable) {
      throw InvalidParams(i_field.name + " is null");
    }
    return i_value;
  }
  switch (i_field.type) {
    case PARAM_TYPE_INT:
      return checkInt(i_field, i_value);
    case PARAM_TYPE_FLOAT:
      return checkFloat(i_field, i_value);
    case PARAM_TYPE_BOOL:
      if (std::holds_alternative<bool>(i_value)) {
        return i_value;
      }
      break;
    case PARAM_TYPE_STRING:
      if (const std::string* const text = std::get_if<std::string>(&i_value);
          text != nullptr && JsonReader::isUtf8(*text)) {
        return i_value;
      }
      break;
    case PARAM_TYPE_MAX:
      break;
  }
  failField(i_field);
}

std::string quote(const std::string_view i_text) {
  std::string quoted = "\"";
  for (const char character : i_text) {
    const uint8_t byte = static_cast<uint8_t>(character);
    if (character == '"' || character == '\\') {
      quoted.push_back('\\');
      quoted.push_back(character);
    } else if (byte < 0x20U) {
      std::array<char, 7U> escaped{};
      std::snprintf(escaped.data(), escaped.size(), "\\u%04x",
                    static_cast<uint32_t>(byte));
      quoted += escaped.data();
    } else {
      quoted.push_back(character);
    }
  }
  return quoted + "\"";
}

std::string formatFloat(const double i_value) {
  std::ostringstream stream;
  stream.imbue(std::locale::classic());
  stream.precision(std::numeric_limits<double>::max_digits10);
  stream << i_value;
  return stream.str();
}

std::string format(const ParamValue& i_value) {
  if (const bool* const flag = std::get_if<bool>(&i_value)) {
    return *flag ? "true" : "false";
  }
  if (const int64_t* const whole = std::get_if<int64_t>(&i_value)) {
    return std::to_string(*whole);
  }
  if (const double* const real = std::get_if<double>(&i_value)) {
    return formatFloat(*real);
  }
  if (const std::string* const text = std::get_if<std::string>(&i_value)) {
    return quote(*text);
  }
  return "null";
}

}  // namespace

Bytes ParamsCodec::encode(const std::vector<ParamField>& i_fields,
                          const ParamValues& i_values) {
  std::string json = "{";
  for (const ParamField& field : i_fields) {
    const auto found = i_values.find(field.name);
    if (found == i_values.end()) {
      throw InvalidParams("missing field " + field.name);
    }
    if (json.size() > 1U) {
      json += ",";
    }
    json += quote(field.name) + ":" + format(checkValue(field, found->second));
  }
  json += "}";
  return Bytes(json.begin(), json.end());
}

ParamValues ParamsCodec::decode(const std::vector<ParamField>& i_fields,
                                const std::span<const uint8_t> i_params) {
  const std::string text(i_params.begin(), i_params.end());
  const std::map<std::string, JsonReader::Member> members =
      JsonReader(text).readObject();
  ParamValues values;
  for (const ParamField& field : i_fields) {  // undeclared names are ignored
    const auto found = members.find(field.name);
    if (found != members.end()) {
      if (found->second.nested) {
        failField(field);
      }
      values[field.name] = checkValue(field, found->second.value);
    } else if (field.defaultValue.has_value()) {
      values[field.name] = *field.defaultValue;
    } else {
      throw InvalidParams("missing field " + field.name);
    }
  }
  return values;
}

}  // namespace packetmux::sdk
