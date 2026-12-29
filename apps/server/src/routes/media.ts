import { Router } from 'express';
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { z } from 'zod';
import { eq, sql, inArray } from 'drizzle-orm';
import type { SQLQueryBindings } from 'bun:sqlite';
import { db, sqlite, schema } from '../db';
import { wrap, intParam, encodeCursor, decodeCursor, sendPrivate } from '../lib/http';
import { thumbPathFor, generateThumbnail, enqueueThumbnailRegenerate } from '../services/thumbnailer';
import { enqueueTagJob, modelReady, upsertTag, refreshUsageCounts, unlinkTag, clearVeto } from '../services/tagger';
import { playablePathFor } from '../services/transcoder';
import {
  SPRITE_FRAMES,
  enqueueSpriteCatchUp,
  generateSprite,
  hasCurrentSprite,
  spritePathFor,
} from '../services/videoSprite';
import { trashMedia } from '../services/trash';
import { canonicalTagNames, linkTag, recomputeImplied, resolveSibling, siblingTargetName } from '../services/tagRelations';
import { rowToMedia, mediaInOrder, MEDIA_SELECT, type MediaSqlRow } from '../lib/rowToMedia';
import { cachedUntil, matchingMedia, type IdQuery, type IdSet } from '../lib/idSets';
import { inOrder, type MediaOrder, type PageKey } from '../lib/mediaOrder';
import { likeContains } from '../lib/sql';
import { mediaRowsByIds, chunkIds, type MediaRow } from '../lib/mediaByIds';
import { bumpTasteVersion } from '../lib/tasteVersion';
import { thumbnailCacheEnabled } from '../lib/settings';
import { hammingDistance } from '../services/perceptualHash';
import { phashBands } from '../lib/phashBands';
import { describeSearch, sortScores, topAfter, type Scored } from '../services/semantic';
import {
  MEDIA_TYPES,
  TAG_CATEGORIES,
  normalizeTagName,
  type BulkFailure,
  type BulkResult,
  type DuplicatesResponse,
  type MediaDetail,
  type MediaIdsResponse,
  type MediaListResponse,
  type SimilarResponse,
} from '@sakuya/shared';

export const mediaRouter = Router();

const filterSchema = z.object({
  libraryId: z.coerce.number().int().optional(),
  boardId: z.coerce.number().int().optional(),
  type: z.enum(MEDIA_TYPES).optional(),
  tags: z.string().optional(),
  liked: z.coerce.number().int().optional(),
  q: z.union([z.string(), z.array(z.string())]).optional(),
  /** Search by description: ranks by image-embedding similarity instead of `sort`. */
  describe: z.string().max(500).optional(),
  sort: z.enum(['recent', 'name', 'size', 'random']).default('recent'),
  dir: z.enum(['asc', 'desc']).optional(),
  seed: z.coerce.number().int().default(1),
});

const listQuerySchema = filterSchema.extend({
  cursor: z.string().optional(),
  limit: z.coerce.number().int().min(1).max(200).default(60),
});

type MediaFilterQuery = z.infer<typeof filterSchema>;

/** The bare filename a client asked to rename to, or null when it names no file. */
function safeFilename(filename: string): string | null {
  const name = path.basename(filename.trim());
  return name && name !== '.' && name !== '..' && !name.includes('\0') ? name : null;
}

/**
 * Whether renaming `from` to `to` would land on a different file. On a case-insensitive filesystem
 * (Windows, macOS) renaming photo.JPG to photo.jpg finds the source itself at the new path.
 */
function nameTaken(from: string, to: string): boolean {
  const target = fs.statSync(to, { throwIfNoEntry: false });
  if (!target) return false;
  if (from.toLowerCase() !== to.toLowerCase()) return true;
  const source = fs.statSync(from, { throwIfNoEntry: false });
  return !source || source.dev !== target.dev || source.ino !== target.ino;
}

/** Whether a media row owns `filePath`, including one whose file is gone from disk. */
function pathIndexed(filePath: string): boolean {
  return sqlite.query('SELECT 1 FROM media WHERE path = ?').get(filePath) !== null;
}

