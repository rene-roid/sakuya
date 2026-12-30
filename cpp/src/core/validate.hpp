#pragma once
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

namespace sakuya {

/** Input of the wrong shape: a 400 with `issues` saying which field. */
struct ValidationError : std::runtime_error {
  Json issues;
  ValidationError(const std::string& path, const std::string& message);
};

struct Range {
  double min = -HUGE_VAL;
  double max = HUGE_VAL;
};

/**
 * Reads the fields of a request body or query string, refusing what doesn't fit. A key that is missing
 * gives the default or nullopt; for a query, numbers and switches are read from their text.
 *
 *   Input in(req.body());
 *   const auto ids = in.ids("ids", 1, 5000);
 *   const bool liked = in.boolean("liked");
 */
class Input {
 public:
  explicit Input(const Json& body, bool fromQuery = false);
  explicit Input(Json&& body, bool fromQuery = false);

  bool has(std::string_view key) const;
  /** Present and null. */
  bool isNull(std::string_view key) const;
  /** The raw value; null when missing. */
  const Json& raw(std::string_view key) const;

  // Required: a missing value is an error.
  std::string text(std::string_view key, std::size_t min = 0, std::size_t max = SIZE_MAX, bool trimmed = false) const;
  i64 integer(std::string_view key, Range range = {}) const;
  double number(std::string_view key, Range range = {}) const;
  bool boolean(std::string_view key) const;
  std::string oneOf(std::string_view key, std::initializer_list<const char*> allowed) const;
  /** An array of whole numbers. */
  std::vector<i64> ids(std::string_view key, std::size_t min = 0, std::size_t max = SIZE_MAX) const;
  std::vector<std::string> texts(std::string_view key, std::size_t min = 0, std::size_t max = SIZE_MAX) const;

  // Optional: null counts as missing only for `maybe…OrNull`-style callers that check `isNull` first.
  std::optional<std::string> maybeText(std::string_view key, std::size_t min = 0, std::size_t max = SIZE_MAX, bool trimmed = false) const;
  std::optional<i64> maybeInteger(std::string_view key, Range range = {}) const;
  std::optional<double> maybeNumber(std::string_view key, Range range = {}) const;
  std::optional<bool> maybeBoolean(std::string_view key) const;
  std::optional<std::string> maybeOneOf(std::string_view key, std::initializer_list<const char*> allowed) const;

  [[noreturn]] static void fail(std::string_view key, const std::string& message);

 private:
  Json owned_;
  const Json* body_;
  bool fromQuery_;
};

}  // namespace sakuya
