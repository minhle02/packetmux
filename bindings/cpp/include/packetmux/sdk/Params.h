#pragma once

#include <cmath>
#include <concepts>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "packetmux/sdk/Errors.h"

namespace packetmux::sdk {

enum ParamType : uint8_t {
  PARAM_TYPE_STRING = 0U,
  PARAM_TYPE_BOOL,
  PARAM_TYPE_FLOAT,
  PARAM_TYPE_INT,
  PARAM_TYPE_MAX,
};

// monostate is null.
using ParamValue =
    std::variant<std::monostate, bool, int64_t, double, std::string>;
using ParamValues = std::map<std::string, ParamValue>;

struct ParamField {
  std::string name;
  ParamType type = PARAM_TYPE_STRING;
  bool nullable = false;
  std::optional<ParamValue> defaultValue;  // used when the field is missing
};

/**
 * Turns params into JSON and back: a flat object of declared fields. Both
 * methods throw InvalidParams. An int field always decodes to int64_t, and a
 * float field to double.
 */
class ParamsCodec {
 public:
  ParamsCodec() = delete;

  static Bytes encode(const std::vector<ParamField>& i_fields,
                      const ParamValues& i_values);
  static ParamValues decode(const std::vector<ParamField>& i_fields,
                            const std::span<const uint8_t> i_params);
};

/**
 * How a C++ type maps to a param type.
 */
template <typename M>
class ParamTraits;

template <>
class ParamTraits<std::string> {
 public:
  static constexpr ParamType TYPE = PARAM_TYPE_STRING;
  static constexpr bool NULLABLE = false;
  static ParamValue toValue(const std::string& i_member) { return i_member; }
  static std::string fromValue(const ParamValue& i_value) {
    return std::get<std::string>(i_value);
  }
};

template <>
class ParamTraits<bool> {
 public:
  static constexpr ParamType TYPE = PARAM_TYPE_BOOL;
  static constexpr bool NULLABLE = false;
  static ParamValue toValue(const bool i_member) { return i_member; }
  static bool fromValue(const ParamValue& i_value) {
    return std::get<bool>(i_value);
  }
};

template <std::floating_point M>
class ParamTraits<M> {
 public:
  static constexpr ParamType TYPE = PARAM_TYPE_FLOAT;
  static constexpr bool NULLABLE = false;
  static ParamValue toValue(const M i_member) {
    return static_cast<double>(i_member);
  }
  static M fromValue(const ParamValue& i_value) {
    const M member = static_cast<M>(std::get<double>(i_value));
    if (!std::isfinite(member)) {
      throw InvalidParams("a number is out of range");
    }
    return member;
  }
};

template <std::integral M>
class ParamTraits<M> {
 public:
  static constexpr ParamType TYPE = PARAM_TYPE_INT;
  static constexpr bool NULLABLE = false;
  static ParamValue toValue(const M i_member) {
    if (!std::in_range<int64_t>(i_member)) {
      throw InvalidParams("a number is out of range");
    }
    return static_cast<int64_t>(i_member);
  }
  static M fromValue(const ParamValue& i_value) {
    const int64_t number = std::get<int64_t>(i_value);
    if (!std::in_range<M>(number)) {
      throw InvalidParams("a number is out of range");
    }
    return static_cast<M>(number);
  }
};

template <typename M>
class ParamTraits<std::optional<M>> {
 public:
  static constexpr ParamType TYPE = ParamTraits<M>::TYPE;
  static constexpr bool NULLABLE = true;
  static ParamValue toValue(const std::optional<M>& i_member) {
    return i_member.has_value() ? ParamTraits<M>::toValue(*i_member)
                                : ParamValue();
  }
  static std::optional<M> fromValue(const ParamValue& i_value) {
    if (std::holds_alternative<std::monostate>(i_value)) {
      return std::nullopt;
    }
    return ParamTraits<M>::fromValue(i_value);
  }
};

/**
 * A stream type: a kind, plus the fields of a struct that are its params.
 *
 *   struct Greet {
 *     std::string name;
 *     bool shout = false;
 *   };
 *   const auto GREET = StreamType<Greet>("greet")
 *                          .field("name", &Greet::name)
 *                          .field("shout", &Greet::shout, false);
 *
 * Members may be std::string, bool, integers, floating point, or a
 * std::optional of those, which also accepts null. A field with a default may
 * be missing on the wire.
 */
template <typename T>
class StreamType {
 public:
  explicit StreamType(std::string i_kind) : m_kind(std::move(i_kind)) {}

  template <typename M>
  StreamType& field(const std::string& i_name, M T::* const i_member) {
    return add(i_name, i_member, std::nullopt);
  }
  template <typename M>
  StreamType& field(const std::string& i_name, M T::* const i_member,
                    const std::type_identity_t<M>& i_default) {
    return add(i_name, i_member, ParamTraits<M>::toValue(i_default));
  }

  const std::string& kind() const { return m_kind; }

  Bytes encode(const T& i_params) const {
    ParamValues values;
    for (const Accessor& accessor : m_accessors) {
      accessor.save(i_params, &values);
    }
    return ParamsCodec::encode(m_fields, values);
  }
  T decode(const std::span<const uint8_t> i_params) const {
    const ParamValues values = ParamsCodec::decode(m_fields, i_params);
    T params{};
    for (const Accessor& accessor : m_accessors) {
      accessor.load(values, &params);
    }
    return params;
  }

 private:
  struct Accessor {
    std::function<void(const T&, ParamValues*)> save;
    std::function<void(const ParamValues&, T*)> load;
  };

  template <typename M>
  StreamType& add(const std::string& i_name, M T::* const i_member,
                  const std::optional<ParamValue>& i_default) {
    ParamField declared;
    declared.name = i_name;
    declared.type = ParamTraits<M>::TYPE;
    declared.nullable = ParamTraits<M>::NULLABLE;
    declared.defaultValue = i_default;
    m_fields.push_back(std::move(declared));

    Accessor accessor;
    accessor.save = [i_name, i_member](const T& i_params,
                                       ParamValues* const o_values) {
      (*o_values)[i_name] = ParamTraits<M>::toValue(i_params.*i_member);
    };
    accessor.load = [i_name, i_member](const ParamValues& i_values,
                                       T* const o_params) {
      o_params->*i_member = ParamTraits<M>::fromValue(i_values.at(i_name));
    };
    m_accessors.push_back(std::move(accessor));
    return *this;
  }

  std::string m_kind;
  std::vector<ParamField> m_fields;
  std::vector<Accessor> m_accessors;
};

}  // namespace packetmux::sdk
