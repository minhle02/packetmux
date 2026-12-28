#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "packetmux/sdk/Params.h"

namespace packetmux::sdk {

/**
 * Reads one JSON object. It is only for params: values that are arrays or
 * objects are checked, and then dropped. Every number becomes a double, as in
 * JavaScript. Throws InvalidParams.
 */
class JsonReader {
 public:
  struct Member {
    ParamValue value;
    bool nested = false;  // an array or object, so value is not set
  };

  explicit JsonReader(const std::string_view i_text) : m_text(i_text) {}

  // The last of any repeated names wins.
  std::map<std::string, Member> readObject();

  static bool isUtf8(const std::string_view i_text);

 private:
  Member readValue(const uint32_t i_depth);
  void skipArray(const uint32_t i_depth);
  std::map<std::string, Member> readMembers(const uint32_t i_depth);
  std::string readString();
  void readEscape(std::string* const o_text);
  uint32_t readHex4();
  double readNumber();
  void readDigits();
  void skipSpace();
  bool take(const char i_expected);
  void expect(const std::string_view i_expected);
  char peek() const;

  std::string_view m_text;
  size_t m_position = 0U;
};

}  // namespace packetmux::sdk
