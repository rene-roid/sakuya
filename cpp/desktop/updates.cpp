#include "updates.hpp"

#include <cmath>

#include "core/paths.hpp"

namespace sakuya::desktop {
namespace {

constexpr i64 CHECK_EVERY_MS = 6 * 60 * 60 * 1000;
constexpr i64 FIRST_CHECK_MS = 10'000;

void save(const std::string& file, const Json& settings) { writeFileAtomic(file, dump(settings, 2) + "\n"); }

std::string firstLine(const std::string& text) { return text.substr(0, text.find('\n')); }

}  // namespace

Json readDesktopSettings(const std::string& file) {
  Json settings = {{"autoUpdate", true}};
  if (exists(file))
    if (const Json saved = Json::parse(readFile(file), nullptr, false); saved.is_object()) settings.update(saved);
  if (!settings["autoUpdate"].is_boolean()) settings["autoUpdate"] = true;
  return settings;
}

Updater::Updater(Options options) : o_(std::move(options)), settings_(readDesktopSettings(o_.settingsFile)) {
  // A version recorded as downloaded last run and now running means the install happened.
  Json justUpdated;
  if (settings_.contains("pendingVersion")) {
    if (settings_["pendingVersion"] == o_.currentVersion) justUpdated = o_.currentVersion;
    settings_.erase("pendingVersion");
    save(o_.settingsFile, settings_);
  }
  state_ = {{"status", "idle"}, {"currentVersion", o_.currentVersion}, {"version", nullptr},          {"percent", 0},
            {"error", nullptr}, {"checkedAt", nullptr},                {"justUpdated", justUpdated}, {"autoUpdate", settings_["autoUpdate"]}};

  auto& source = o_.source;
  source.installOnQuit = settings_["autoUpdate"];
  source.on.checking = [this] { set({{"status", "checking"}, {"error", nullptr}}); };
  source.on.available = [this](const std::string& version) { set({{"status", "downloading"}, {"version", version}, {"percent", 0}}); };
  source.on.notAvailable = [this] { set({{"status", "idle"}, {"version", nullptr}, {"checkedAt", nowMs()}}); };
  source.on.progress = [this](double percent) {
    if (status() == "downloading") set({{"percent", i64(std::lround(percent))}});
  };
  source.on.downloaded = [this](const std::string& version) {
    settings_["pendingVersion"] = version;
    save(o_.settingsFile, settings_);
    set({{"status", "ready"}, {"version", version}, {"percent", 100}, {"checkedAt", nowMs()}});
  };
  source.on.failed = [this](const std::string& message) {
    o_.log("[updates] " + message);
    if (status() == "installing") return installFailed(message);
    // Back to where a retry makes sense; the next periodic check tries again.
    if (status() != "ready") set({{"status", "error"}, {"error", firstLine(message)}, {"checkedAt", nowMs()}});
  };
}

void Updater::set(const Json& patch) {
  state_.update(patch);
  o_.onChange(state_);
}

void Updater::installFailed(const std::string& message) {
  set({{"status", "error"}, {"error", firstLine(message)}, {"checkedAt", nowMs()}});
  o_.afterFailedInstall();
}

void Updater::check(bool manual) {
  if (!manual && !settings_["autoUpdate"].get<bool>()) return;
  const auto now = status();
  if (now == "checking" || now == "downloading" || now == "ready" || now == "installing") return;
  o_.source.check();
}

void Updater::checkEverySixHours() {
  timer_ = o_.timers.after(CHECK_EVERY_MS, [this] {
    checkEverySixHours();
    check();
  });
}

void Updater::start() {
  stop();
  if (!settings_["autoUpdate"].get<bool>()) return;
  firstCheck_ = o_.timers.after(FIRST_CHECK_MS, [this] {
    firstCheck_ = 0;
    check();
  });
  checkEverySixHours();
}

void Updater::stop() {
  for (int* id : {&firstCheck_, &timer_}) {
    if (*id) o_.timers.cancel(*id);
    *id = 0;
  }
}

void Updater::install() {
  if (status() != "ready") return;
  set({{"status", "installing"}});
  o_.beforeInstall([this](const std::string& error) {
    if (!error.empty()) o_.log("[updates] pre-update step failed, installing anyway: " + error);
    try {
      o_.source.quitAndInstall();
    } catch (const std::exception& err) {
      o_.log(std::string("[updates] install failed: ") + err.what());
      if (status() == "installing") installFailed(err.what());
    }
  });
}

void Updater::setAutoUpdate(bool on) {
  settings_["autoUpdate"] = on;
  save(o_.settingsFile, settings_);
  o_.source.installOnQuit = on;
  set({{"autoUpdate", on}});
  start();
}

void Updater::dismissUpdated() { set({{"justUpdated", nullptr}}); }

}  // namespace sakuya::desktop
