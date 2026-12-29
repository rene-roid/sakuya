#include "platform.hpp"

namespace sakuya::desktop {

std::string originOf(const std::string& url) {
  const auto scheme = url.find("://");
  return scheme == std::string::npos ? "" : asciiLower(url.substr(0, url.find_first_of("/?#", scheme + 3)));
}

}  // namespace sakuya::desktop
