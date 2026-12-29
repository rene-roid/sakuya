#pragma once
#include <string>
#include <unordered_set>
#include <vector>

#include "app/configFile.hpp"
#include "app/limits.hpp"

namespace sakuya {

/** Everything decided once at startup. Filled by `initApp`, before anything else runs. */
struct App {
  Config config;
  std::string configFile;
  bool docker = false;
  Limits limits;
  LimitsReport limitsReport;

  std::string homeDataDir;
  std::string localDataDir;
  /** Why the data folder can't be moved from the app: "config", "desktop", or "". */
  std::string dataDirPinned;

  std::string dataDir, dbPath, thumbsDir, transcodesDir, uploadsDir, tempDir;
  std::string modelPath, modelTagsPath, characterModelsDir, characterCropsDir, clipModelsDir;
  std::string downloaderDir, downloaderBinDir, downloaderCookiesDir;
};

App& app();

/** Reads the config file and works out the folders. Throws ConfigError. */
void initApp();

struct TaggerModel {
  const char* id;
  const char* label;
  const char* repo;
};
/** Curated WD v3 taggers: the same 448 px input and tag list format, so any of them drops in. */
extern const std::vector<TaggerModel> TAGGER_MODELS;
std::string modelRepoBase(const std::string& id);

struct ModelFile {
  const char* file;
  const char* url;
  i64 approxBytes;
};
/** YOLOv8 anime person detector (MIT) and CCIP (OpenRAIL). Downloaded on request, never bundled. */
extern const std::vector<ModelFile> CHARACTER_MODEL_FILES;
/** Search by description: OpenAI CLIP ViT-B/32 (MIT), the int8 export by Xenova. */
extern const std::vector<ModelFile> CLIP_MODEL_FILES;
constexpr const char* CLIP_MODEL_ID = "clip-vit-b32-q8";

extern const std::unordered_set<std::string> IMAGE_EXTS;
extern const std::unordered_set<std::string> VIDEO_EXTS;

/** "desktop", "docker" or "source": how this copy was installed, which decides how it updates. */
std::string installKind();

}  // namespace sakuya
