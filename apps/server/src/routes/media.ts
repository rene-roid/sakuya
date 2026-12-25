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
import { rowToMedia, countMedia, MEDIA_SELECT, type MediaSqlRow } from '../lib/rowToMedia';
import { likeContains, shuffleSql } from '../lib/sql';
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
  conds: string[];
  params: SQLQueryBindings[];
  /** Matches are looked up in another table (tags, search, a board), so finding them is the slow part. */
  byLookup: boolean;
}

/**
 * WHERE fragments + bound params for a filter query. Shared by the paginated list and by
 * `/api/media/ids`, so "select all matching" can never drift from what the grid shows.
 */
function buildMediaFilter(query: MediaFilterQuery): MediaFilter {
  // A merged tag's old name finds what it was merged into.
  const tagNames = canonicalTagNames([...new Set((query.tags ?? '').split(',').map(normalizeTagName).filter(Boolean))]);

  const conds: string[] = [];
  const params: SQLQueryBindings[] = [];
  if (query.libraryId !== undefined) {
    conds.push('m.library_id = ?');
    params.push(query.libraryId);
  }
  if (query.boardId !== undefined) {
    conds.push('m.id IN (SELECT bm.media_id FROM board_media bm WHERE bm.board_id = ?)');
    params.push(query.boardId);
  }
  if (query.type) {
    conds.push('m.type = ?');
    params.push(query.type);
  }
  if (query.liked) {
    conds.push('m.liked = 1');
  }
  // Repeated ?q= params are ANDed, so several free-text terms can narrow one search. They go
  // into a single MATCH rather than one subquery per term, so the index is walked once.
  const qTerms = (Array.isArray(query.q) ? query.q : query.q ? [query.q] : [])
    .map((t) => t.trim())
    .filter(Boolean);
  const spaced = qTerms.filter((t) => !UNSPACED.test(t));
  if (spaced.length) {
    conds.push('m.id IN (SELECT rowid FROM media_fts WHERE media_fts MATCH ?)');
    params.push(ftsMatchExpr(spaced, siblingTargetName));
  }
  for (const word of qTerms.filter((t) => UNSPACED.test(t)).flatMap(wordsOf)) {
    const inText = `path LIKE ? ESCAPE '\\' OR tags LIKE ? ESCAPE '\\'`;
    const target = siblingTargetName(normalizeTagName(word));
    conds.push(`m.id IN (SELECT rowid FROM media_fts WHERE ${inText}${target ? ' OR tags LIKE ?' : ''})`);
    params.push(likeContains(word), likeContains(word), ...(target ? [`%${target}%`] : []));
  }
  if (tagNames.length) {
    const withTag = 'SELECT media_id FROM media_tags WHERE tag_id = (SELECT id FROM tags WHERE name = ?)';
    conds.push(`m.id IN (${tagNames.map(() => withTag).join(' INTERSECT ')})`);
    params.push(...tagNames);
  }
  return { conds, params, byLookup: query.boardId !== undefined || qTerms.length > 0 || tagNames.length > 0 };
}

/** Deterministic sort key per mode; random uses a seeded hash so pagination stays stable. */
function sortKeyExpr(query: MediaFilterQuery): string {
  return query.sort === 'name'
    ? 'lower(m.filename)'
    : query.sort === 'size'
      ? 'm.size_bytes'
      : query.sort === 'random'
        ? shuffleSql('m.id', query.seed)
        : 'm.created_at';
}

function sortDir(query: MediaFilterQuery): 'asc' | 'desc' {
  return query.dir ?? (query.sort === 'name' ? 'asc' : 'desc');
}

/**
 * No index holds the name or size order, so those sorts read every match anyway. Going through an
 * index on a filter that matches much of the table is then slower than reading the table in order.
 */
