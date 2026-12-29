#pragma once
#include <functional>
#include <string>
#include <vector>

#include "app/config.hpp"
#include "app/jobs.hpp"

namespace sakuya {

/**
 * Download `url` to `dest` by way of a `.part` file, so one that was cut short never looks finished. Throws
 * on any answer but success. Lets go of the app lock; `onProgress(received, total)` runs without it, for
 * every piece, with a total of 0 when the server doesn't say.
 */
void downloadFile(const std::string& url, const std::string& dest, const std::function<void(i64 received, i64 total)>& onProgress);

// A model made of several files in one folder.
bool haveFiles(const std::vector<ModelFile>& files, const std::string& dir);
i64 sizeOfFiles(const std::vector<ModelFile>& files, const std::string& dir);
/** The body of a download job: fetches those that are missing, with `log` as the first line. */
void downloadMissing(JobHandle& job, const std::vector<ModelFile>& files, const std::string& dir, const std::string& log);
/** "123 MB" without the unit. */
std::string megabytes(i64 bytes);

}  // namespace sakuya
