#pragma once
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

namespace sakuya {

/**
 * sakuya.config.json: the one place Sakuya is configured. Environment variables only override it inside
 * the Docker image, where compose has to pin things the file can't know. The Vite dev server reads the
 * same file through packages/shared/src/config.ts, so what is accepted here has to stay the same there.
 */
struct Config {
  int port = 3777;
  std::string host = "127.0.0.1";
  /** Absolute, or nothing to find it: ~/.sakuya if it exists, else next to the program. */
  std::optional<std::string> dataDir;
  /** Marks the login cookie Secure. Only behind HTTPS: browsers drop those over plain HTTP. */
  bool https = false;
  int webPort = 5173;
  bool authEnabled = false;
  std::string authSecret;
  std::optional<double> cpus;
  std::optional<i64> memory;
};

struct ConfigError : std::runtime_error {
  ConfigError(const std::string& file, const std::string& message) : std::runtime_error(file + ": " + message) {}
};

using Env = std::function<std::optional<std::string>(const char*)>;

struct LoadedConfig {
  Config config;
  std::string file;
  bool docker = false;
  /** What to say when this call wrote a new file. */
  std::optional<std::string> created;
  std::vector<std::string> warnings;
};

/** `create`: write a file with the defaults (or the settings of an old .env) when there is none. */
LoadedConfig loadConfig(bool create = false, const Env& env = getEnv);

/** The folder of the checkout or of the program: where the config file is, unless SAKUYA_CONFIG names one. */
const std::string& rootDir();

/** The variables that pin the login inside Docker, so the file's auth section is ignored. */
std::vector<std::string> authPinnedByEnv(const Env& env = getEnv);
/** An env var or old .env asks for a login. `loadConfig` refuses to start when the file then turns it off. */
bool loginWantedByEnv(const Env& env = getEnv);
/** Rewrite only the "auth" section of the file, keeping every other key as it is. */
void writeAuthConfig(std::string file, bool enabled, const std::string& secret);

/** What Docker's mem_limit accepts ("2g", "512m", "1.5G") or a plain number of bytes. */
std::optional<i64> parseMemory(const Json& raw);
std::string formatBytes(double bytes);

}  // namespace sakuya