/** The words of a search term. "Quoted words" count as one, without the quotes. */
const wordsOf = (term: string) => (term.match(/"[^"]+"|\S+/g) ?? []).map((w) => w.replace(/^"(.+)"$/, '$1'));

/**
 * FTS5 query string for a set of free-text search terms.
 *
 * Each term is quoted so the user can't inject FTS5 operators (a bare `AND`, `*` or `:` would
 * otherwise be parsed as syntax and could throw, turning a search box keystroke into a 500), and
 * suffixed with `*` for prefix matching. Words are ANDed in any order, across the name and the tags;
 * "quoted words" have to sit next to each other.
 *
 * This is prefix matching, not substring matching: searching "aku" no longer finds "sakuya". That
 * is a deliberate trade for an indexable search — on the live library it took a query from ~55ms
 * of full scan to under 10ms — and it's what search-as-you-type users expect. Terms that tokenize
 * to nothing (pure punctuation) match nothing rather than erroring.
 */
function ftsMatchExpr(terms: string[], aliasTarget: (name: string) => string | null): string {
  const quote = (text: string) => `"${text.replace(/"/g, '""')}"`;
  return terms
    .map((term) => {
      const spoken = wordsOf(term).filter((w) => /[\p{L}\p{N}]/u.test(w));
      const all = (spoken.length ? spoken : [term]).map((w) => `${quote(w)}*`).join(' AND ');
      const target = aliasTarget(normalizeTagName(term));
      return target ? `((${all}) OR ${quote(target)})` : `(${all})`;
    })
    .join(' AND ');
}

/**
 * Chinese and Japanese put no spaces between words, so the index holds a whole run of them as one
 * word and only finds its beginning. Terms in those scripts are looked for anywhere in the text instead.
 */
const UNSPACED = /[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}]/u;

interface MediaFilter {
  /** Conditions on the media row itself. */
  conds: string[];
  params: SQLQueryBindings[];
  /** Matches found through another table: tags, search, a board. Each narrows the result further. */
  lookups: IdQuery[];
}

/**
 * What a filter query asks for. Shared by the paginated list and by `/api/media/ids`, so "select all
 * matching" can never drift from what the grid shows.
 */
function buildMediaFilter(query: MediaFilterQuery): MediaFilter {
  // A merged tag's old name finds what it was merged into.
  const tagNames = canonicalTagNames([...new Set((query.tags ?? '').split(',').map(normalizeTagName).filter(Boolean))]);

  const conds: string[] = [];
  const params: SQLQueryBindings[] = [];
  const lookups: IdQuery[] = [];
  if (query.libraryId !== undefined) {
    conds.push('m.library_id = ?');
    params.push(query.libraryId);
  }
  if (query.type) {
    conds.push('m.type = ?');
    params.push(query.type);
  }
  if (query.liked) {
    conds.push('m.liked = 1');
  }
  if (query.boardId !== undefined) {
    lookups.push({
      sql: 'SELECT media_id AS id FROM board_media WHERE board_id = ?',
      params: [query.boardId],
      kinds: ['boards', 'ids'],
    });
  }
  // Repeated ?q= params are ANDed, so several free-text terms can narrow one search. They go
  // into a single MATCH rather than one query per term, so the index is walked once.
  const qTerms = (Array.isArray(query.q) ? query.q : query.q ? [query.q] : [])
    .map((t) => t.trim())
    .filter(Boolean);
  const inIndex = (where: string, ...bound: string[]): IdQuery => ({
    sql: `SELECT rowid AS id FROM media_fts WHERE ${where}`,
    params: bound,
    kinds: ['ids', 'names', 'links'],
  });
  const spaced = qTerms.filter((t) => !UNSPACED.test(t));
  if (spaced.length) lookups.push(inIndex('media_fts MATCH ?', ftsMatchExpr(spaced, siblingTargetName)));
  for (const word of qTerms.filter((t) => UNSPACED.test(t)).flatMap(wordsOf)) {
    const inText = `path LIKE ? ESCAPE '\\' OR tags LIKE ? ESCAPE '\\'`;
    const target = siblingTargetName(normalizeTagName(word));
    lookups.push(
      inIndex(
        `${inText}${target ? ' OR tags LIKE ?' : ''}`,
        likeContains(word),
        likeContains(word),
        ...(target ? [`%${target}%`] : []),
      ),
    );
  }
  for (const name of tagNames) {
    // By id: a tag created since would otherwise be a new answer to the same query.
    const tag = sqlite.query('SELECT id FROM tags WHERE name = ?').get(name) as { id: number } | null;
    lookups.push({
      sql: 'SELECT media_id AS id FROM media_tags WHERE tag_id = ?',
      params: [tag?.id ?? -1],
      kinds: ['links'],
    });
  }
  return { conds, params, lookups };
}

