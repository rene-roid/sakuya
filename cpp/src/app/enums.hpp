#pragma once

// The fixed words of the API, for `Input::oneOf`. Same lists as packages/shared/src/index.ts.
#define SAKUYA_LIBRARY_TYPES {"image", "video", "mixed"}
#define SAKUYA_MEDIA_TYPES {"image", "video"}
#define SAKUYA_TAG_CATEGORIES {"rating", "general", "character", "user", "artist", "copyright"}
#define SAKUYA_SCHEDULE_MODES {"off", "interval", "after-scan"}
#define SAKUYA_SCHEDULE_JOB_TYPES {"scan", "tag", "hash", "cleanup", "backup"}
#define SAKUYA_DISCOVER_TAG_MODES {"boost", "less", "mute"}
