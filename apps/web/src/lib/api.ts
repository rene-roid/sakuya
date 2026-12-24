import type {
  AuthSettings,
  AuthStatus,
  BackupsPayload,
  BoardWithStats,
  BulkFailure,
  BulkRenameItem,
  BulkResult,
  CharacterDetection,
  CharacterDetectionsResponse,
  CharacterMediaResponse,
  CharacterModelStatus,
  SemanticStatus,
  CharactersResponse,
  CharacterSummary,
  ConsoleSessionStatus,
  DashboardResponse,
  DiscoverLikeResponse,
  DiscoverProfileResponse,
  DiscoverShelvesResponse,
  DiscoverTagMode,
  DownloadBatchWithItems,
  DownloadCookie,
  DownloadLogLine,
  DownloaderStatus,
  DuplicatesResponse,
  Job,
  LibraryWithStats,
  Media,
  MediaDetail,
  MediaIdsResponse,
  MediaListResponse,
  ScheduleJobType,
  ScheduleMode,
  Settings,
  SavedSearch,
  SimilarResponse,
  StorageInfo,
  SystemInfo,
  TagCategory,
  TagCount,
  TagInfo,
  TagRelationResult,
  TagRelations,
  TaggerModel,
  TaggerStatus,
  TrashPayload,
  TrashRemoveResult,
  TrashRestoreResult,
  JobSchedulesPayload,
} from '@sakuya/shared';
export type { ScheduleJobType } from '@sakuya/shared';

export interface UpdateJobScheduleBody {
  jobType: ScheduleJobType;
  libraryId?: number | null;
  mode?: ScheduleMode;
  intervalMinutes?: number;
  useGlobal?: boolean;
}

export class ApiError extends Error {
  status: number;
  constructor(status: number, message: string) {
    super(message);
    this.status = status;
  }
}

let onUnauthorized: (() => void) | null = null;

export function setUnauthorizedHandler(fn: (() => void) | null): void {
  onUnauthorized = fn;
}

async function request<T>(path: string, init?: RequestInit): Promise<T> {
  // FormData sets its own multipart Content-Type (with boundary); don't override it.
  const isForm = typeof FormData !== 'undefined' && init?.body instanceof FormData;
  const res = await fetch(path, {
    ...init,
    // X-Sakuya tells the server the request comes from this app (see refuseCrossSiteWrites).
    headers: { 'X-Sakuya': '1', ...(init?.body && !isForm && { 'Content-Type': 'application/json' }), ...init?.headers },
  });
  if (!res.ok) {
    if (res.status === 401 && !path.startsWith('/api/auth/')) onUnauthorized?.();
    let message = res.statusText;
    try {
      const body = await res.json();
      message = body.error ?? message;
    } catch {}
    throw new ApiError(res.status, message);
  }
  return res.json() as Promise<T>;
}

/** The most items the server takes in one bulk request. */
const BATCH = 5000;

/** Send a bulk request of any size in parts the server accepts, one after another. */
export async function inBatches<T, R>(items: T[], send: (part: T[]) => Promise<R>): Promise<R[]> {
  const results: R[] = [];
  for (let i = 0; i < items.length || i === 0; i += BATCH) results.push(await send(items.slice(i, i + BATCH)));
  return results;
}

async function bulk<T>(items: T[], send: (part: T[]) => Promise<BulkResult>): Promise<BulkResult> {
  const parts = await inBatches(items, send);
  return {
    ok: true,
    updated: parts.reduce((sum, part) => sum + part.updated, 0),
    failed: parts.flatMap((part) => part.failed),
  };
}

/** One count per tag over the whole selection, in the server's own order: most used first. */
export function mergeTagCounts(parts: TagCount[][]): TagCount[] {
  if (parts.length === 1) return parts[0];
  const byName = new Map<string, TagCount>();
  for (const tag of parts.flat()) {
    const seen = byName.get(tag.name);
    byName.set(tag.name, seen ? { ...seen, count: seen.count + tag.count } : tag);
  }
  return [...byName.values()].sort((a, b) => b.count - a.count || a.name.localeCompare(b.name));
}

