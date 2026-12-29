#include "core/validate.hpp"

#include <cmath>

#include "core/unicode.hpp"

namespace sakuya {

ValidationError::ValidationError(const std::string& path, const std::string& message)
    : std::runtime_error(path.empty() ? message : path + ": " + message),
      issues(Json::array({{{"path", path.empty() ? Json::array() : Json::array({path})}, {"message", message}}})) {}

void Input::fail(std::string_view key, const std::string& message) { throw ValidationError(std::string(key), message); }

Input::Input(const Json& body, bool fromQuery) : body_(&body), fromQuery_(fromQuery) {
  if (!body.is_object()) fail("", "Expected an object");
}
Input::Input(Json&& body, bool fromQuery) : owned_(std::move(body)), body_(&owned_), fromQuery_(fromQuery) {
  if (!body_->is_object()) fail("", "Expected an object");
}

const Json& Input::raw(std::string_view key) const {
  static const Json NOTHING;
  const auto it = body_->find(key);
  return it == body_->end() ? NOTHING : *it;
}
bool Input::has(std::string_view key) const { return body_->contains(key); }
bool Input::isNull(std::string_view key) const { return has(key) && raw(key).is_null(); }

std::string Input::text(std::string_view key, std::size_t min, std::size_t max, bool trimmed) const {
  const Json& v = raw(key);
  if (!v.is_string()) fail(key, "Expected text");
  std::string s = trimmed ? trim(v.get_ref<const std::string&>()) : v.get<std::string>();
  const std::size_t length = jsLength(s);
  if (length < min) fail(key, min == 1 ? "Must not be empty" : "Must have at least " + std::to_string(min) + " characters");
  if (length > max) fail(key, "Must have at most " + std::to_string(max) + " characters");
  return s;
}

double Input::number(std::string_view key, Range range) const {
  const Json& v = raw(key);
  std::optional<double> n;
  if (v.is_number()) n = v.get<double>();
  else if (fromQuery_ && v.is_string()) n = parseNumber(v.get_ref<const std::string&>());
  if (!n || !std::isfinite(*n)) fail(key, "Expected a number");
  if (*n < range.min) fail(key, "Must be at least " + numberText(range.min));
  if (*n > range.max) fail(key, "Must be at most " + numberText(range.max));
  return *n;
}

i64 Input::integer(std::string_view key, Range range) const {
  const double n = number(key, range);
  if (n != std::floor(n) || std::fabs(n) > 9007199254740991.0) fail(key, "Expected a whole number");
  return static_cast<i64>(n);
}

bool Input::boolean(std::string_view key) const {
  const Json& v = raw(key);
  if (!v.is_boolean()) fail(key, "Expected true or false");
  return v.get<bool>();
}

std::string Input::oneOf(std::string_view key, std::initializer_list<const char*> allowed) const {
  const Json& v = raw(key);
  std::string list;
  for (const char* option : allowed) {
    if (v.is_string() && v.get_ref<const std::string&>() == option) return option;
    list += (list.empty() ? "" : ", ") + std::string(option);
  }
  fail(key, "Expected one of: " + list);
}

std::vector<i64> Input::ids(std::string_view key, std::size_t min, std::size_t max) const {
  const Json& v = raw(key);
  if (!v.is_array()) fail(key, "Expected a list of ids");
  if (v.size() < min) fail(key, "Expected at least " + std::to_string(min));
  if (v.size() > max) fail(key, "Expected at most " + std::to_string(max));
  std::vector<i64> out;
  out.reserve(v.size());
  for (const auto& item : v) {
    if (!item.is_number() || item.get<double>() != std::floor(item.get<double>())) fail(key, "Expected whole numbers");
    out.push_back(item.is_number_float() ? static_cast<i64>(item.get<double>()) : item.get<i64>());
  }
  return out;
}

std::vector<std::string> Input::texts(std::string_view key, std::size_t min, std::size_t max) const {
  const Json& v = raw(key);
  if (!v.is_array()) fail(key, "Expected a list");
  if (v.size() < min) fail(key, "Expected at least " + std::to_string(min));
  if (v.size() > max) fail(key, "Expected at most " + std::to_string(max));
  std::vector<std::string> out;
  for (const auto& item : v) {
    if (!item.is_string()) fail(key, "Expected a list of texts");
    out.push_back(item.get<std::string>());
  }
  return out;
}

std::optional<std::string> Input::maybeText(std::string_view key, std::size_t min, std::size_t max, bool trimmed) const {
  return has(key) ? std::optional(text(key, min, max, trimmed)) : std::nullopt;
}
std::optional<i64> Input::maybeInteger(std::string_view key, Range range) const {
  return has(key) ? std::optional(integer(key, range)) : std::nullopt;
}
std::optional<double> Input::maybeNumber(std::string_view key, Range range) const {
  return has(key) ? std::optional(number(key, range)) : std::nullopt;
}
std::optional<bool> Input::maybeBoolean(std::string_view key) const {
  return has(key) ? std::optional(boolean(key)) : std::nullopt;
}
std::optional<std::string> Input::maybeOneOf(std::string_view key, std::initializer_list<const char*> allowed) const {
  return has(key) ? std::optional(oneOf(key, allowed)) : std::nullopt;
}

}  // namespace sakuya