/** Deterministic order per mode; random uses a seeded hash so pagination stays stable. */
const orderOf = (query: MediaFilterQuery): MediaOrder => ({
  sort: query.sort,
  dir: query.dir ?? (query.sort === 'name' ? 'asc' : 'desc'),
  seed: query.seed,
  libraryId: query.libraryId,
});

/** The media a filter matches, or null when an index in sort order holds exactly those. */
function matchesOf(query: MediaFilterQuery, { conds, params, lookups }: MediaFilter): IdSet | null {
  const indexed = !lookups.length && query.sort !== 'random' && !query.type && !query.liked;
  return indexed ? null : matchingMedia(lookups, conds, params);
}

function countMedia({ conds, params }: MediaFilter): number {
  const where = conds.length ? `WHERE ${conds.join(' AND ')}` : '';
  return cachedUntil(`count\n${where}\n${params}`, ['ids', 'attrs'], () => {
    return (sqlite.query(`SELECT COUNT(*) AS c FROM media m ${where}`).get(...params) as { c: number }).c;
  });
}

/** What search by description ranks: everything, or what the grid's other filters leave. */
function describeFilter(filter: MediaFilter) {
  const { conds, params, lookups } = filter;
  return {
    key: JSON.stringify([conds, params, lookups.map((l) => [l.sql, l.params])]),
    matches: () => (conds.length || lookups.length ? matchingMedia(lookups, conds, params) : null),
  };
}

/** The [score, id] a describe page's cursor holds: the last item it showed. */
function describeCursor(cursor: string | undefined): Scored | undefined {
  if (!cursor) return undefined;
  const [score, id] = decodeCursor(cursor);
  if (typeof score !== 'number' || typeof id !== 'number') {
    throw Object.assign(new Error('Invalid cursor'), { status: 400 });
  }
  return { score, id };
}

mediaRouter.get(
  '/api/media',
  wrap(async (req, res) => {
    const query = listQuerySchema.parse(req.query);
    const describe = query.describe?.trim();
    if (describe) {
      const after = describeCursor(query.cursor);
      const { info, ranking } = await describeSearch(describe, describeFilter(buildMediaFilter(query)), !after);
      const page = topAfter(ranking, query.limit, after);
      const last = page[page.length - 1];
      const body: MediaListResponse = {
        items: mediaInOrder(page.map((r) => r.id)).map(rowToMedia),
        nextCursor: page.length === query.limit ? encodeCursor([last.score, last.id]) : null,
        total: after ? null : ranking.ids.length,
        semantic: info,
      };
      return res.json(body);
    }
    const filter = buildMediaFilter(query);
    const matches = matchesOf(query, filter);
    let after: PageKey | undefined;
    if (query.cursor) {
      const [key, id] = decodeCursor(query.cursor);
      if (typeof id !== 'number') throw Object.assign(new Error('Invalid cursor'), { status: 400 });
      after = { key, id };
    }
    const page = inOrder(matches, orderOf(query), query.limit, after);
    const last = page[page.length - 1];
    const body: MediaListResponse = {
      items: mediaInOrder(page.map((r) => r.id)).map(rowToMedia),
      nextCursor: page.length === query.limit ? encodeCursor([last.key, last.id]) : null,
      // The total describes the filter, not the page, so the client keeps the one from page one.
      total: after ? null : matches ? matches.size : countMedia(filter),
    };
    res.json(body);
  }),
);

/** A LIMIT no library reaches. */
const ALL = 2 ** 31;

// Must stay ahead of `/api/media/:id` — otherwise "ids" is parsed as an id and 400s.
mediaRouter.get(
  '/api/media/ids',
  wrap(async (req, res) => {
    const query = filterSchema.parse(req.query);
    const filter = buildMediaFilter(query);
    const describe = query.describe?.trim();
    if (describe) {
      const { ranking } = await describeSearch(describe, describeFilter(filter));
      const ids = sortScores(ranking).map((r) => r.id);
      return res.json({ ids, total: ids.length } satisfies MediaIdsResponse);
    }
    const ids = inOrder(matchesOf(query, filter), orderOf(query), ALL).map((r) => r.id);
    const body: MediaIdsResponse = { ids, total: ids.length };
    res.json(body);
  }),
);

