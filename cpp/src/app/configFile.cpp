#include "app/configFile.hpp"

#include <cmath>
#include <regex>

#include "core/paths.hpp"

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sakuya {
namespace {

constexpr const char* FILE_NAME = "sakuya.config.json";

/** Setting names by section, in file order. */
const std::vector<std::pair<std::string, std::vector<std::string>>> SECTIONS = {
    {"server", {"port", "host", "dataDir", "https"}}, {"web", {"port"}}, {"auth", {"enabled", "secret"}}, {"limits", {"cpus", "memory"}}};

using Names = std::vector<std::pair<const char*, const char*>>;
const Names DOCKER_OVERRIDES = {{"SAKUYA_PORT", "server.port"},         {"SAKUYA_HOST", "server.host"},
                                {"SAKUYA_DATA_DIR", "server.dataDir"},  {"SAKUYA_HTTPS", "server.https"},
                                {"SAKUYA_AUTH_ENABLED", "auth.enabled"}, {"SAKUYA_AUTH_SECRET", "auth.secret"},
                                {"SAKUYA_MAX_CPUS", "limits.cpus"},     {"SAKUYA_MAX_MEMORY", "limits.memory"}};
/** Names from before the config file, recognised only to move them into a new file and to warn when set. */
const Names LEGACY_ENV = {{"PORT", "server.port"},           {"SAKUYA_HOST", "server.host"},
                          {"SAKUYA_DATA_DIR", "server.dataDir"}, {"SAKUYA_HTTPS", "server.https"},
                          {"AUTH_ENABLED", "auth.enabled"},  {"AUTH_SECRET", "auth.secret"},
                          {"SAKUYA_MAX_CPUS", "limits.cpus"}, {"SAKUYA_MAX_MEMORY", "limits.memory"}};
const std::vector<const char*> RETIRED_ENV = {"SAKUYA_HARD_LIMIT", "SAKUYA_JOB_CONCURRENCY", "SAKUYA_FFMPEG_THREADS",
                                              "SAKUYA_ONNX_THREADS", "SAKUYA_SHARP_CONCURRENCY"};

std::optional<std::string> isSet(const Env& env, const char* name) {
  auto value = env(name);
  return value && !value->empty() ? value : std::nullopt;
}

/** true/false, 1/0 or yes/no in any case; anything else passes through for the checks to refuse. */
Json envBool(const std::string& raw) {
  const std::string value = asciiLower(trim(raw));
  if (value == "true" || value == "1" || value == "yes") return true;
  if (value == "false" || value == "0" || value == "no") return false;
  return raw;
}

/** The JSON value the file would hold. */
Json envValue(const std::string& setting, const std::string& raw) {
  if (setting == "server.port") {
    const auto n = parseDigits(trim(raw));
    return n ? Json(*n) : Json(raw);
  }
  if (setting == "server.https" || setting == "auth.enabled") return envBool(raw);
  if (setting == "limits.cpus") {
    const auto n = parseNumber(raw);
    return !trim(raw).empty() && n && std::isfinite(*n) ? Json(*n) : Json(raw);
  }
  return raw;
}

void setPath(Json& target, const std::string& setting, Json value) {
  const auto dot = setting.find('.');
  target[setting.substr(0, dot)][setting.substr(dot + 1)] = std::move(value);
}

Json parseJson(std::string text) {
  // Notepad and PowerShell put a byte order mark in front, which JSON has no place for.
  if (startsWith(text, "\xEF\xBB\xBF")) text.erase(0, 3);
  return Json::parse(text);
}

/** Checks everything and fills in defaults. A malformed value is an error: a typo that fell back to the
 *  default would look exactly like a setting that works. */
Config parseConfig(const Json& raw, const std::string& file, const std::string& baseDir, std::vector<std::string>& warnings) {
  if (!raw.is_object()) throw ConfigError(file, "must contain a JSON object");
  for (auto it = raw.begin(); it != raw.end(); ++it) {
    const auto section = std::find_if(SECTIONS.begin(), SECTIONS.end(), [&](const auto& s) { return s.first == it.key(); });
    if (section == SECTIONS.end()) {
      if (it.key() != "$schema") warnings.push_back("unknown setting \"" + it.key() + "\" in " + file + " is ignored");
      continue;
    }
    if (!it.value().is_object()) throw ConfigError(file, "\"" + it.key() + "\" must be an object");
    for (auto key = it.value().begin(); key != it.value().end(); ++key)
      if (std::find(section->second.begin(), section->second.end(), key.key()) == section->second.end())
        warnings.push_back("unknown setting \"" + it.key() + "." + key.key() + "\" in " + file + " is ignored");
  }
  auto value = [&](const char* section, const char* key) -> const Json* {
    const auto s = raw.find(section);
    if (s == raw.end()) return nullptr;
    const auto v = s->find(key);
    return v == s->end() ? nullptr : &*v;
  };
  auto port = [&](const char* section, int fallback) {
    const Json* v = value(section, "port");
    if (!v) return fallback;
    const double n = v->is_number() ? v->get<double>() : 0;
    if (n != std::floor(n) || n < 1 || n > 65535)
      throw ConfigError(file, "\"" + std::string(section) + ".port\" must be a port number (1-65535)");
    return static_cast<int>(n);
  };
  auto boolean = [&](const char* section, const char* key) {
    const Json* v = value(section, key);
    if (v && !v->is_boolean()) throw ConfigError(file, "\"" + std::string(section) + "." + key + "\" must be true or false");
    return v && v->get<bool>();
  };
  auto text = [&](const char* section, const char* key, const char* fallback) -> std::string {
    const Json* v = value(section, key);
    if (v && !v->is_string()) throw ConfigError(file, "\"" + std::string(section) + "." + key + "\" must be a string");
    return v ? v->get<std::string>() : fallback;
  };

  Config c;
  c.host = trim(text("server", "host", "127.0.0.1"));
  if (c.host.empty()) throw ConfigError(file, "\"server.host\" must not be empty");
  if (const Json* v = value("server", "dataDir"); v && !v->is_null()) {
    if (!v->is_string() || trim(v->get<std::string>()).empty())
      throw ConfigError(file, "\"server.dataDir\" must be a path, or null to autodetect");
    // Relative to the config file, not to wherever the program happened to start.
    c.dataDir = resolvePath(trim(v->get<std::string>()), baseDir);
  }
  if (const Json* v = value("limits", "cpus"); v && !v->is_null()) {
    if (!v->is_number() || v->get<double>() <= 0)
      throw ConfigError(file, "\"limits.cpus\" must be a positive number of cores (e.g. 2 or 1.5), or null");
    c.cpus = v->get<double>();
  }
  if (const Json* v = value("limits", "memory"); v && !v->is_null()) {
    c.memory = parseMemory(*v);
    if (!c.memory) throw ConfigError(file, "\"limits.memory\" must be a size like \"2g\" or \"512m\", or null");
  }
  c.port = port("server", 3777);
  c.https = boolean("server", "https");
  c.webPort = port("web", 5173);
  c.authEnabled = boolean("auth", "enabled");
  c.authSecret = text("auth", "secret", "");
  return c;
}

/** KEY=value lines, as data only. */
std::map<std::string, std::string> readDotenv(const std::string& file) {
  std::map<std::string, std::string> out;
  if (!exists(file)) return out;
  static const std::regex LINE(R"(^\s*(?:export\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*?)\s*$)");
  for (auto line : split(readFile(file), '\n')) {
    std::smatch m;
    if (!std::regex_match(line, m, LINE)) continue;
    std::string v = m[2];
    if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) v = v.substr(1, v.size() - 2);
    out[m[1]] = v;
  }
  return out;
}

/**
 * Start a first file from whatever the old setup had, so upgrading keeps the port, the data folder and,
 * above all, a login that was switched on. Later sources win.
 */
Json legacySeed(const std::string& dir, const Env& env, std::vector<std::string>& sources) {
  Json values = Json::object();
  const auto root = readDotenv(joinPath(dir, ".env"));
  const std::string serverEnv = joinPath("apps", "server", ".env");
  const auto server = readDotenv(joinPath(dir, serverEnv));
  auto from = [](const auto& map) {
    return [&map](const char* name) { return map.contains(name) ? std::optional(map.at(name)) : std::nullopt; };
  };
  const std::vector<std::pair<std::string, Env>> layers = {{".env", from(root)}, {serverEnv, from(server)}, {"environment", env}};
  for (const auto& [label, layer] : layers) {
    bool used = false;
    for (const auto& [name, setting] : LEGACY_ENV)
      if (const auto raw = isSet(layer, name)) {
        setPath(values, setting, envValue(setting, *raw));
        used = true;
      }
    if (used) sources.push_back(label);
  }
  return values;
}

std::string initialFile(const Json& seed) {
  Json content = {{"$schema", "./packages/shared/sakuya.config.schema.json"},
                  {"server", {{"port", 3777}, {"host", "127.0.0.1"}, {"dataDir", nullptr}, {"https", false}}},
                  {"web", {{"port", 5173}}},
                  {"auth", {{"enabled", false}, {"secret", ""}}},
                  {"limits", {{"cpus", nullptr}, {"memory", nullptr}}}};
  for (auto section = seed.begin(); section != seed.end(); ++section)
    for (auto key = section->begin(); key != section->end(); ++key) content[section.key()][key.key()] = key.value();
  return dump(content, 2) + "\n";
}

/** Readable by its owner only: the login password goes in here. False when the file already exists. */
bool createPrivate(const std::string& file, const std::string& text) {
#ifdef _WIN32
  if (exists(file)) return false;
  writeFile(file, text);
  return true;
#else
  const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    if (errno == EEXIST) return false;
    throw std::filesystem::filesystem_error("could not create", P(file), std::error_code(errno, std::generic_category()));
  }
  const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  ::close(fd);
  if (!ok) throw std::runtime_error("could not write " + file);
  return true;
#endif
}