export interface MediaFilters {
  libraryId?: number;
  boardId?: number;
  type?: 'image' | 'video';
  tags: string[];
  liked?: boolean;
  q: string[];
  /** Search by description: ranks by how well each picture fits, instead of `sort`. */
  describe?: string;
  sort: 'recent' | 'name' | 'size' | 'random';
  dir: 'asc' | 'desc';
  seed: number;
}

/** Filter params only — no cursor/limit. Shared by the list query and "select all matching". */
function filterParams(filters: MediaFilters): URLSearchParams {
  const params = new URLSearchParams();
  if (filters.libraryId) params.set('libraryId', String(filters.libraryId));
  if (filters.boardId) params.set('boardId', String(filters.boardId));
  if (filters.type) params.set('type', filters.type);
  if (filters.tags.length) params.set('tags', filters.tags.join(','));
  if (filters.liked) params.set('liked', '1');
  for (const term of filters.q) params.append('q', term);
  if (filters.describe) params.set('describe', filters.describe);
  params.set('sort', filters.sort);
  params.set('dir', filters.dir);
  params.set('seed', String(filters.seed));
  return params;
}

function mediaQueryString(filters: MediaFilters, cursor?: string): string {
  const params = filterParams(filters);
  // A small first page shows sooner; bigger ones after it mean fewer requests to scroll and to refetch.
  params.set('limit', cursor ? '200' : '60');
  if (cursor) params.set('cursor', cursor);
  return params.toString();
}

export interface DiscoverFilters {
  type?: 'image' | 'video';
  /** 0 = pure taste match, 1 = pure random. */
  surprise: number;
  seed: number;
  /** One shelf's items only: a shelf's "See all". */
  shelf?: string;
}

function discoverQueryString(filters: DiscoverFilters, cursor?: string): string {
  const params = new URLSearchParams();
  if (filters.type) params.set('type', filters.type);
  params.set('surprise', String(filters.surprise));
  params.set('seed', String(filters.seed));
  if (filters.shelf) params.set('shelf', filters.shelf);
  params.set('limit', '60');
  if (cursor) params.set('cursor', cursor);
  return params.toString();
}