mediaRouter.get(
  '/api/media/duplicates',
  wrap(async (req, res) => {
    // One query for every duplicated row, grouped in JS. This used to run a query per hash
    // group, which on a library with thousands of duplicate groups meant thousands of
    // round trips. The IN subquery keeps the group set in SQL, so nothing has to be bound.
    const rows = sqlite
      .query(
        `${MEDIA_SELECT}
         WHERE m.content_hash IN (
           SELECT content_hash FROM media
           WHERE content_hash IS NOT NULL
           GROUP BY content_hash HAVING COUNT(*) > 1
         )
         ORDER BY m.content_hash, m.created_at ASC`,
      )
      .all() as MediaSqlRow[];

    // Rows arrive grouped and oldest-first within each group, so the first item of a group is
    // the original and the rest are what a cleanup would reclaim.
    const byHash = new Map<string, ReturnType<typeof rowToMedia>[]>();
    for (const row of rows) {
      const hash = row.content_hash!;
      const list = byHash.get(hash);
      if (list) list.push(rowToMedia(row));
      else byHash.set(hash, [rowToMedia(row)]);
    }

    const groups: DuplicatesResponse['groups'] = [];
    let fileCount = 0;
    let wastedBytes = 0;
    for (const [hash, items] of byHash) {
      const groupWasted = items.slice(1).reduce((sum, m) => sum + m.sizeBytes, 0);
      groups.push({ contentHash: hash, items, wastedBytes: groupWasted });
      fileCount += items.length;
      wastedBytes += groupWasted;
    }
    groups.sort((a, b) => b.wastedBytes - a.wastedBytes);

    const body: DuplicatesResponse = { groups, groupCount: groups.length, fileCount, wastedBytes };
    res.json(body);
  }),
);

const deleteBatchSchema = z.object({ ids: z.array(z.number().int()).min(1) });

mediaRouter.post(
  '/api/media/delete-batch',
  wrap(async (req, res) => {
    const { ids } = deleteBatchSchema.parse(req.body);
    const rows = mediaRowsByIds(ids);
    const { removed, failed } = await trashMedia(ids.filter((id) => rows.has(id)).map((id) => rows.get(id)!));
    res.json({ ok: true, deleted: removed.length, failed });
  }),
);

const idsBody = z.object({ ids: z.array(z.number().int()).min(1).max(5000) });

/**
 * Rows for an explicit id list, in the order requested. A selection can span pages the grid
 * never loaded ("select all matching"), so bulk confirmations resolve names through here
 * rather than from whatever happens to be in the client's cache.
 */
mediaRouter.post(
  '/api/media/by-ids',
  wrap(async (req, res) => {
    const { ids } = idsBody.parse(req.body);
    const placeholders = ids.map(() => '?').join(',');
    const rows = sqlite
      .query(`${MEDIA_SELECT} WHERE m.id IN (${placeholders})`)
      .all(...ids) as MediaSqlRow[];
    const byId = new Map(rows.map((row) => [row.id, rowToMedia(row)]));
    res.json(ids.map((id) => byId.get(id)).filter(Boolean));
  }),
);

/** Tag histogram across a selection — powers the bulk "remove tags" picker and its confirm preview. */
mediaRouter.post(
  '/api/media/tags-summary',
  wrap(async (req, res) => {
    const { ids } = idsBody.parse(req.body);
    const placeholders = ids.map(() => '?').join(',');
    const rows = sqlite
      .query(
        `SELECT t.name, t.category, t.display_name AS displayName, COUNT(*) AS count
         FROM media_tags mt JOIN tags t ON t.id = mt.tag_id
         WHERE mt.media_id IN (${placeholders})
         GROUP BY t.id ORDER BY count DESC, t.name`,
      )
      .all(...ids);
    res.json(rows);
  }),
);

const tagsBatchSchema = z.object({
  ids: z.array(z.number().int()).min(1).max(5000),
  add: z.array(z.string().min(1)).default([]),
  remove: z.array(z.string().min(1)).default([]),
  category: z.enum(TAG_CATEGORIES).default('user'),
});

mediaRouter.post(
  '/api/media/tags-batch',
  wrap(async (req, res) => {
    const body = tagsBatchSchema.parse(req.body);
    const addNames = body.add.map(normalizeTagName).filter(Boolean);
    const removeNames = body.remove.map(normalizeTagName).filter(Boolean);
    if (!addNames.length && !removeNames.length) {
      return res.status(400).json({ error: 'Nothing to add or remove' });
    }

    // Resolve every tag id once up front rather than per media row.
    const addTagIds = addNames.map((name) => upsertTag(name, body.category));
    const removeTagIds = removeNames
      .map((name) => db.select().from(schema.tags).where(eq(schema.tags.name, name)).get()?.id)
      .filter((id): id is number => id !== undefined)
      .map(resolveSibling);

    // Resolve every media row once too, rather than re-querying inside the loop.
    const rows = mediaRowsByIds(body.ids);
    const failed: BulkFailure[] = [];
    let updated = 0;
    const touched = new Set([...addTagIds, ...removeTagIds]);
    const apply = sqlite.transaction(() => {
      for (const id of body.ids) {
        if (!rows.has(id)) {
          failed.push({ id, error: 'Not found' });
          continue;
        }
        for (const tagId of addTagIds) {
          linkTag(id, tagId, 'user');
          clearVeto(id, tagId);
        }
        for (const tagId of removeTagIds) unlinkTag(id, tagId);
        updated++;
      }
      for (const tagId of recomputeImplied(body.ids.filter((id) => rows.has(id)))) touched.add(tagId);
    });
    apply();
    refreshUsageCounts([...touched]);

    const result: BulkResult = { ok: true, updated, failed };
    res.json(result);
  }),
);

