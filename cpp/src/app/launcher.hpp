#pragma once
#include <optional>
#include <string>
#include <vector>

#include "core/util.hpp"

namespace sakuya {

/**
 * Applies limits.cpus and limits.memory from the config file as a hard ceiling, the way Docker's cpus and
 * mem_limit do. A process can't put itself in one, so this has to happen before the server starts:
 *
 *   Linux    runs this program again inside a transient systemd scope (MemoryMax, CPUQuota)
 *   Windows  joins a job object, which the server and everything it starts then belong to
 *   macOS    has nothing equal to it; only the in-app limits apply
 *
 * A limit that can't be applied is reported, never a reason not to start. Returns the exit code when the
 * server ran as a separate process and is over, and nothing when this process should be the server.
 */
std::optional<int> applyHardLimits(const std::vector<std::string>& args);

/** Windows: the memory ceiling of the job object this process is in. */
std::optional<i64> currentJobMemoryLimit();

}  // namespace sakuya
