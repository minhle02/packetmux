#include "JsonReader.h"

#include <cmath>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

namespace packetmux::sdk {
namespace {

// A peer must not be able to run the stack out.
constexpr uint32_t MAX_DEPTH = 128U;

[[noreturn]] void fail() { throw InvalidParams("params are not valid JSON"); }

bool isDigit(const char i_character) {
  return i_character >= '0' && i_character <= '9';
}

void appendUtf8(const uint32_t i_codePoint, std::string* const o_text) {
  const auto append = [o_text](const uint32_t i_byte) {
    o_text->push_back(static_cast<char>(static_cast<uint8_t>(i_byte)));
  };
  if (i_codePoint < 0x80U) {
    append(i_codePoint);
  } else if (i_codePoint < 0x800U) {
    append(0xC0U | (i_codePoint >> 6U));
    append(0x80U | (i_codePoint & 0x3FU));
  } else if (i_codePoint < 0x10000U) {
    append(0xE0U | (i_codePoint >> 12U));
    append(0x80U | ((i_codePoint >> 6U) & 0x3FU));
    append(0x80U | (i_codePoint & 0x3FU));
  } else {
    append(0xF0U | (i_codePoint >> 18U));
    append(0x80U | ((i_codePoint >> 12U) & 0x3FU));
    append(0x80U | ((i_codePoint >> 6U) & 0x3FU));
    append(0x80U | (i_codePoint & 0x3FU));
  }
}

}  // namespace

std::map<std::string, JsonReader::Member> JsonReader::readObject() {
  if (!isUtf8(m_text)) {
    fail();
  }
  skipSpace();
  if (peek() != '{') {
    throw InvalidParams("params are not an object");
  }
  std::map<std::string, Member> members = readMembers(0U);
  skipSpace();
  if (m_position != m_text.size()) {
    fail();
  }
  return members;
}

bool JsonReader::isUtf8(const std::string_view i_text) {
  size_t index = 0U;
  while (index < i_text.size()) {
    const uint8_t lead = static_cast<uint8_t>(i_text[index++]);
    if (lead < 0x80U) {
      continue;
    }
    size_t following = 0U;
    uint32_t codePoint = 0U;
    uint32_t smallest = 0U;  // anything below has a shorter form
    if ((lead & 0xE0U) == 0xC0U) {
      following = 1U;
      codePoint = lead & 0x1FU;
      smallest = 0x80U;
    } else if ((lead & 0xF0U) == 0xE0U) {
      following = 2U;
      codePoint = lead & 0x0FU;
      smallest = 0x800U;
    } else if ((lead & 0xF8U) == 0xF0U) {
      following = 3U;
      codePoint = lead & 0x07U;
      smallest = 0x10000U;
    } else {
      return false;
    }
    if (i_text.size() - index < following) {
      return false;
    }
    for (; following > 0U; --following) {
      const uint8_t next = static_cast<uint8_t>(i_text[index++]);
      if ((next & 0xC0U) != 0x80U) {
        return false;
      }
      codePoint = (codePoint << 6U) | (next & 0x3FU);
    }
    const bool surrogate = codePoint >= 0xD800U && codePoint <= 0xDFFFU;
    if (codePoint < smallest || codePoint > 0x10FFFFU || surrogate) {
      return false;
    }
  }
  return true;
}

JsonReader::Member JsonReader::readValue(const uint32_t i_depth) {
  if (i_depth > MAX_DEPTH) {
    fail();
  }
  skipSpace();
  Member member;
  switch (peek()) {
    case '{':
      readMembers(i_depth);
      member.nested = true;
      break;
    case '[':
      skipArray(i_depth);
      member.nested = true;
      break;
    case '"':
      member.value = readString();
      break;
    case 't':
      expect("true");
      member.value = true;
      break;
    case 'f':
      expect("false");
      member.value = false;
      break;
    case 'n':
      expect("null");
      break;
    default:
      member.value = readNumber();
      break;
  }
  return member;
}

void JsonReader::skipArray(const uint32_t i_depth) {
  expect("[");
  skipSpace();
  if (take(']')) {
    return;
  }
  do {
    readValue(i_depth + 1U);
    skipSpace();
  } while (take(','));
  expect("]");
}

std::map<std::string, JsonReader::Member> JsonReader::readMembers(
    const uint32_t i_depth) {
  std::map<std::string, Member> members;
  expect("{");
  skipSpace();
  if (take('}')) {
    return members;
  }
  do {
    skipSpace();
    const std::string name = readString();
    skipSpace();
    expect(":");
    members[name] = readValue(i_depth + 1U);
    skipSpace();
  } while (take(','));
  expect("}");
  return members;
}

std::string JsonReader::readString() {
  expect("\"");
  std::string text;
  while (!take('"')) {
    const char character = peek();
    if (static_cast<uint8_t>(character) < 0x20U) {
      fail();  // a control character, or the end of the text
    }
    ++m_position;
    if (character == '\\') {
      readEscape(&text);
    } else {
      text.push_back(character);
    }
  }
  return text;
}

void JsonReader::readEscape(std::string* const o_text) {
  const char kind = peek();
  ++m_position;
  switch (kind) {
    case '"':
    case '\\':
    case '/':
      o_text->push_back(kind);
      return;
    case 'b':
      o_text->push_back('\b');
      return;
    case 'f':
      o_text->push_back('\f');
      return;
    case 'n':
      o_text->push_back('\n');
      return;
    case 'r':
      o_text->push_back('\r');
      return;
    case 't':
      o_text->push_back('\t');
      return;
    case 'u':
      break;
    default:
      fail();
  }
  uint32_t codePoint = readHex4();
  if (codePoint >= 0xD800U && codePoint <= 0xDBFFU) {
    expect("\\u");
    const uint32_t low = readHex4();
    if (low < 0xDC00U || low > 0xDFFFU) {
      fail();
    }
    codePoint = 0x10000U + ((codePoint - 0xD800U) << 10U) + (low - 0xDC00U);
  } else if (codePoint >= 0xDC00U && codePoint <= 0xDFFFU) {
    fail();  // half a pair has no UTF-8 form
  }
  appendUtf8(codePoint, o_text);
}

uint32_t JsonReader::readHex4() {
  uint32_t value = 0U;
  for (uint32_t count = 0U; count < 4U; ++count) {
    const char digit = peek();
    ++m_position;
    value <<= 4U;
    if (isDigit(digit)) {
      value += static_cast<uint32_t>(digit - '0');
    } else if (digit >= 'a' && digit <= 'f') {
      value += static_cast<uint32_t>(digit - 'a') + 10U;
    } else if (digit >= 'A' && digit <= 'F') {
      value += static_cast<uint32_t>(digit - 'A') + 10U;
    } else {
      fail();
    }
  }
  return value;
}

double JsonReader::readNumber() {
  const size_t start = m_position;
  take('-');
  if (!take('0')) {
    readDigits();
  }
  if (take('.')) {
    readDigits();
  }
  if (take('e') || take('E')) {
    if (!take('+')) {
      take('-');
    }
    readDigits();
  }
  // Not strtod: it follows the locale, and an application may have set one.
  // Not from_chars: Apple's library has none for double yet.
  std::istringstream stream(
      std::string(m_text.substr(start, m_position - start)));
  stream.imbue(std::locale::classic());
  double value = 0.0;
  stream >> value;
  if (stream.fail() && std::fabs(value) >= 1.0) {
    return std::numeric_limits<double>::infinity();  // too large
  }
  return value;
}

void JsonReader::readDigits() {
  if (!isDigit(peek())) {
    fail();
  }
  while (isDigit(peek())) {
    ++m_position;
  }
}

void JsonReader::skipSpace() {
  while (take(' ') || take('\t') || take('\n') || take('\r')) {
  }
}

bool JsonReader::take(const char i_expected) {
  if (m_position < m_text.size() && m_text[m_position] == i_expected) {
    ++m_position;
    return true;
  }
  return false;
}

void JsonReader::expect(const std::string_view i_expected) {
  for (const char character : i_expected) {
    if (!take(character)) {
      fail();
    }
  }
}

char JsonReader::peek() const {
  return m_position < m_text.size() ? m_text[m_position] : '\0';
}

}  // namespace packetmux::sdk
