import type { SQLQueryBindings } from 'bun:sqlite';
import { sqlite } from '../db';
import { IdSet, shuffleKey, topByKey } from './idSets';

export interface MediaOrder {
  sort: 'recent' | 'name' | 'size' | 'random';
  dir: 'asc' | 'desc';
  seed: number;
  /** Set when only this library's media can match: its own index is then the shorter walk. */
  libraryId?: number;
}

/** Where a page stopped: the sort key and id of its last item. */
export interface PageKey {
  id: number;
  key: string | number | null;
}

const SORTS = {
  recent: { key: 'm.created_at', index: 'created' },
  name: { key: 'lower(m.filename)', index: 'name' },
  size: { key: 'm.size_bytes', index: 'size' },
};

/** Up to this many matches are cheaper to look up and sort than to find by walking an index. */
const FEW = 1500;

function selectKeys(
  order: MediaOrder & { sort: keyof typeof SORTS },
  limit: number,
  after?: PageKey,
  among?: IdSet,
): PageKey[] {
  const { key, index } = SORTS[order.sort];
  const conds: string[] = [];
  const params: SQLQueryBindings[] = [];
  if (among) {
    conds.push('m.id IN (SELECT value FROM json_each(?))');
    params.push(`[${among.ids.join(',')}]`);
  } else if (order.libraryId !== undefined) {
    conds.push('m.library_id = ?');
    params.push(order.libraryId);
  }
  if (after) {
    conds.push(`(${key}, m.id) ${order.dir === 'asc' ? '>' : '<'} (?, ?)`);
    params.push(after.key, after.id);
  }
  // Named, because SQLite has no statistics here and picks a filter's index over the sort's.
  const hint = among ? '' : `INDEXED BY media_${order.libraryId === undefined ? '' : 'library_'}${index}_idx`;
  const rows = sqlite
    .query(
      `SELECT m.id, ${key} AS sort_key FROM media m ${hint}
       ${conds.length ? `WHERE ${conds.join(' AND ')}` : ''}
       ORDER BY sort_key ${order.dir}, m.id ${order.dir} LIMIT ?`,
    )
    .values(...params, limit) as [number, string | number][];
  return rows.map(([id, sortKey]) => ({ id, key: sortKey }));
}

/**
 * The first `limit` media of `matches` (every one, or the library's, when null) in `order`, after `after`.
 *
 * A broad filter walks the sort's index and keeps what matches: a tag on half the library fills a page
 * of 60 from about 120 index entries, where sorting its matches read a row for each of them.
 */
export function inOrder(matches: IdSet | null, order: MediaOrder, limit: number, after?: PageKey): PageKey[] {
  const { sort } = order;
  if (sort === 'random') {
    if (!matches) throw new Error('a random order needs the ids it shuffles');
    const from = after && { id: after.id, key: Number(after.key) };
    return topByKey(matches.ids, shuffleKey(order.seed), order.dir, limit, from);
  }
  const sorted = { ...order, sort };
  if (!matches) return selectKeys(sorted, limit, after);
  if (!matches.size) return [];
  if (matches.size <= FEW) return selectKeys(sorted, limit, after, matches);

  const { c: total } = sqlite.query('SELECT COUNT(*) AS c FROM media').get() as { c: number };
  // Half as much again as an even spread needs. Matches bunched up elsewhere cost further rounds.
  let step = Math.min(total, Math.ceil(((limit * total) / matches.size) * 1.5) + 20);
  const page: PageKey[] = [];
  for (;;) {
    const walked = selectKeys(sorted, step, after);
    for (const row of walked) {
      if (!matches.has(row.id)) continue;
      page.push(row);
      if (page.length === limit) return page;
    }
    if (walked.length < step) return page;
    after = walked[walked.length - 1];
    step = Math.min(total, step * 4);
  }
}
