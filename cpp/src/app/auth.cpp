#include "app/auth.hpp"

#include <unordered_map>

#include "app/config.hpp"
#include "core/crypto.hpp"
#include "core/events.hpp"
#include "core/paths.hpp"
#include "core/unicode.hpp"

#ifdef _WIN32
#include <io.h>
#define access _access
#define W_OK 2
#else
#include <unistd.h>
#endif

namespace sakuya {
namespace {

constexpr const char* COOKIE = "sakuya_auth";
constexpr i64 SESSION_MS = 1000LL * 60 * 60 * 24 * 30;
constexpr std::size_t MAX_PASSWORD_LENGTH = 256;

std::string sign(const std::string& expiry) { return hmacSha256Hex(app().config.authSecret, expiry); }

/** A cookie and not a header: pictures, video and event streams are plain browser requests, which can't carry one. */
std::string authCookie(const Request& req) {
  for (const auto& part : split(req.header("Cookie"), ';')) {
    const std::string pair = trim(part);
    const auto eq = pair.find('=');
    if (eq != std::string::npos && pair.substr(0, eq) == COOKIE) return pair.substr(eq + 1);
  }
  return "";
}

void setAuthCookie(Response& res) {
  // Not Secure unless the config says HTTPS: over plain HTTP, as on a home network, it would be dropped.
  res.header("Set-Cookie", std::string(COOKIE) + "=" + issueToken() + "; Max-Age=" + std::to_string(SESSION_MS / 1000) +
                               "; Path=/; HttpOnly" + (app().config.https ? "; Secure" : "") + "; SameSite=Lax");
}
void clearAuthCookie(Response& res) {
  res.header("Set-Cookie", std::string(COOKIE) + "=; Path=/; Expires=Thu, 01 Jan 1970 00:00:00 GMT");
}

/** At most 5 failures per address in 10 minutes. */
class Attempts {
 public:
  /** True when this address is out of tries; the answer is then already written. */
  bool refuse(const Request& req, Response& res) {
    const i64 now = nowMs();
    std::erase_if(all_, [&](const auto& entry) { return entry.second.until <= now; });
    const auto it = all_.find(req.ip());
    const int used = it == all_.end() ? 0 : it->second.failures;
    const i64 left = (it == all_.end() ? WINDOW_MS : it->second.until - now + 999) / 1000;
    res.header("RateLimit-Policy", std::to_string(LIMIT) + ";w=" + std::to_string(WINDOW_MS / 1000));
    res.header("RateLimit-Limit", std::to_string(LIMIT));
    res.header("RateLimit-Remaining", std::to_string(std::max(0, LIMIT - used - 1)));
    res.header("RateLimit-Reset", std::to_string(left));
    if (used < LIMIT) return false;
    res.header("Retry-After", std::to_string(left));
    res.error(429, "Too many attempts, please try again later");
    return true;
  }
  void failed(const Request& req) {
    auto& entry = all_[req.ip()];
    if (!entry.failures++) entry.until = nowMs() + WINDOW_MS;
  }

