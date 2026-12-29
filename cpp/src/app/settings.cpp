#include "app/settings.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "app/config.hpp"
#include "app/database.hpp"

namespace sakuya {

const std::vector<std::pair<const char*, const char*>> SETTING_DEFAULTS = {
    {"ai_tagging_enabled", "1"},
    // Percent. Characters get their own, much stricter one: a wrong name is worse than a missing one.
    {"confidence_threshold", "35"},
    {"confidence_threshold_character", "85"},
    {"accent_color", "#8b5cf6"},
    {"remember_mute_state", "0"},
    {"remember_volume_level", "1"},
    {"continue_where_left", "1"},
    {"thumbnail_cache_enabled", "1"},
    {"board_remember_filters", "1"},
    {"tagger_model", "wd-swinv2-tagger-v3"},
    {"downloader_concurrency", "2"},
    {"gifs_as_videos", "0"},
    {"video_transcode_enabled", "0"},
    // Engagement is recorded regardless, so the taste profile is already there the first time it's turned on.
    {"discover_enabled", "0"},
    // "classic" by default, so an update doesn't restyle anyone's install out from under them.
    {"ui_style", "classic"},
    // "1" once the one-time "pick your look" question has been answered.
    {"ui_style_chosen", "0"},
    {"dashboard_hero", "1"},
    {"backup_keep", "7"},
    // Both off until switched on: they download 195 MB and 155 MB of models and look at every file.
    {"character_detection_enabled", "0"},
    {"semantic_search_enabled", "0"},
};

static std::string defaultFor(std::string_view key) {
  for (const auto& [name, value] : SETTING_DEFAULTS)
    if (key == name) return value;
  return "";
}

/** Kept in memory: every thumbnail request reads a setting, and only setSetting writes them. */
static std::unordered_map<std::string, std::string>& stored() {
  static std::unordered_map<std::string, std::string>& all = *[] {
    auto* map = new std::unordered_map<std::string, std::string>;
    for (auto c = db().query("SELECT key, value FROM settings"); c.next();) (*map)[c.s(0)] = c.s(1);
    return map;
  }();
  return all;
}

std::string getSetting(std::string_view key) {
  const auto it = stored().find(std::string(key));
  return it == stored().end() ? defaultFor(key) : it->second;
}

void setSetting(const std::string& key, const std::string& value) {
  db().run("INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value", key, value);
  stored()[key] = value;
}

Json getAllSettings() {
  Json out = Json::object();
  for (const auto& [name, value] : SETTING_DEFAULTS) out[name] = value;
  for (auto c = db().query("SELECT key, value FROM settings"); c.next();) out[c.s(0)] = c.s(1);
  return out;
}

static bool isOn(const char* key) { return getSetting(key) == "1"; }
bool aiTaggingEnabled() { return isOn("ai_tagging_enabled"); }
bool thumbnailCacheEnabled() { return getSetting("thumbnail_cache_enabled") != "0"; }
bool gifsAsVideos() { return isOn("gifs_as_videos"); }
bool videoTranscodeEnabled() { return isOn("video_transcode_enabled"); }
bool characterDetectionEnabled() { return isOn("character_detection_enabled"); }
bool semanticSearchEnabled() { return isOn("semantic_search_enabled"); }

int downloaderConcurrency() {
  const double n = parseNumber(getSetting("downloader_concurrency")).value_or(0);
  return n > 0 ? static_cast<int>(std::min(std::floor(n), 8.0)) : 2;
}
int backupKeep() {
  const double n = parseNumber(getSetting("backup_keep")).value_or(0);
  return n >= 1 ? static_cast<int>(std::min(n, 1e9)) : 7;
}

static double threshold(const char* key) {
  const std::string raw = getSetting(key);
  auto pct = trim(raw).empty() ? std::nullopt : parseNumber(raw);
  if (!pct || !std::isfinite(*pct)) pct = parseNumber(defaultFor(key));
  return std::clamp(*pct, double(MIN_THRESHOLD), 100.0) / 100;
}
TagThresholds confidenceThresholds() { return {threshold("confidence_threshold"), threshold("confidence_threshold_character")}; }

}  // namespace sakuya
