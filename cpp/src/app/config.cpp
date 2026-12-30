#include "app/config.hpp"

#include "core/paths.hpp"

namespace sakuya {

const std::vector<TaggerModel> TAGGER_MODELS = {
    {"wd-swinv2-tagger-v3", "WD SwinV2 v3 (default)", "SmilingWolf/wd-swinv2-tagger-v3"},
    {"wd-convnext-tagger-v3", "WD ConvNeXT v3", "SmilingWolf/wd-convnext-tagger-v3"},
    {"wd-vit-tagger-v3", "WD ViT v3", "SmilingWolf/wd-vit-tagger-v3"},
    {"wd-vit-large-tagger-v3", "WD ViT Large v3", "SmilingWolf/wd-vit-large-tagger-v3"},
    {"wd-eva02-large-tagger-v3", "WD EVA02 Large v3", "SmilingWolf/wd-eva02-large-tagger-v3"},
};

std::string modelRepoBase(const std::string& id) {
  const TaggerModel* found = &TAGGER_MODELS[0];
  for (const auto& m : TAGGER_MODELS)
    if (id == m.id) found = &m;
  return std::string("https://huggingface.co/") + found->repo + "/resolve/main";
}

#define PERSON_DETECT "https://huggingface.co/deepghs/anime_person_detection/resolve/main/person_detect_v1.3_s"
#define CCIP "https://huggingface.co/deepghs/ccip_onnx/resolve/main/ccip-caformer-24-randaug-pruned"
#define CLIP "https://huggingface.co/Xenova/clip-vit-base-patch32/resolve/main"

const std::vector<ModelFile> CHARACTER_MODEL_FILES = {
    {"detector.onnx", PERSON_DETECT "/model.onnx", 44583231},
    {"detector_threshold.json", PERSON_DETECT "/threshold.json", 48},
    {"ccip_feat.onnx", CCIP "/model_feat.onnx", 150248245},
    {"ccip_metrics.onnx", CCIP "/model_metrics.onnx", 1649},
    {"ccip_cluster.json", CCIP "/cluster.json", 370},
};
const std::vector<ModelFile> CLIP_MODEL_FILES = {
    {"vision.onnx", CLIP "/onnx/vision_model_quantized.onnx", 89117001},
    {"text.onnx", CLIP "/onnx/text_model_quantized.onnx", 64504507},
    {"vocab.json", CLIP "/vocab.json", 862328},
    {"merges.txt", CLIP "/merges.txt", 524619},
};

const std::unordered_set<std::string> IMAGE_EXTS = {".jpg", ".jpeg", ".png", ".webp", ".gif", ".avif", ".bmp", ".tiff"};
const std::unordered_set<std::string> VIDEO_EXTS = {".mp4", ".webm", ".mkv", ".mov", ".avi", ".m4v", ".ts", ".wmv"};

App& app() {
  static App& instance = *new App;
  return instance;
}

std::string installKind() {
  if (getEnv("SAKUYA_DESKTOP") == "1") return "desktop";
  return exists("/.dockerenv") ? "docker" : "source";
}

void initApp() {
  App& a = app();
  LoadedConfig loaded = loadConfig(true);
  if (loaded.created) logInfo("[sakuya] " + *loaded.created);
  for (const auto& warning : loaded.warnings) logWarn("[sakuya] " + warning);
  a.config = loaded.config;
  a.configFile = loaded.file;
  a.docker = loaded.docker;
  if (a.config.authEnabled && a.config.authSecret.empty())
    throw ConfigError(a.configFile, "auth.enabled is true but auth.secret is empty. Set a password there.");

  a.homeDataDir = joinPath(homeDir(), ".sakuya");
  const std::string server = joinPath(rootDir(), "apps", "server");
  a.localDataDir = joinPath(isDirectory(server) ? server : rootDir(), "data");
  a.dataDirPinned = a.config.dataDir ? "config" : getEnv("SAKUYA_DESKTOP") == "1" ? "desktop" : "";
  // Unless the config pins it, where the data lives is no stored setting: the settings are in the
  // database we are looking for. The folder's existence is the state.
  a.dataDir = a.config.dataDir ? *a.config.dataDir
              : exists(a.homeDataDir) || a.dataDirPinned == "desktop" ? a.homeDataDir
                                                                      : a.localDataDir;

  auto in = [&](const char* name) { return joinPath(a.dataDir, name); };
  a.dbPath = in("tbge.db");
  a.thumbsDir = in("thumbnails");
  a.transcodesDir = in("transcodes");
  a.uploadsDir = in("uploads");
  a.tempDir = in("tmp");
  const std::string models = in("models");
  a.modelPath = joinPath(models, "model.onnx");
  a.modelTagsPath = joinPath(models, "selected_tags.csv");
  a.characterModelsDir = joinPath(models, "characters");
  a.clipModelsDir = joinPath(models, "clip");
  a.characterCropsDir = in("character-crops");
  a.downloaderDir = in("downloader");
  a.downloaderBinDir = joinPath(a.downloaderDir, "bin");
  a.downloaderCookiesDir = joinPath(a.downloaderDir, "cookies");

  if (a.dataDirPinned.empty() && a.dataDir != a.localDataDir && exists(joinPath(a.localDataDir, "tbge.db")))
    logWarn("[sakuya] using " + a.dataDir + " — the database still sitting in " + a.localDataDir + " is ignored");
  for (const auto& dir : {a.dataDir, a.thumbsDir, a.transcodesDir, a.uploadsDir, a.tempDir, a.characterModelsDir, a.characterCropsDir,
                          a.clipModelsDir, a.downloaderBinDir, a.downloaderCookiesDir})
    makeDirs(dir);

  const auto quota = detectCpuQuota();
  std::optional<double> cpus = a.config.cpus;
  std::string source = cpus ? "config" : "";
  // The tighter of the two, so a container's quota sizes the pools without being repeated in the file.
  if (quota && (!cpus || *quota < *cpus)) cpus = quota, source = "quota";
  a.limits = resolveLimits(cpus);
  a.limitsReport = {a.limits, source, a.config.memory, detectMemoryLimit()};
}

}  // namespace sakuya
