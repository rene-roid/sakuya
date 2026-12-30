#pragma once
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace sakuya {

/** Keeps keys in the order they were added, like a JavaScript object. */
using Json = nlohmann::ordered_json;

/**
 * JSON.stringify: a whole double prints without a fraction ("5", not "5.0") and NaN is null. `indent` 2
 * matches JSON.stringify(value, null, 2). Bytes that aren't valid UTF-8 become U+FFFD.
 */
std::string dump(const Json& value, int indent = 0);
void dumpTo(std::string& out, const Json& value);
/** The same number format, for building text by hand. */
std::string numberText(double value);

/**
 * A value that is already text; `dump` puts it in as it is, and nothing else can be read from it. For long
 * lists of rows: as objects they cost dozens of allocations each, only to be written out and thrown away.
 */
Json written(std::string_view text);
void writeText(std::string& out, std::string_view value);
void writeInteger(std::string& out, std::int64_t value);
void writeNumber(std::string& out, double value);

template <class T>
Json orNull(const std::optional<T>& value) {
  return value ? Json(*value) : Json(nullptr);
}

}  // namespace sakuya