 private:
  static constexpr int LIMIT = 5;
  static constexpr i64 WINDOW_MS = 10 * 60 * 1000;
  struct Entry {
    int failures = 0;
    i64 until = 0;
  };
  std::unordered_map<std::string, Entry> all_;
};

std::string textField(Request& req, const char* key) {
  const Json& body = req.body();
  const auto it = body.is_object() ? body.find(key) : body.end();
  return body.is_object() && it != body.end() && it->is_string() ? it->get<std::string>() : "";
}

/** Why the password can't be changed from the app here, or nothing when it can. */
std::optional<std::string> lockedReason() {
  if (const auto pinned = authPinnedByEnv(); !pinned.empty())
    return "Set by " + join(pinned, " and ") + " in your Docker environment. Change it there and recreate the container.";
  if (access(app().configFile.c_str(), W_OK) == 0) return std::nullopt;
  return app().docker ? "Docker mounts sakuya.config.json read-only. Drop read_only from its volume in docker-compose.yml, or edit the "
                        "file on the host and restart the container."
                      : app().configFile + " is read-only for the user running Sakuya.";
}

Json authSettings() {
  return {{"enabled", app().config.authEnabled},
          {"configFile", app().configFile},
          {"docker", app().docker},
          {"lockedReason", orNull(lockedReason())}};
}

Attempts loginAttempts;
Attempts passwordAttempts;

/**
 * Being signed in isn't enough to change the login: a session left open on a shared screen shouldn't let
 * whoever sits down lock the owner out. With login off there is nothing to check.
 */
void checkChange(Request& req) {
  if (const auto locked = lockedReason()) throw HttpError(409, *locked);
  if (!app().config.authEnabled) return;
  const std::string current = textField(req, "current");
  if (current.empty() || !timingSafeEqual(current, app().config.authSecret)) {
    // Only wrong passwords count: changing it twice in a row isn't guessing.
    passwordAttempts.failed(req);
    throw HttpError(403, "Current password is wrong");
  }
}

void save(bool enabled, const std::string& secret) {
  try {
    writeAuthConfig(app().configFile, enabled, secret);
  } catch (const std::exception& err) {
    throw HttpError(500, "Could not save the config file: " + std::string(err.what()));
  }
  app().config.authEnabled = enabled;
  app().config.authSecret = secret;
}

/** Keeps the login as it is when the file doesn't parse (someone mid-edit) or turns it on with no password. */
void reloadAuth() {
  App& a = app();
  // Gone, or an editor caught between its two steps: an absent file reads as the defaults, login off.
  if (!exists(a.configFile)) return;
  Config next;
  try {
    next = loadConfig().config;
  } catch (const std::exception& err) {
    logWarn("[sakuya] " + std::string(err.what()) + " — keeping the current login");
    return;
  }
  if (next.authEnabled == a.config.authEnabled && next.authSecret == a.config.authSecret) return;
  if (next.authEnabled && next.authSecret.empty()) {
    logWarn("[sakuya] auth.enabled is true but auth.secret is empty in " + a.configFile + " — keeping the current login");
    return;
  }
  a.config.authEnabled = next.authEnabled;
  a.config.authSecret = next.authSecret;
  logInfo(std::string("[sakuya] login ") + (next.authEnabled ? "password updated" : "turned off") + " from " + a.configFile);
}

}  // namespace

std::string issueToken(i64 now) {
  const std::string expiry = std::to_string(now + SESSION_MS);
  return expiry + "." + sign(expiry);
}

bool verifyToken(const std::string& token, i64 now) {
  const auto dot = token.find('.');
  if (dot == std::string::npos) return false;
  const auto expiry = parseDigits(token.substr(0, dot));
  // The signature first: an answer about the expiry alone would let someone probe for valid ones.
  return expiry && timingSafeEqual(token.substr(dot + 1), sign(std::to_string(*expiry))) && *expiry > now;
}

bool isAuthed(const Request& req) {
  if (!app().config.authEnabled) return true;
  if (verifyToken(authCookie(req))) return true;
  // The desktop app talks to its own server from outside the page, where there is no login cookie.
  static const auto expected = getEnv("SAKUYA_DESKTOP_TOKEN");
  return expected && !expected->empty() && timingSafeEqual(req.header("X-Sakuya-Desktop-Token"), *expected);
}

bool isCrossSite(const Request& req) {
  // On https and localhost browsers say where a request comes from. "same-site" is another port or
  // subdomain, so another app on this machine. For that, and where they only send an Origin, which a proxy
  // can make impossible to compare, the request must carry something another page has to ask permission
  // for: JSON, or the header the web app sends. Clients that aren't browsers send neither.
  const std::string site = req.header("Sec-Fetch-Site");
  if (site == "cross-site") return true;
  const bool elsewhere = site.empty() ? !req.header("Origin").empty() : site == "same-site";
  return elsewhere && req.header("X-Sakuya").empty() && !startsWith(req.header("Content-Type"), "application/json");
}

void registerAuthRoutes(Router& router) {
  constexpr RouteOptions OPEN{.open = true};

  router.get("/api/auth/status", [](Request& req, Response& res) {
    res.json({{"enabled", app().config.authEnabled}, {"unlocked", isAuthed(req)}});
  }, OPEN);

  router.post("/api/auth/login", [](Request& req, Response& res) {
    if (loginAttempts.refuse(req, res)) return;
    if (!app().config.authEnabled) return res.json({{"ok", true}});
    const std::string secret = textField(req, "secret");
    if (secret.empty() || !timingSafeEqual(secret, app().config.authSecret)) {
      loginAttempts.failed(req);
      return res.error(401, "Invalid password");
    }
    setAuthCookie(res);
    res.json({{"ok", true}});
  }, OPEN);

  router.post("/api/auth/logout", [](Request&, Response& res) {
    clearAuthCookie(res);
    res.json({{"ok", true}});
  }, OPEN);

  router.get("/api/auth/settings", [](Request&, Response& res) { res.json(authSettings()); });

  // Set a new password, turning login on if it was off. Signs every other session out.
  router.post("/api/auth/password", [](Request& req, Response& res) {
    if (passwordAttempts.refuse(req, res)) return;
    const std::string next = textField(req, "next");
    if (trim(next).empty()) return res.error(400, "Enter a new password");
    if (jsLength(next) > MAX_PASSWORD_LENGTH) return res.error(400, "Use at most " + std::to_string(MAX_PASSWORD_LENGTH) + " characters");
    checkChange(req);
    save(true, next);
    // The old cookie was signed with the old password; this one keeps the person who changed it in.
    setAuthCookie(res);
    res.json(authSettings());
  });

  router.post("/api/auth/disable", [](Request& req, Response& res) {
    if (passwordAttempts.refuse(req, res)) return;
    if (!app().config.authEnabled) return res.json(authSettings());
    if (loginWantedByEnv())
      return res.error(409,
                       "AUTH_ENABLED=true is still set in your environment or in an old .env, and with it Sakuya refuses to start "
                       "without a login. Remove it, restart Sakuya, and turn login off then.");
    checkChange(req);
    // Cleared rather than kept: no reason to leave the password in the file once it's unused.
    save(false, "");
    res.json(authSettings());
  });
}

void watchConfigFile() {
  // Asking for the date and not watching the file: editors save by replacing it, which a watch misses.
  auto stamp = [] {
    const auto stat = statFile(app().configFile);
    return stat ? std::pair(stat->mtimeMs, stat->inode) : std::pair<i64, u64>(0, 0);
  };
  setRepeating(2000, [stamp, last = stamp()]() mutable {
    if (const auto now = stamp(); now != last) {
      last = now;
      reloadAuth();
    }
  });
}

}  // namespace sakuya