bool writableDir(const std::string& dir) {
#ifdef _WIN32
  const std::string probe = joinPath(dir, ".sakuya-" + toHex(randomBytes(4)));
  try {
    writeFile(probe, "");
  } catch (const std::exception&) {
    return false;
  }
  removeAll(probe);
  return true;
#else
  return access(dir.c_str(), W_OK) == 0;
#endif
}

std::string userConfigDir() {
#ifdef _WIN32
  return joinPath(getEnv("APPDATA").value_or(joinPath(homeDir(), "AppData", "Roaming")), "Sakuya");
#elif defined(__APPLE__)
  return joinPath(homeDir(), "Library", "Application Support", "Sakuya");
#else
  return joinPath(isSet(getEnv, "XDG_CONFIG_HOME").value_or(joinPath(homeDir(), ".config")), "sakuya");
#endif
}

}  // namespace

std::optional<i64> parseMemory(const Json& raw) {
  if (raw.is_number()) {
    const double n = raw.get<double>();
    return std::isfinite(n) && n > 0 ? std::optional(static_cast<i64>(n)) : std::nullopt;
  }
  if (!raw.is_string()) return std::nullopt;
  static const std::regex SIZE(R"(^\s*(\d+(?:\.\d+)?)\s*([kmgt]?)b?\s*$)", std::regex::icase);
  std::smatch m;
  const std::string text = raw.get<std::string>();
  if (!std::regex_match(text, m, SIZE)) return std::nullopt;
  const double value = parseNumber(m[1].str()).value_or(0);
  if (value <= 0) return std::nullopt;
  const std::string unit = asciiLower(m[2].str());
  return static_cast<i64>(value * std::pow(1024, unit.empty() ? 0 : std::string("kmgt").find(unit) + 1));
}

