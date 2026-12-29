#include "app/launcher.hpp"

#include <algorithm>
#include <cmath>

#include "app/configFile.hpp"
#include "app/limits.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"

#ifdef _WIN32
#include <windows.h>
#include <algorithm>
#include <thread>
#else
#include <unistd.h>
#endif

namespace sakuya {

/** Set for the copy that runs inside the scope, so it doesn't start another. */
static constexpr const char* INSIDE = "SAKUYA_LIMITS_APPLIED";

#ifdef _WIN32
std::optional<i64> currentJobMemoryLimit() {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
  if (!QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &info, sizeof info, nullptr)) return std::nullopt;
  if (!(info.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_JOB_MEMORY)) return std::nullopt;
  return i64(info.JobMemoryLimit);
}
#else
std::optional<i64> currentJobMemoryLimit() { return std::nullopt; }
#endif

std::optional<int> applyHardLimits(const std::vector<std::string>& args) {
  if (getEnv(INSIDE) == "1") return std::nullopt;
  const LoadedConfig loaded = loadConfig();
  const auto cpus = loaded.config.cpus;
  const auto memory = loaded.config.memory;
  if (loaded.docker || (!cpus && !memory)) return std::nullopt;
  std::vector<std::string> wanted;
  if (memory) wanted.push_back("memory " + formatBytes(double(*memory)));
  if (cpus) wanted.push_back(cpuLabel(*cpus));

#ifdef _WIN32
  std::vector<std::string> applied;
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job && AssignProcessToJobObject(job, GetCurrentProcess())) {
    if (memory) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
      info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_JOB_MEMORY;
      info.JobMemoryLimit = SIZE_T(*memory);
      if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info)) applied.push_back(wanted[0]);
    }
    const double cores = std::max(1u, std::thread::hardware_concurrency());
    if (cpus && *cpus < cores) {
      JOBOBJECT_CPU_RATE_CONTROL_INFORMATION rate{};
      rate.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
      // In hundredths of a percent of the whole machine.
      rate.CpuRate = DWORD(std::clamp(*cpus / cores * 10000, 1.0, 10000.0));
      if (SetInformationJobObject(job, JobObjectCpuRateControlInformation, &rate, sizeof rate)) applied.push_back(wanted.back());
    }
  }
  // The handle stays open on purpose: the job lasts as long as this process.
  logInfo(applied.empty() ? "[sakuya] Could not apply " + join(wanted, ", ") + " as a hard limit. In-app limits still apply."
                          : "[sakuya] Hard limits via Windows job object: " + join(applied, ", "));
  return std::nullopt;
#elif defined(__linux__)
  struct Property {
    std::vector<std::string> args;
    std::string label;
  };
  std::vector<Property> all;
  // MemorySwapMax=0: without it the scope swaps past MemoryMax, and the ceiling is only a slowdown.
  if (memory) all.push_back({{"-p", "MemoryMax=" + std::to_string(*memory), "-p", "MemorySwapMax=0"}, wanted[0]});
  // systemd counts a core as 100%.
  if (cpus) all.push_back({{"-p", "CPUQuota=" + std::to_string(std::lround(*cpus * 100)) + "%"}, wanted.back()});
  const auto systemd = findProgram("systemd-run");
  std::vector<std::vector<Property>> attempts = {all};
  // The cpu controller is often not delegated to users even where memory is; one refusal shouldn't cost both.
  if (all.size() > 1)
    for (const auto& one : all) attempts.push_back({one});
  for (const auto& attempt : attempts) {
    if (!systemd) break;
    std::vector<std::string> run = {"--user", "--scope", "--collect", "--quiet"};
    std::vector<std::string> applied;
    for (const auto& p : attempt) {
      run.insert(run.end(), p.args.begin(), p.args.end());
      applied.push_back(p.label);
    }
    auto probe = run;
    probe.push_back("true");
    SpawnOptions quiet;
    quiet.discardOutput = true;
    if (runProgram(*systemd, probe, quiet).code != 0) continue;
    std::vector<std::string> missed;
    for (const auto& w : wanted)
      if (std::find(applied.begin(), applied.end(), w) == applied.end()) missed.push_back(w);
    logInfo("[sakuya] Hard limits via systemd: " + join(applied, ", ") +
            (missed.empty() ? "" : " (refused: " + join(missed, ", ") + " — that controller isn't delegated to your user)"));
    run.push_back(executablePath());
    run.insert(run.end(), args.begin(), args.end());
    setEnv(INSIDE, "1");
    std::vector<char*> argv{const_cast<char*>(systemd->c_str())};
    for (auto& arg : run) argv.push_back(arg.data());
    argv.push_back(nullptr);
    // In place of this process: signals and the exit code then need no passing on.
    execv(systemd->c_str(), argv.data());
    break;
  }
  logInfo("[sakuya] Could not apply " + join(wanted, ", ") +
          " as a hard limit (needs systemd-run with the controller delegated to your user). In-app limits still apply.");
  return std::nullopt;
#else
  logInfo("[sakuya] " + join(wanted, ", ") + " can't be enforced on macOS; in-app limits still apply.");
  return std::nullopt;
#endif
}

}  // namespace sakuya
