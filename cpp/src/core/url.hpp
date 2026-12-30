#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace sakuya {

/** `new URL(text).href` for an http or https address; nothing for any other text. */
std::optional<std::string> httpUrl(std::string_view text);

}  // namespace sakuya