const likeBatchSchema = z.object({
  ids: z.array(z.number().int()).min(1).max(5000),
  liked: z.boolean(),
});

mediaRouter.post(
  '/api/media/like-batch',
  wrap(async (req, res) => {
    const { ids, liked } = likeBatchSchema.parse(req.body);
    const rows = mediaRowsByIds(ids);
    const failed: BulkFailure[] = ids.filter((id) => !rows.has(id)).map((id) => ({ id, error: 'Not found' }));
    const found = ids.filter((id) => rows.has(id));

    // One timestamp for the whole batch rather than one per row: these were liked by a single
    // action, and a shared value keeps "liked at" ordering stable within the selection.
    const likedAt = liked ? Date.now() : null;
    const apply = sqlite.transaction(() => {
      for (const part of chunkIds(found)) {
        db.update(schema.media)
          .set({ liked: liked ? 1 : 0, likedAt })
          .where(inArray(schema.media.id, part))
          .run();
      }
    });
    apply();
    bumpTasteVersion();
    const body: BulkResult = { ok: true, updated: found.length, failed };
    res.json(body);
  }),
);

const renameBatchSchema = z.object({
  items: z
    .array(z.object({ id: z.number().int(), filename: z.string().min(1) }))
    .min(1)
    .max(5000),
});

mediaRouter.post(
  '/api/media/rename-batch',
  wrap(async (req, res) => {
    const { items } = renameBatchSchema.parse(req.body);
    const failed: BulkFailure[] = [];

    // Phase 1: resolve every target path and reject anything unsafe, missing, or colliding —
    // including two items in this same batch aiming at one path.
    const planned: { id: number; from: string; to: string; filename: string }[] = [];
    const claimed = new Set<string>();
    const rows = mediaRowsByIds(items.map((item) => item.id));
    for (const item of items) {
      const row = rows.get(item.id);
      if (!row) {
        failed.push({ id: item.id, error: 'Not found' });
        continue;
      }
      const safeName = safeFilename(item.filename);
      if (!safeName) {
        failed.push({ id: item.id, error: 'Invalid filename' });
        continue;
      }
      if (safeName === row.filename) continue; // no-op, not a failure
      if (!fs.existsSync(row.path)) {
        failed.push({ id: item.id, error: 'Source file missing' });
        continue;
      }
      const newPath = path.join(path.dirname(row.path), safeName);
      if (claimed.has(newPath)) {
        failed.push({ id: item.id, error: 'Two files would end up with the same name' });
        continue;
      }
      // A swap (a→b while b→a) also lands here: refusing is safer than a rename dance.
      if (nameTaken(row.path, newPath)) {
        failed.push({ id: item.id, error: 'A file with that name already exists' });
        continue;
      }
      if (pathIndexed(newPath)) {
        failed.push({ id: item.id, error: 'Another item already has that name' });
        continue;
      }
      claimed.add(newPath);
      planned.push({ id: item.id, from: row.path, to: newPath, filename: safeName });
    }

    // Phase 2: each row follows its own file right away, and a row that can't be updated puts its
    // file back, so a failure never leaves a moved file behind a row pointing at the old path.
    let renamed = 0;
    for (const move of planned) {
      try {
        fs.renameSync(move.from, move.to);
      } catch (err) {
        failed.push({ id: move.id, error: err instanceof Error ? err.message : 'Rename failed' });
        continue;
      }
      try {
        db.update(schema.media)
          .set({ path: move.to, filename: move.filename })
          .where(eq(schema.media.id, move.id))
          .run();
        renamed++;
      } catch (err) {
        fs.renameSync(move.to, move.from);
        failed.push({ id: move.id, error: err instanceof Error ? err.message : 'Rename failed' });
      }
    }

    const body: BulkResult = { ok: true, updated: renamed, failed };
    res.json(body);
  }),
);