std::string formatBytes(double bytes) {
  char buf[48];
  if (bytes >= 1073741824.0) std::snprintf(buf, sizeof buf, "%.1f GiB", bytes / 1073741824.0);
  else std::snprintf(buf, sizeof buf, "%.0f MiB", std::round(bytes / 1048576.0));
  return buf;
}

const std::string& rootDir() {
  static const std::string root = [] {
    const std::string here = dirname(executablePath());
    // A checkout has the program somewhere under it, in cpp/build.
    for (std::string dir = here;; dir = dirname(dir)) {
      if (exists(joinPath(dir, FILE_NAME)) || exists(joinPath(dir, "packages", "shared", "sakuya.config.schema.json"))) return dir;
      if (dirname(dir) == dir) break;
    }
    // A portable copy keeps its settings beside the program. An installed one can't write there.
    if (writableDir(here)) return here;
    // The desktop app's, so that the server of the same package asks for the same password.
    const std::string shared = joinPath(homeDir(), ".sakuya");
    return exists(joinPath(shared, FILE_NAME)) ? shared : userConfigDir();
  }();
  return root;
}

LoadedConfig loadConfig(bool create, const Env& env) {
  LoadedConfig loaded;
  const auto named = isSet(env, "SAKUYA_CONFIG");
  loaded.file = named ? resolvePath(*named) : joinPath(rootDir(), FILE_NAME);
  loaded.docker = env("SAKUYA_DOCKER") == "1";
  const std::string& file = loaded.file;
  const std::string dir = dirname(file);

  std::optional<std::string> text;
  if (exists(file)) text = readFile(file);
  if (!text && create && !loaded.docker) {
    std::vector<std::string> sources;
    const std::string initial = initialFile(legacySeed(dir, env, sources));
    makeDirs(dir);
    // The server and Vite start together; whoever comes second reads the other's file.
    if (createPrivate(file, initial)) {
      text = initial;
      loaded.created = sources.empty() ? "Created " + file + " with the defaults. Edit it to configure Sakuya."
                                       : "Created " + file + " from your old settings (" + join(sources, ", ") +
                                             "). Those are no longer read — edit this file instead, and delete any .env files.";
    } else {
      text = readFile(file);
    }
  }

  Json raw = Json::object();
  if (text) {
    try {
      raw = parseJson(*text);
    } catch (const Json::exception& err) {
      throw ConfigError(file, "is not valid JSON (" + std::string(err.what()) + ")");
    }
  }
  Config& config = loaded.config;
  config = parseConfig(raw, file, dir, loaded.warnings);

  if (loaded.docker) {
    Json merged = raw;
    bool any = false;
    for (const auto& [name, setting] : DOCKER_OVERRIDES)
      if (const auto value = isSet(env, name)) {
        setPath(merged, setting, envValue(setting, *value));
        any = true;
      }
    std::vector<std::string> repeated;
    if (any) config = parseConfig(merged, file + " + environment overrides", dir, repeated);
  } else {
    std::vector<std::string> ignored;
    for (const Names* names : {&LEGACY_ENV, &DOCKER_OVERRIDES})
      for (const auto& [name, setting] : *names)
        if (isSet(env, name) && std::find(ignored.begin(), ignored.end(), name) == ignored.end()) ignored.push_back(name);
    if (!ignored.empty())
      loaded.warnings.push_back("ignoring " + join(ignored, ", ") +
                                " from the environment — outside Docker, settings are only read from " + file);
  }
  std::vector<std::string> retired;
  for (const char* name : RETIRED_ENV)
    if (isSet(env, name)) retired.push_back(name);
  if (!retired.empty())
    loaded.warnings.push_back(join(retired, ", ") + " no longer exist; limits.cpus in " + file + " derives all of them");

  // The one ignored variable that must not just be a warning: someone who turned login on the old way
  // would otherwise upgrade into a server that is silently open.
  if (loginWantedByEnv(env) && !config.authEnabled)
    throw ConfigError(file,
                      std::string("login is enabled in your environment or .env (AUTH_ENABLED=true) but \"auth.enabled\" is false here. "
                                  "Environment variables are no longer read") +
                          (loaded.docker ? " under their old names — use SAKUYA_AUTH_ENABLED / SAKUYA_AUTH_SECRET."
                                         : "; set auth.enabled and auth.secret in this file."));
  if (!config.authEnabled) {
    if (!config.authSecret.empty())
      loaded.warnings.push_back("auth.secret is set in " + file + " but auth.enabled is false: no password is asked");
    // The image has to bind every interface, so there it says nothing about who can reach it.
    if (!loaded.docker && config.host != "127.0.0.1" && config.host != "::1" && config.host != "localhost")
      loaded.warnings.push_back("server.host is " + config.host +
                                " and login is off: anyone on your network can see and delete everything");
  }
  return loaded;
}