export const api = {
  authStatus: () => request<AuthStatus>('/api/auth/status'),
  login: (secret: string) => request<{ ok: true }>('/api/auth/login', { method: 'POST', body: JSON.stringify({ secret }) }),
  logout: () => request<{ ok: true }>('/api/auth/logout', { method: 'POST' }),
  authSettings: () => request<AuthSettings>('/api/auth/settings'),
  changePassword: (body: { current?: string; next: string }) =>
    request<AuthSettings>('/api/auth/password', { method: 'POST', body: JSON.stringify(body) }),
  disableLogin: (current: string) =>
    request<AuthSettings>('/api/auth/disable', { method: 'POST', body: JSON.stringify({ current }) }),
  dashboard: () => request<DashboardResponse>('/api/dashboard'),
  savedSearches: () => request<SavedSearch[]>('/api/saved-searches'),
  createSavedSearch: (body: { name: string; query: string }) =>
    request<SavedSearch>('/api/saved-searches', { method: 'POST', body: JSON.stringify(body) }),
  deleteSavedSearch: (id: number) => request<{ ok: true }>(`/api/saved-searches/${id}`, { method: 'DELETE' }),
  boards: () => request<BoardWithStats[]>('/api/boards'),
  board: (id: number) => request<BoardWithStats>(`/api/boards/${id}`),
  createBoard: (name: string) => request<BoardWithStats>('/api/boards', { method: 'POST', body: JSON.stringify({ name }) }),
  renameBoard: (id: number, name: string) =>
    request<BoardWithStats>(`/api/boards/${id}`, { method: 'PATCH', body: JSON.stringify({ name }) }),
  deleteBoard: (id: number) => request<{ ok: true }>(`/api/boards/${id}`, { method: 'DELETE' }),
  addToBoard: (id: number, mediaIds: number[]) =>
    request<BoardWithStats>(`/api/boards/${id}/media`, { method: 'POST', body: JSON.stringify({ mediaIds }) }),
  removeFromBoard: (id: number, mediaId: number) =>
    request<{ ok: true }>(`/api/boards/${id}/media/${mediaId}`, { method: 'DELETE' }),
  libraries: () => request<LibraryWithStats[]>('/api/libraries'),
  library: (id: number) => request<LibraryWithStats>(`/api/libraries/${id}`),
  createLibrary: (body: { name: string; type: string }) =>
    request<LibraryWithStats>('/api/libraries', { method: 'POST', body: JSON.stringify(body) }),
  updateLibrary: (id: number, body: { name?: string; type?: string; thumbnailMediaId?: number | null }) =>
    request<LibraryWithStats>(`/api/libraries/${id}`, { method: 'PATCH', body: JSON.stringify(body) }),
  reorderLibraries: (ids: number[]) =>
    request<LibraryWithStats[]>('/api/libraries/order', { method: 'PUT', body: JSON.stringify({ ids }) }),
  deleteLibrary: (id: number) => request<{ ok: true }>(`/api/libraries/${id}`, { method: 'DELETE' }),
  addFolder: (libraryId: number, path: string) =>
    request(`/api/libraries/${libraryId}/folders`, { method: 'POST', body: JSON.stringify({ path }) }),
  removeFolder: (folderId: number) => request(`/api/folders/${folderId}`, { method: 'DELETE' }),
  scanLibrary: (id: number) => request<{ job: Job }>(`/api/libraries/${id}/scan`, { method: 'POST' }),
  mediaList: (filters: MediaFilters, cursor?: string) =>
    request<MediaListResponse>(`/api/media?${mediaQueryString(filters, cursor)}`),
  mediaDetail: (id: number) => request<MediaDetail>(`/api/media/${id}`),
  discover: (filters: DiscoverFilters, cursor?: string) =>
    request<MediaListResponse>(`/api/discover?${discoverQueryString(filters, cursor)}`),
  discoverShelves: (filters: Omit<DiscoverFilters, 'shelf'>) => {
    const params = new URLSearchParams({ surprise: String(filters.surprise), seed: String(filters.seed), visit: '1' });
    if (filters.type) params.set('type', filters.type);
    return request<DiscoverShelvesResponse>(`/api/discover/shelves?${params}`);
  },
  discoverProfile: () => request<DiscoverProfileResponse>('/api/discover/profile'),
  setDiscoverTagMode: (tag: string, mode: DiscoverTagMode | null) =>
    request<{ name: string; mode: DiscoverTagMode | null }>(`/api/discover/tags/${encodeURIComponent(tag)}`, {
      method: 'PUT',
      body: JSON.stringify({ mode }),
    }),
  setDiscoverHidden: (mediaId: number, hidden: boolean) =>
    request<{ mediaId: number; hidden: boolean }>('/api/discover/feedback', {
      method: 'POST',
      body: JSON.stringify({ mediaId, hidden }),
    }),
  clearDiscoverHidden: () => request<{ cleared: number }>('/api/discover/feedback', { method: 'DELETE' }),
  moreLikeThis: (id: number) => request<DiscoverLikeResponse>(`/api/discover/like/${id}`),
  patchTags: (
    id: number,
    body: { add?: string[]; remove?: string[]; category?: TagCategory; setCategory?: Record<string, TagCategory> },
  ) => request<MediaDetail>(`/api/media/${id}/tags`, { method: 'PATCH', body: JSON.stringify(body) }),
  likeMedia: (id: number, liked: boolean) =>
    request<MediaDetail>(`/api/media/${id}/like`, { method: 'PATCH', body: JSON.stringify({ liked }) }),
  similar: (id: number) => request<SimilarResponse>(`/api/media/${id}/similar`),
  retag: (id: number) => request<{ job: Job }>(`/api/media/${id}/retag`, { method: 'POST' }),
  regenerateThumbnail: (id: number) => request<{ ok: true }>(`/api/media/${id}/thumbnail/regenerate`, { method: 'POST' }),
  revealMedia: (id: number) => request<{ ok: true }>(`/api/media/${id}/reveal`, { method: 'POST' }),
  renameMedia: (id: number, filename: string) =>
    request<MediaDetail>(`/api/media/${id}/rename`, { method: 'PATCH', body: JSON.stringify({ filename }) }),
  deleteMedia: (id: number) => request<{ ok: true }>(`/api/media/${id}`, { method: 'DELETE' }),
  duplicates: () => request<DuplicatesResponse>('/api/media/duplicates'),
  deleteMediaBatch: (ids: number[]) =>
    request<{ ok: true; deleted: number; failed: BulkFailure[] }>('/api/media/delete-batch', {
      method: 'POST',
      body: JSON.stringify({ ids }),
    }),
  mediaIds: (filters: MediaFilters) => request<MediaIdsResponse>(`/api/media/ids?${filterParams(filters)}`),
  mediaByIds: async (all: number[]) => {
    const parts = await inBatches(all, (ids) =>
      request<Media[]>('/api/media/by-ids', { method: 'POST', body: JSON.stringify({ ids }) }),
    );
    return parts.flat();
  },
  tagsSummary: async (all: number[]) =>
    mergeTagCounts(
      await inBatches(all, (ids) =>
        request<TagCount[]>('/api/media/tags-summary', { method: 'POST', body: JSON.stringify({ ids }) }),
      ),
    ),
  tagsBatch: ({ ids: all, ...change }: { ids: number[]; add?: string[]; remove?: string[]; category?: TagCategory }) =>
    bulk(all, (ids) => request('/api/media/tags-batch', { method: 'POST', body: JSON.stringify({ ids, ...change }) })),
  likeBatch: (all: number[], liked: boolean) =>
    bulk(all, (ids) => request('/api/media/like-batch', { method: 'POST', body: JSON.stringify({ ids, liked }) })),
  renameBatch: (all: BulkRenameItem[]) =>
    bulk(all, (items) => request('/api/media/rename-batch', { method: 'POST', body: JSON.stringify({ items }) })),
  retagBatch: (all: number[]) =>
    inBatches(all, (ids) =>
      request<{ job: Job }>('/api/media/retag-batch', { method: 'POST', body: JSON.stringify({ ids }) }),
    ),
  thumbnailsBatch: (all: number[]) =>
    inBatches(all, (ids) =>
      request<{ job: Job }>('/api/media/thumbnails-batch', { method: 'POST', body: JSON.stringify({ ids }) }),
    ),
  removeFromBoardBatch: (id: number, mediaIds: number[]) =>
    request<BoardWithStats>(`/api/boards/${id}/media/remove-batch`, {
      method: 'POST',
      body: JSON.stringify({ mediaIds }),
    }),
  saveProgress: (
    id: number,
    body: { progress?: number; view?: boolean; openSeconds?: number; watchedDelta?: number; dwellDelta?: number },
  ) =>
    request(`/api/media/${id}/progress`, { method: 'PATCH', body: JSON.stringify(body) }),
  tags: (opts: { q?: string; libraryId?: number; limit?: number; category?: TagCategory | TagCategory[] }) => {
    const params = new URLSearchParams();
    if (opts.q) params.set('q', opts.q);
    if (opts.libraryId) params.set('libraryId', String(opts.libraryId));
    if (opts.limit) params.set('limit', String(opts.limit));
    if (opts.category) params.set('category', ([] as TagCategory[]).concat(opts.category).join(','));
    return request<TagCount[]>(`/api/tags?${params}`);
  },
  tagInfo: async (names: string[]) => {
    const chunks: string[][] = [];
    for (let i = 0; i < names.length; i += 200) chunks.push(names.slice(i, i + 200));
    const parts = await Promise.all(
      chunks.map((chunk) =>
        request<TagInfo[]>(`/api/tags/info?${new URLSearchParams({ names: chunk.join(',') })}`),
      ),
    );
    return parts.flat();
  },
  tagRelations: () => request<TagRelations>('/api/tag-relations'),
  addTagSibling: (body: { from: string; to: string; category?: TagCategory }) =>
    request<TagRelationResult>('/api/tag-relations/siblings', { method: 'POST', body: JSON.stringify(body) }),
  removeTagSibling: (from: string) =>
    request<TagRelationResult>(`/api/tag-relations/siblings/${encodeURIComponent(from)}`, { method: 'DELETE' }),
  addTagImplication: (body: { tag: string; implies: string; category?: TagCategory }) =>
    request<TagRelationResult>('/api/tag-relations/implications', { method: 'POST', body: JSON.stringify(body) }),
  removeTagImplication: (tag: string, implies: string) =>
    request<TagRelationResult>(
      `/api/tag-relations/implications/${encodeURIComponent(tag)}/${encodeURIComponent(implies)}`,
      { method: 'DELETE' },
    ),
  renameTag: (name: string, displayName: string | null) =>
    request<TagInfo>(`/api/tags/${encodeURIComponent(name)}`, {
      method: 'PATCH',
      body: JSON.stringify({ displayName }),
    }),
  settings: () => request<Settings>('/api/settings'),
  patchSettings: (body: Partial<Record<keyof Settings, string>>) =>
    request<Settings>('/api/settings', { method: 'PATCH', body: JSON.stringify(body) }),
  system: () => request<SystemInfo>('/api/system'),
  backups: () => request<BackupsPayload>('/api/backups'),
  runBackup: () => request<Job>('/api/backups', { method: 'POST' }),
  trash: () => request<TrashPayload>('/api/trash'),
  restoreFromTrash: (id: number) => request<TrashRestoreResult>(`/api/trash/${id}/restore`, { method: 'POST' }),
  deleteFromTrash: (id: number) => request<TrashRemoveResult>(`/api/trash/${id}`, { method: 'DELETE' }),
  emptyTrash: () => request<TrashRemoveResult>('/api/trash', { method: 'DELETE' }),
  clearThumbnails: () => request<{ removed: number }>('/api/system/clear-thumbnails', { method: 'POST' }),
  storage: () => request<StorageInfo>('/api/system/storage'),
  migrateStorage: (target: 'home' | 'local') =>
    request<{ movedTo: string }>('/api/system/storage/migrate', {
      method: 'POST',
      body: JSON.stringify({ target }),
    }),
  jobSchedules: () => request<JobSchedulesPayload>('/api/job-schedules'),
  updateJobSchedule: (body: UpdateJobScheduleBody) =>
    request<{ ok: true }>('/api/job-schedules', { method: 'PATCH', body: JSON.stringify(body) }),
  runJobsNow: (scope: 'global' | { libraryId: number }, jobType?: ScheduleJobType) =>
    request<{ ok: true; started: number }>('/api/jobs/run-now', {
      method: 'POST',
      body: JSON.stringify(jobType ? { scope, jobType } : { scope }),
    }),
  regenerateAllThumbnails: () => request<{ ok: true }>('/api/system/regenerate-thumbnails', { method: 'POST' }),
  transcodeVideos: () => request<{ ok: true }>('/api/system/transcode-videos', { method: 'POST' }),
  reclassifyGifs: () => request<Job>('/api/system/reclassify-gifs', { method: 'POST' }),
  cleanupData: () =>
    request<{
      removedThumbs: number;
      removedTranscodes: number;
      resetTagCounts: number;
      prunedJobs: number;
      prunedDownloadLogs: number;
      purgedTrash: number;
    }>('/api/system/cleanup', { method: 'POST' }),
  taggerStatus: () => request<TaggerStatus>('/api/tagger/status'),
  taggerDownload: () => request<{ job: Job }>('/api/tagger/download', { method: 'POST' }),
  taggerTagAll: () => request<{ job: Job }>('/api/tagger/tag-all', { method: 'POST' }),
  taggerModels: () => request<TaggerModel[]>('/api/tagger/models'),
  selectTaggerModel: (modelId: string) =>
    request<TaggerStatus>('/api/tagger/select', { method: 'POST', body: JSON.stringify({ modelId }) }),
  taggerHashAll: () => request<{ job: Job }>('/api/tagger/hash-all', { method: 'POST' }),
  characterStatus: () => request<CharacterModelStatus>('/api/characters/status'),
  characterDownload: () => request<{ job: Job }>('/api/characters/download', { method: 'POST' }),
  characterRun: () => request<{ job: Job }>('/api/characters/run', { method: 'POST' }),
  semanticStatus: () => request<SemanticStatus>('/api/semantic/status'),
  semanticDownload: () => request<{ job: Job }>('/api/semantic/download', { method: 'POST' }),
  semanticRun: () => request<{ job: Job }>('/api/semantic/run', { method: 'POST' }),
  characters: (includeHidden = false) =>
    request<CharactersResponse>(`/api/characters${includeHidden ? '?hidden=1' : ''}`),
  character: (id: number) => request<CharacterSummary>(`/api/characters/${id}`),
  characterMedia: (id: number, offset = 0, limit = 60) =>
    request<CharacterMediaResponse>(`/api/characters/${id}/media?offset=${offset}&limit=${limit}`),
  characterDetections: (id: number, offset = 0, limit = 120) =>
    request<CharacterDetectionsResponse>(`/api/characters/${id}/detections?offset=${offset}&limit=${limit}`),
  dismissCharacterSuggestion: (id: number) =>
    request<CharacterSummary>(`/api/characters/${id}/dismiss-suggestion`, { method: 'POST' }),
  nameDetection: (detectionId: number, name: string) =>
    request<CharacterDetection>(`/api/character-detections/${detectionId}/name`, {
      method: 'POST',
      body: JSON.stringify({ name }),
    }),
  nameCharacter: (id: number, name: string) =>
    request<CharacterSummary>(`/api/characters/${id}/name`, { method: 'POST', body: JSON.stringify({ name }) }),
  acceptCharacterSuggestion: (id: number) =>
    request<CharacterSummary>(`/api/characters/${id}/accept-suggestion`, { method: 'POST' }),
  mergeCharacter: (id: number, into: number) =>
    request<CharacterSummary>(`/api/characters/${id}/merge`, { method: 'POST', body: JSON.stringify({ into }) }),
  setCharacterHidden: (id: number, hidden: boolean) =>
    request<CharacterSummary>(`/api/characters/${id}/hidden`, { method: 'POST', body: JSON.stringify({ hidden }) }),
  setCharacterCover: (id: number, detectionId: number) =>
    request<CharacterSummary>(`/api/characters/${id}/cover`, { method: 'POST', body: JSON.stringify({ detectionId }) }),
  rejectDetection: (detectionId: number) =>
    request<CharacterDetection>(`/api/character-detections/${detectionId}/reject`, { method: 'POST' }),
  assignDetection: (detectionId: number, characterId: number) =>
    request<CharacterDetection>(`/api/character-detections/${detectionId}/assign`, {
      method: 'POST',
      body: JSON.stringify({ characterId }),
    }),
  mediaDetections: (mediaId: number) => request<CharacterDetection[]>(`/api/media/${mediaId}/detections`),
  uploadLibraryCover: (id: number, file: File) => {
    const form = new FormData();
    form.append('file', file);
    return request<LibraryWithStats>(`/api/libraries/${id}/cover`, { method: 'POST', body: form });
  },
  removeLibraryCover: (id: number) =>
    request<LibraryWithStats>(`/api/libraries/${id}/cover`, { method: 'DELETE' }),
  downloaderStatus: () => request<DownloaderStatus>('/api/downloader/status'),
  installDownloader: () => request<{ job: Job }>('/api/downloader/install', { method: 'POST' }),
  resolveDownloaderPath: (path: string) =>
    request<{ library: LibraryWithStats | null }>(`/api/downloader/resolve-path?path=${encodeURIComponent(path)}`),
  listCookies: () => request<DownloadCookie[]>('/api/downloader/cookies'),
  uploadCookies: (files: File[]) => {
    const form = new FormData();
    for (const file of files) form.append('files', file);
    return request<DownloadCookie[]>('/api/downloader/cookies', { method: 'POST', body: form });
  },
  deleteCookie: (id: number) => request<{ ok: true }>(`/api/downloader/cookies/${id}`, { method: 'DELETE' }),
  createDownloadBatch: (body: {
    libraryId: number;
    folderPath: string;
    urls: string[];
    extraArgs?: string;
    cookieFileId?: number | null;
  }) => request<DownloadBatchWithItems>('/api/downloader/batches', { method: 'POST', body: JSON.stringify(body) }),
  downloadItemLogs: (id: number, after?: number) =>
    request<DownloadLogLine[]>(`/api/downloader/items/${id}/logs${after ? `?after=${after}` : ''}`),
  pauseDownloadItem: (id: number) => request<{ ok: true }>(`/api/downloader/items/${id}/pause`, { method: 'POST' }),
  resumeDownloadItem: (id: number) => request<{ ok: true }>(`/api/downloader/items/${id}/resume`, { method: 'POST' }),
  skipDownloadItem: (id: number) => request<{ ok: true }>(`/api/downloader/items/${id}/skip`, { method: 'POST' }),
  redoDownloadItem: (id: number) => request<{ ok: true }>(`/api/downloader/items/${id}/redo`, { method: 'POST' }),
  removeDownloadItem: (id: number, deleteFiles: boolean) =>
    request<{ ok: true; deleted: number; failed: BulkFailure[] }>(`/api/downloader/items/${id}`, {
      method: 'DELETE',
      body: JSON.stringify({ deleteFiles }),
    }),
  startConsole: (command: string) =>
    request<ConsoleSessionStatus>('/api/downloader/console/start', { method: 'POST', body: JSON.stringify({ command }) }),
  sendConsoleInput: (text: string) =>
    request<{ ok: true }>('/api/downloader/console/input', { method: 'POST', body: JSON.stringify({ text }) }),
  stopConsole: () => request<{ ok: true }>('/api/downloader/console/stop', { method: 'POST' }),
};

export const fileUrl = (id: number) => `/api/media/${id}/file`;
export const thumbUrl = (id: number, cacheBust?: number) =>
  cacheBust ? `/api/media/${id}/thumbnail?v=${cacheBust}` : `/api/media/${id}/thumbnail`;
/** For an item from a list: the version lets the browser keep the picture until it is regenerated. */
export const mediaThumbUrl = (item: Pick<Media, 'id' | 'thumbAt'>) =>
  `/api/media/${item.id}/thumbnail?v=${item.thumbAt ?? 0}`;
export const spriteUrl = (id: number, version?: number) =>
  version ? `/api/media/${id}/sprite?v=${version}` : `/api/media/${id}/sprite`;
export const libraryCoverUrl = (id: number, cacheBust?: number) =>
  cacheBust ? `/api/libraries/${id}/cover?v=${cacheBust}` : `/api/libraries/${id}/cover`;

export const trashThumbUrl = (id: number) => `/api/trash/${id}/thumb`;
