#pragma once
#include <string>
#include <utility>
#include <vector>

#include "core/json.hpp"

namespace sakuya {

/** Every setting and its default, in the order the API lists them. */
extern const std::vector<std::pair<const char*, const char*>> SETTING_DEFAULTS;

std::string getSetting(std::string_view key);
void setSetting(const std::string& key, const std::string& value);
Json getAllSettings();

bool aiTaggingEnabled();
bool thumbnailCacheEnabled();
int downloaderConcurrency();
bool gifsAsVideos();
bool videoTranscodeEnabled();
int backupKeep();
bool characterDetectionEnabled();
bool semanticSearchEnabled();

/** Percent. Below it the tagger keeps nearly its whole vocabulary: at 0, one image got 8,116 tags. */
constexpr int MIN_THRESHOLD = 5;
/** Minimum model confidence, 0-1, per tag category. */
struct TagThresholds {
  double general;
  double character;
};
TagThresholds confidenceThresholds();

}  // namespace sakuya