mediaRouter.post(
  '/api/media/retag-batch',
  wrap(async (req, res) => {
    const { ids } = idsBody.parse(req.body);
    if (!modelReady()) return res.status(409).json({ error: 'Tagger model not downloaded' });
    const rows = mediaRowsByIds(ids);
    const existing = ids.filter((id) => rows.has(id));
    if (!existing.length) return res.status(404).json({ error: 'Not found' });
    const job = enqueueTagJob(existing, `AI tag: ${existing.length} selected`);
    res.json({ job });
  }),
);

mediaRouter.post(
  '/api/media/thumbnails-batch',
  wrap(async (req, res) => {
    const { ids } = idsBody.parse(req.body);
    const job = enqueueThumbnailRegenerate(ids);
    res.json({ job });
  }),
);

// Prepared once: this runs for every thumbnail, and building the query cost more than running it.
const mediaById = db.select().from(schema.media).where(eq(schema.media.id, sql.placeholder('id'))).prepare();

/** The media row for an `:id` route param; a missing row is a 404, like intParam's 400. */
function mediaOr404(param: string): MediaRow {
  const row = mediaById.get({ id: intParam(param) });
  if (!row) throw Object.assign(new Error('Not found'), { status: 404 });
  return row;
}

function getDetail(id: number): MediaDetail | null {
  const row = sqlite.query(`${MEDIA_SELECT} WHERE m.id = ?`).get(id) as MediaSqlRow | null;
  if (!row) return null;
  const tagRows = sqlite
    .query(
      `SELECT t.name, t.category, t.display_name AS displayName, mt.confidence, mt.source
       FROM media_tags mt JOIN tags t ON t.id = mt.tag_id
       WHERE mt.media_id = ?
       ORDER BY CASE t.category WHEN 'artist' THEN 0 WHEN 'copyright' THEN 1 WHEN 'rating' THEN 2
                WHEN 'character' THEN 3 ELSE 4 END, mt.confidence DESC, t.name`,
    )
    .all(id) as MediaDetail['tags'];
  const boardRows = sqlite
    .query(
      `SELECT b.id, b.name, b.created_at AS createdAt
       FROM board_media bm JOIN boards b ON b.id = bm.board_id
       WHERE bm.media_id = ? ORDER BY b.name`,
    )
    .all(id) as MediaDetail['boards'];
  return { ...rowToMedia(row), tags: tagRows, boards: boardRows, sourceUrl: row.source_url ?? null };
}

mediaRouter.get(
  '/api/media/:id',
  wrap(async (req, res) => {
    const detail = getDetail(intParam(req.params.id));
    if (!detail) return res.status(404).json({ error: 'Not found' });
    res.json(detail);
  }),
);

mediaRouter.get(
  '/api/media/:id/file',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Not found' });
    const servePath = row.type === 'video' ? playablePathFor(row.id, row.path) : row.path;
    // res.sendFile handles Range requests, ETag and conditional GETs.
    sendPrivate(res, servePath, 'max-age=3600');
  }),
);

const renameSchema = z.object({ filename: z.string().min(1) });

mediaRouter.patch(
  '/api/media/:id/rename',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    const id = row.id;
    const safeName = safeFilename(renameSchema.parse(req.body).filename);
    if (!safeName) return res.status(400).json({ error: 'Invalid filename' });
    if (safeName === row.filename) return res.json(getDetail(id));
    const newPath = path.join(path.dirname(row.path), safeName);
    if (nameTaken(row.path, newPath)) return res.status(409).json({ error: 'A file with that name already exists' });
    if (pathIndexed(newPath)) return res.status(409).json({ error: 'Another item already has that name' });
    if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Source file missing' });
    fs.renameSync(row.path, newPath);
    db.update(schema.media).set({ path: newPath, filename: safeName }).where(eq(schema.media.id, id)).run();
    res.json(getDetail(id));
  }),
);

mediaRouter.delete(
  '/api/media/:id',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    const { failed } = await trashMedia([row]);
    if (failed.length) return res.status(500).json({ error: failed[0].error });
    res.json({ ok: true });
  }),
);

mediaRouter.post(
  '/api/media/:id/reveal',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Not found' });
    const proc =
      process.platform === 'win32'
        ? spawn('explorer.exe', [`/select,${row.path}`], { detached: true, stdio: 'ignore' })
        : process.platform === 'darwin'
          ? spawn('open', ['-R', row.path], { detached: true, stdio: 'ignore' })
          : spawn('xdg-open', [path.dirname(row.path)], { detached: true, stdio: 'ignore' });
    proc.on('error', () => {});
    proc.unref();
    res.json({ ok: true });
  }),
);