std::vector<std::string> authPinnedByEnv(const Env& env) {
  std::vector<std::string> out;
  if (env("SAKUYA_DOCKER") != "1") return out;
  for (const char* name : {"SAKUYA_AUTH_ENABLED", "SAKUYA_AUTH_SECRET"})
    if (isSet(env, name)) out.push_back(name);
  return out;
}

bool loginWantedByEnv(const Env& env) {
  auto on = [&](const char* name) { return envBool(env(name).value_or("")) == Json(true); };
  return on("AUTH_ENABLED") || (env("SAKUYA_DOCKER") != "1" && on("SAKUYA_AUTH_ENABLED"));
}

void writeAuthConfig(std::string file, bool enabled, const std::string& secret) {
  Json raw = Json::object();
  if (exists(file)) {
    const std::string text = readFile(file);
    // The file a link points at, or the rename below would replace the link.
    file = S(std::filesystem::canonical(P(file)));
    try {
      raw = parseJson(text);
    } catch (const Json::exception& err) {
      // Never clobber a file someone is halfway through editing.
      throw ConfigError(file, "is not valid JSON (" + std::string(err.what()) + "); fix it before changing the password");
    }
    if (!raw.is_object()) throw ConfigError(file, "must contain a JSON object");
  }
  if (!raw["auth"].is_object()) raw["auth"] = Json::object();
  raw["auth"]["enabled"] = enabled;
  raw["auth"]["secret"] = secret;
  const std::string text = dump(raw, 2) + "\n";
  const std::string tmp = file + "." + toHex(randomBytes(4)) + ".tmp";
  try {
    createPrivate(tmp, text);
#ifndef _WIN32
    if (const auto old = statFile(file)) chmod(tmp.c_str(), mode_t(old->mode & (secret.empty() ? 0777 : 0600)));
#endif
    renameFile(tmp, file);
  } catch (const std::exception&) {
    removeAll(tmp);
    // A single file mounted by Docker can't be renamed over, and a folder we can't create files in can
    // still hold a writable file. Throws when that fails as well.
    writeFile(file, text);
  }
}

}  // namespace sakuya