function scanHint(query: MediaFilterQuery): string {
  const broad = (query.libraryId !== undefined) !== (query.type !== undefined) && !query.liked;
  return broad && (query.sort === 'name' || query.sort === 'size') ? 'NOT INDEXED' : '';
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
      const { info, ranking } = await describeSearch(describe, buildMediaFilter(query), !after);
      const page = topAfter(ranking, query.limit, after);
      const rows = page.length
        ? (sqlite
            .query(`${MEDIA_SELECT} WHERE m.id IN (${page.map(() => '?').join(',')})`)
            .all(...page.map((r) => r.id)) as MediaSqlRow[])
        : [];
      const byId = new Map(rows.map((r) => [r.id, rowToMedia(r)]));
      const last = page[page.length - 1];
      const body: MediaListResponse = {
        items: page.map((r) => byId.get(r.id)).filter((m) => m !== undefined),
        nextCursor: page.length === query.limit ? encodeCursor([last.score, last.id]) : null,
        total: after ? null : ranking.ids.length,
        semantic: info,
      };
      return res.json(body);
    }
    const dir = sortDir(query);
    const { conds, params, byLookup } = buildMediaFilter(query);
    const keyExpr = sortKeyExpr(query);

    // The count describes the filter, not the page, so only the first request of a result set
    // pays for it. Infinite scroll fetches page after page with identical filters, and a full
    // filtered COUNT(*) was the most expensive part of each of those fetches; the client keeps
    // the total it got from page one. A lookup filter finds its matches once, for page and count.
    const countInPage = !query.cursor && byLookup;

    const pageConds = [...conds];
    const pageParams = [...params];
    if (query.cursor) {
      const [key, id] = decodeCursor(query.cursor);
      pageConds.push(`(${keyExpr}, m.id) ${dir === 'asc' ? '>' : '<'} (?, ?)`);
      pageParams.push(key, id);
    }

    // Rank on narrow rows, then fetch full rows for the page only: with m.* and the tag_count
    // subquery in the ranking select, SQLite built every matching row before LIMIT kept 60.
    const order = dir === 'asc' ? 'ASC' : 'DESC';
    const matches = `
        SELECT m.id AS id, ${keyExpr} AS sort_key
        FROM media m ${scanHint(query)}
        ${pageConds.length ? 'WHERE ' + pageConds.join(' AND ') : ''}`;
    const sql = `
      WITH ${countInPage ? `hit AS MATERIALIZED (${matches}), page AS (SELECT id, sort_key FROM hit` : `page AS (${matches}`}
        ORDER BY sort_key ${order}, id ${order}
        LIMIT ?
      )
      SELECT m.*, page.sort_key, l.name AS library_name,
             (SELECT COUNT(*) FROM media_tags mt WHERE mt.media_id = m.id) AS tag_count
             ${countInPage ? ', (SELECT COUNT(*) FROM hit) AS total' : ''}
      FROM page
      JOIN media m ON m.id = page.id
      LEFT JOIN libraries l ON l.id = m.library_id
      ORDER BY page.sort_key ${order}, m.id ${order}`;
    const rows = sqlite.query(sql).all(...pageParams, query.limit) as (MediaSqlRow & { total?: number })[];
    const total = query.cursor ? null : countInPage ? (rows[0]?.total ?? 0) : countMedia(conds, params);

    let nextCursor: string | null = null;
    if (rows.length === query.limit) {
      const last = rows[rows.length - 1];
      nextCursor = encodeCursor([last.sort_key, last.id]);
    }
    const body: MediaListResponse = { items: rows.map(rowToMedia), nextCursor, total };
    res.json(body);
  }),
);

// Must stay ahead of `/api/media/:id` — otherwise "ids" is parsed as an id and 400s.
mediaRouter.get(
  '/api/media/ids',
  wrap(async (req, res) => {
    const query = filterSchema.parse(req.query);
    const { conds, params } = buildMediaFilter(query);
    const describe = query.describe?.trim();
    if (describe) {
      const { ranking } = await describeSearch(describe, { conds, params });
      const ids = sortScores(ranking).map((r) => r.id);
      return res.json({ ids, total: ids.length } satisfies MediaIdsResponse);
    }
    const keyExpr = sortKeyExpr(query);
    const dir = sortDir(query);
    const rows = sqlite
      .query(
        `SELECT m.id FROM media m ${scanHint(query)}
         ${conds.length ? 'WHERE ' + conds.join(' AND ') : ''}
         ORDER BY ${keyExpr} ${dir === 'asc' ? 'ASC' : 'DESC'}, m.id ${dir === 'asc' ? 'ASC' : 'DESC'}`,
      )
      .all(...params) as { id: number }[];
    const body: MediaIdsResponse = { ids: rows.map((r) => r.id), total: rows.length };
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
      // Candidates are narrowed by perceptual-hash bands before any distance is computed.
      // Written as a UNION of single-band lookups rather than an OR chain on purpose: with an OR,
      // SQLite planned the whole thing through the media type index and never touched the band indexes.
      // This form gives eight covering-index probes, taking a viewer open from ~146ms to ~11ms on
      // a 30k-image library. See lib/phashBands.ts for the recall tradeoff this accepts.
      const bands = phashBands(row.perceptualHash);
      const bandUnion = bands.map((_, i) => `SELECT id FROM media WHERE phash_b${i} = ?`).join(' UNION ');
      const candidates = sqlite
        .query(
          `SELECT id, perceptual_hash AS hash FROM media
           WHERE id IN (${bandUnion}) AND type = 'image' AND perceptual_hash IS NOT NULL AND id != ?`,
        )
        .all(...bands, id) as { id: number; hash: string }[];
      const scored: { id: number; dist: number }[] = [];
      for (const cand of candidates) {
        if (dupIds.has(cand.id)) continue;
        const dist = hammingDistance(row.perceptualHash, cand.hash);
        if (dist <= 10) scored.push({ id: cand.id, dist });
      }
      scored.sort((a, b) => a.dist - b.dist);
      const fullRow = sqlite.query(`${MEDIA_SELECT} WHERE m.id = ?`);
      for (const s of scored.slice(0, 12)) similar.push(rowToMedia(fullRow.get(s.id) as MediaSqlRow));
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
