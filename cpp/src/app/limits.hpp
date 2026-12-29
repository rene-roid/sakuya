#pragma once
#include <optional>
#include <string>

#include "core/util.hpp"

namespace sakuya {

/**
 * How many jobs run at once and how many threads each library under them may start. This is what the app
 * asks for; the hard ceiling (systemd scope, job object, Docker's cpus / mem_limit) is set from outside.
 * Both are needed: libvips, x264 and onnxruntime size their pools from the cores they can see, and would
 * then fight over the share they actually get.
 */
struct Limits {
  std::optional<double> maxCpus;
  int jobConcurrency = 2;
  /** Nothing lets ffmpeg pick: one per core. */
  std::optional<int> ffmpegThreads;
  int onnxIntraOpThreads = 2;
  int onnxInterOpThreads = 1;
  std::optional<int> imageThreads;
};

struct LimitsReport {
  Limits limits;
  /** "config" or "quota". */
  std::string cpuSource;
  std::optional<i64> configuredMemory;
  /** The ceiling the system really enforces, when one could be found. */
  std::optional<i64> enforcedMemory;
};

Limits resolveLimits(std::optional<double> maxCpus);
std::string cpuLabel(double cpus);
/** The cores this process may use, when that is fewer than the machine has. */
std::optional<double> detectCpuQuota();
/** Cores this process may use. */
int availableCpus();
/** The tightest cgroup v2 memory.max from this process up. Linux only. */
std::optional<i64> detectMemoryLimit();
/** One line for the log, or "" when nothing is set or found. Says what is enforced, not what was asked for. */
std::string describeLimits(const LimitsReport& report);

}  // namespace sakuya