mediaRouter.get(
  '/api/media/:id/thumbnail',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    const id = row.id;
    // When the thumbnail cache is disabled, serve the original image directly.
    // Videos always need a generated frame (a raw video is not a usable thumbnail).
    if (!thumbnailCacheEnabled() && row.type === 'image') {
      if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Source missing' });
      return sendPrivate(res, row.path, 'max-age=3600');
    }
    const thumb = thumbPathFor(id);
    if (!fs.existsSync(thumb)) {
      if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Source missing' });
      await generateThumbnail(row.path, id, row.type, row.durationSeconds);
      if (row.type === 'video' && row.spriteFrames === null) enqueueSpriteCatchUp(row.libraryId);
    }
    // Lists ask with ?v=<thumb_at>, which changes whenever the thumbnail is rewritten. Any other URL
    // for it is checked again on each use, which costs a 304.
    const current = req.query.v === String(row.thumbAt ?? 0);
    sendPrivate(res, thumb, current ? 'max-age=31536000, immutable' : 'no-cache');
  }),
);

mediaRouter.get(
  '/api/media/:id/sprite',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    // A sprite is part of the thumbnail cache: with the cache off, cards keep their still.
    if (row.type !== 'video' || !thumbnailCacheEnabled()) return res.status(404).json({ error: 'No preview' });
    const sprite = spritePathFor(row.id);
    const sourceThere = fs.existsSync(row.path);
    let frames = row.spriteFrames;
    // An offline source keeps serving the sprite it already has, the way its thumbnail does.
    if (sourceThere ? !hasCurrentSprite(row.id, row.path) : !fs.existsSync(sprite)) {
      if (!sourceThere) return res.status(404).json({ error: 'Source missing' });
      if (!(await generateSprite(row))) return res.status(404).json({ error: 'No preview' });
      frames = SPRITE_FRAMES;
    }
    frames ||= SPRITE_FRAMES;
    res.set('X-Sprite-Frames', String(frames));
    res.set('X-Sprite-Interval', ((row.durationSeconds ?? 0) / frames).toFixed(3));
    // Cards ask with ?v=<sprite_at>, which changes whenever the sprite is rewritten.
    sendPrivate(res, sprite, req.query.v ? 'max-age=31536000, immutable' : 'max-age=3600');
  }),
);

mediaRouter.post(
  '/api/media/:id/thumbnail/regenerate',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    if (!fs.existsSync(row.path)) return res.status(404).json({ error: 'Source missing' });
    await generateThumbnail(row.path, row.id, row.type, row.durationSeconds);
    if (row.type === 'video' && thumbnailCacheEnabled()) void generateSprite(row);
    res.json({ ok: true });
  }),
);

const tagsPatchSchema = z.object({
  add: z.array(z.string().min(1)).default([]),
  remove: z.array(z.string().min(1)).default([]),
  category: z.enum(TAG_CATEGORIES).default('user'),
  // Change an existing tag's global category: { name -> category }.
  setCategory: z.record(z.string(), z.enum(TAG_CATEGORIES)).optional(),
});

mediaRouter.patch(
  '/api/media/:id/tags',
  wrap(async (req, res) => {
    const id = mediaOr404(req.params.id).id;
    const body = tagsPatchSchema.parse(req.body);
    const touched: number[] = [];
    for (const raw of body.add) {
      const name = normalizeTagName(raw);
      if (!name) continue;
      const tagId = upsertTag(name, body.category);
      linkTag(id, tagId, 'user');
      clearVeto(id, tagId);
      touched.push(tagId);
    }
    for (const raw of body.remove) {
      const name = normalizeTagName(raw);
      const tag = db.select().from(schema.tags).where(eq(schema.tags.name, name)).get();
      if (!tag) continue;
      const tagId = resolveSibling(tag.id);
      unlinkTag(id, tagId);
      touched.push(tagId);
    }
    touched.push(...recomputeImplied([id]));
    if (body.setCategory) {
      for (const [rawName, category] of Object.entries(body.setCategory)) {
        const name = normalizeTagName(rawName);
        db.update(schema.tags).set({ category }).where(eq(schema.tags.name, name)).run();
      }
    }
    refreshUsageCounts(touched);
    res.json(getDetail(id));
  }),
);

