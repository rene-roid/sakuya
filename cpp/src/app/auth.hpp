#pragma once
#include <optional>
#include <string>

#include "core/http.hpp"

namespace sakuya {

/**
 * Session token: `<expiry-ms>.<hmac-sha256(expiry, password)>`. It proves the holder knew the password
 * without carrying it, expires by itself, and stops being valid when the password changes.
 */
std::string issueToken(i64 now = nowMs());
bool verifyToken(const std::string& token, i64 now = nowMs());

bool isAuthed(const Request& req);

/**
 * With login off, any page open in the browser could post to this server: a form needs no permission,
 * only an address. True for a write that comes from, or may come from, another website.
 */
bool isCrossSite(const Request& req);

void registerAuthRoutes(Router& router);

/** Read the auth section again. A file that is gone, broken or asks for a login without a password changes nothing. */
void reloadAuth();
/** Pick up a hand edit of the config file's auth section, so a forgotten password is fixed by editing it. */
void watchConfigFile();

}  // namespace sakuya
