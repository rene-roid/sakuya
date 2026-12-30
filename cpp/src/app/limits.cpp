#include "app/limits.hpp"

#include <algorithm>
#include <cmath>
#include <thread>
#include <vector>

#include "app/configFile.hpp"
#include "app/launcher.hpp"
#include "core/json.hpp"
#include "core/paths.hpp"

#ifdef __linux__
#include <sched.h>
#include <unistd.h>
#endif

namespace sakuya {

Limits resolveLimits(std::optional<double> maxCpus) {
  Limits out;
  if (!maxCpus) return out;
  const int whole = std::max(1, static_cast<int>(std::floor(*maxCpus)));
  out.maxCpus = maxCpus;
  out.jobConcurrency = whole;
  // Split across the jobs that may run at once, so several transcodes can't add up to more than the budget.
  out.ffmpegThreads = std::max(1, static_cast<int>(std::floor(*maxCpus / whole)));
  out.onnxIntraOpThreads = whole;
  out.imageThreads = whole;
  return out;
}

std::string cpuLabel(double cpus) { return numberText(cpus) + (cpus == 1 ? " CPU" : " CPUs"); }

#ifdef __linux__
/** This process's cgroup and every one above it, deepest first. */
static std::vector<std::string> cgroups() {
  std::vector<std::string> out;
  if (!exists("/proc/self/cgroup")) return out;
  for (const auto& line : split(readFile("/proc/self/cgroup"), '\n')) {
    if (!startsWith(line, "0::")) continue;
    for (std::string dir = trim(line.substr(3));; dir = dirname(dir)) {
      out.push_back(joinPath("/sys/fs/cgroup", dir));
      if (dir == "/" || dir == "." || dir.empty()) break;
    }
  }
  return out;
}
static std::string readTrimmed(const std::string& path) { return exists(path) ? trim(readFile(path)) : ""; }
#endif

int availableCpus() {
  int cpus = std::max(1u, std::thread::hardware_concurrency());
#ifdef __linux__
  cpu_set_t set;
  if (!sched_getaffinity(0, sizeof set, &set)) cpus = std::max(1, CPU_COUNT(&set));
  for (const auto& dir : cgroups()) {
    // "150000 100000" is one and a half cores; "max 100000" is no limit.
    const auto parts = split(readTrimmed(joinPath(dir, "cpu.max")), ' ');
    if (parts.size() != 2) continue;
    const auto quota = parseDigits(parts[0]), period = parseDigits(parts[1]);
    if (quota && period && *period) cpus = std::min(cpus, std::max(1, int(std::ceil(double(*quota) / double(*period)))));
  }
#endif
  return cpus;
}

std::optional<double> detectCpuQuota() {
#ifdef __linux__
  const int all = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
  const int mine = availableCpus();
  if (mine < all) return mine;
#endif
  return std::nullopt;
}

std::optional<i64> detectMemoryLimit() {
  std::optional<i64> tightest;
#ifdef __linux__
  for (const auto& dir : cgroups()) {
    const auto bytes = parseDigits(readTrimmed(joinPath(dir, "memory.max")));
    if (bytes && (!tightest || *bytes < *tightest)) tightest = bytes;
  }
#elif defined(_WIN32)
  tightest = currentJobMemoryLimit();
#endif
  return tightest;
}

std::string describeLimits(const LimitsReport& r) {
  if (!r.limits.maxCpus && !r.configuredMemory && !r.enforcedMemory) return "";
  std::vector<std::string> parts;
  if (r.limits.maxCpus) {
    auto orAuto = [](const std::optional<int>& n) { return n ? std::to_string(*n) : "auto"; };
    parts.push_back(cpuLabel(*r.limits.maxCpus) + " (" + (r.cpuSource == "quota" ? "detected quota" : "config") + ") -> " +
                    std::to_string(r.limits.jobConcurrency) + " concurrent job" + (r.limits.jobConcurrency == 1 ? "" : "s") +
                    ", ffmpeg " + orAuto(r.limits.ffmpegThreads) + ", onnx " + std::to_string(r.limits.onnxIntraOpThreads) + "/" +
                    std::to_string(r.limits.onnxInterOpThreads) + ", libvips " + orAuto(r.limits.imageThreads));
  }
  // The kernel rounds a ceiling down to a page, so an enforced limit never reads as larger than asked.
  if (r.configuredMemory && (!r.enforcedMemory || *r.enforcedMemory > *r.configuredMemory)) {
    parts.push_back("memory " + formatBytes(double(*r.configuredMemory)) + " is NOT enforced" +
                    (r.enforcedMemory ? "; the actual ceiling is " + formatBytes(double(*r.enforcedMemory)) : "") +
                    ". `sakuya` applies it on Linux with systemd and on Windows; in Docker, set mem_limit");
  } else if (r.enforcedMemory) {
    parts.push_back("memory capped at " + formatBytes(double(*r.enforcedMemory)));
  }
  return "Limits: " + join(parts, "; ");
}

}  // namespace sakuya
