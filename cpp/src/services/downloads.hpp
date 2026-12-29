#pragma once
// Interfaces of the downloader (gallery-dl) and its console.
#include "core/events.hpp"
#include "core/json.hpp"

namespace sakuya {

/** Every change to a download item, as the API shows it. */
Events<Json>& downloadItemEvents();
/** Put the queue left by the last run back to work. */
void resumeDownloads();

}  // namespace sakuya
