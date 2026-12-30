#include "core/url.hpp"

#include <glib.h>

#include <cstring>

#include "core/unicode.hpp"
#include "core/util.hpp"

namespace sakuya {

/** Percent-encode controls, everything beyond ASCII and the characters in `also`. */
static std::string encode(std::string_view s, const char* also) {
  std::string out;
  for (const char c : s) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte > 32 && byte < 127 && !std::strchr(also, c)) {
      out += c;
    } else {
      out += '%';
      out += "0123456789ABCDEF"[byte >> 4];
      out += "0123456789ABCDEF"[byte & 15];
    }
  }
  return out;
}

static std::string encodePath(std::string_view path) {
  std::vector<std::string> parts;
  const auto segments = split(replaceAll(std::string(path), "\\", "/"), '/');
  for (std::size_t i = 0; i < segments.size(); i++) {
    const std::string dots = replaceAll(asciiLower(segments[i]), "%2e", ".");
    const bool up = dots == "..";
    if (up && !parts.empty()) parts.pop_back();
    if (!up && dots != ".") parts.push_back(encode(segments[i], "\"#<>?^`{}"));
    else if (i + 1 == segments.size()) parts.emplace_back();
  }
  return "/" + join(parts, "/");
}

std::optional<std::string> httpUrl(std::string_view text) {
  std::string url;
  for (const char c : trim(validUtf8(text)))
    if (c != '\t' && c != '\n' && c != '\r') url += c;
  const auto colon = url.find(':');
  if (colon == std::string::npos) return std::nullopt;
  const std::string scheme = asciiLower(url.substr(0, colon));
  if (scheme != "http" && scheme != "https") return std::nullopt;

  std::string_view rest = std::string_view(url).substr(colon + 1);
  while (!rest.empty() && (rest[0] == '/' || rest[0] == '\\')) rest.remove_prefix(1);
  const auto end = std::min(rest.find_first_of("/\\?#"), rest.size());
  std::string_view host = rest.substr(0, end);
  rest.remove_prefix(end);
  std::string user;
  if (const auto at = host.rfind('@'); at != std::string_view::npos) {
    user = encode(host.substr(0, at), "\"#<>?^`{}/;=@[\\]|") + "@";
    host.remove_prefix(at + 1);
  }
  std::string port;
  if (const auto at = host.rfind(':'); at != std::string_view::npos && host.find(']', at) == std::string_view::npos) {
    if (at + 1 < host.size()) {
      const auto number = parseDigits(host.substr(at + 1));
      if (!number || *number > 65535) return std::nullopt;
      if (*number != (scheme == "http" ? 80 : 443)) port = ":" + std::to_string(*number);
    }
    host = host.substr(0, at);
  }
  std::string name = toLower(host);
  if (g_hostname_is_non_ascii(name.c_str())) {
    char* ascii = g_hostname_to_ascii(name.c_str());
    if (!ascii) return std::nullopt;
    name = ascii;
    g_free(ascii);
  }
  const bool ip6 = startsWith(name, "[") && endsWith(name, "]");
  if (name.empty() || name.find_first_of(ip6 ? " #%/<>?@\\^|" : " #%/:<>?@[\\]^|") != std::string::npos) return std::nullopt;

  std::string fragment, query;
  if (const auto at = rest.find('#'); at != std::string_view::npos) {
    fragment = "#" + encode(rest.substr(at + 1), "\"<>`");
    rest = rest.substr(0, at);
  }
  if (const auto at = rest.find('?'); at != std::string_view::npos) {
    query = "?" + encode(rest.substr(at + 1), "\"#<>'");
    rest = rest.substr(0, at);
  }
  if (!rest.empty()) rest.remove_prefix(1);
  return scheme + "://" + user + name + port + encodePath(rest) + query + fragment;
}

}  // namespace sakuya