const likeSchema = z.object({ liked: z.boolean() });

mediaRouter.patch(
  '/api/media/:id/like',
  wrap(async (req, res) => {
    const id = mediaOr404(req.params.id).id;
    const { liked } = likeSchema.parse(req.body);
    db.update(schema.media)
      .set({ liked: liked ? 1 : 0, likedAt: liked ? Date.now() : null })
      .where(eq(schema.media.id, id))
      .run();
    bumpTasteVersion();
    res.json(getDetail(id));
  }),
);

mediaRouter.get(
  '/api/media/:id/similar',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    const id = row.id;

    // Exact duplicates: same cheap content hash (size + first 4 MB).
    const duplicates = row.contentHash
      ? (sqlite
          .query(`${MEDIA_SELECT} WHERE m.content_hash = ? AND m.id != ? LIMIT 24`)
          .all(row.contentHash, id) as MediaSqlRow[]).map(rowToMedia)
      : [];

    // Visual similarity: perceptual-hash hamming distance (images only).
    const dupIds = new Set(duplicates.map((d) => d.id));
    const similar: SimilarResponse['similar'] = [];
    if (row.perceptualHash) {
      // Candidates are narrowed by perceptual-hash bands before any distance is computed: one probe per
      // band, answered from the band's index alone. UNION ALL rather than an OR chain, which SQLite
      // planned through the media type index. See lib/phashBands.ts for the recall tradeoff this accepts.
      const bands = phashBands(row.perceptualHash);
      const candidates = sqlite
        .query(
          bands
            .map((_, i) => `SELECT id, perceptual_hash FROM media WHERE phash_b${i} = ? AND type = 'image'`)
            .join(' UNION ALL '),
        )
        .values(...bands) as [number, string | null][];
      // One entry per item: a close match shares several bands.
      const distances = new Map<number, number>();
      for (const [candidate, hash] of candidates) {
        if (!hash || candidate === id || dupIds.has(candidate) || distances.has(candidate)) continue;
        const dist = hammingDistance(row.perceptualHash, hash);
        if (dist <= 10) distances.set(candidate, dist);
      }
      const nearest = [...distances].sort((a, b) => a[1] - b[1] || a[0] - b[0]).slice(0, 12);
      similar.push(...mediaInOrder(nearest.map(([near]) => near)).map(rowToMedia));
    }

    const body: SimilarResponse = { duplicates, similar };
    res.json(body);
  }),
);

mediaRouter.post(
  '/api/media/:id/retag',
  wrap(async (req, res) => {
    const row = mediaOr404(req.params.id);
    if (!modelReady()) return res.status(409).json({ error: 'Tagger model not downloaded' });
    const job = enqueueTagJob([row.id], `AI tag: ${row.filename}`, row.libraryId);
    res.json({ job });
  }),
);

/**
 * An open shorter than this is a skip, not a view: counting it put every item you flicked past
 * into the taste profile and sank it as "seen".
 */
export const MIN_VIEW_SECONDS = 2;

const progressSchema = z.object({
  progress: z.number().min(0).max(1).optional(),
  view: z.boolean().optional(),
  // How long the item had been open when the view was reported. Clients that predate it send a
  // bare view on open, which still counts.
  openSeconds: z.number().min(0).optional(),
  watchedDelta: z.number().min(0).max(60).optional(),
  // Dwell is flushed on close/tab-hide, so a single delta can be much longer than a video tick.
  dwellDelta: z.number().min(0).max(3600).optional(),
});

mediaRouter.patch(
  '/api/media/:id/progress',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    const body = progressSchema.parse(req.body);
    const view = body.view && (body.openSeconds === undefined || body.openSeconds >= MIN_VIEW_SECONDS);
    if (!view && body.progress === undefined && !body.watchedDelta && !body.dwellDelta) return res.json({ ok: true });
    const updates: Record<string, unknown> = { lastViewedAt: Date.now() };
    if (body.progress !== undefined) updates.viewProgress = body.progress;
    if (view) updates.viewCount = sql`${schema.media.viewCount} + 1`;
    if (body.watchedDelta) updates.watchedSeconds = sql`${schema.media.watchedSeconds} + ${body.watchedDelta}`;
    if (body.dwellDelta) updates.dwellSeconds = sql`${schema.media.dwellSeconds} + ${body.dwellDelta}`;
    db.update(schema.media).set(updates).where(eq(schema.media.id, id)).run();
    // Views, watch time and dwell all feed the Discover taste profile.
    bumpTasteVersion();
    res.json({ ok: true });
  }),
);
