import type { SQLQueryBindings } from 'bun:sqlite';
import { sqlite } from '../db';

/**
 * Which media match a filter, kept in memory between requests. Finding the matches is the slow part of
 * a tag or text search, and every page of a scroll, its total and the next filter on top of it need the
 * same ones. Counters written by triggers say when a set is out of date, so no write path has to
 * remember to clear anything.
 */

/**
 * `ids`: media added or removed. `attrs`: library, type or like changed. `names`: path or filename.
 * `links`: a tag put on or taken off an item. `boards`: board contents.
 *
 * TEMP, like the table they write: only this connection writes the database.
 */
type Change = 'ids' | 'attrs' | 'names' | 'links' | 'boards';

const TRIGGERS: [Change, string][] = [
  ['ids', 'INSERT ON main.media'],
  ['ids', 'DELETE ON main.media'],
  ['attrs', 'UPDATE OF library_id, type, liked ON main.media'],
  ['names', 'UPDATE OF path, filename ON main.media'],
  ['links', 'INSERT ON main.media_tags'],
  ['links', 'DELETE ON main.media_tags'],
  ['boards', 'INSERT ON main.board_media'],
  ['boards', 'DELETE ON main.board_media'],
];
sqlite.exec(`
  CREATE TEMP TABLE changes_seen (ids INTEGER, attrs INTEGER, names INTEGER, links INTEGER, boards INTEGER);
  INSERT INTO changes_seen VALUES (0, 0, 0, 0, 0);
  ${TRIGGERS.map(
    ([kind, on], i) =>
      `CREATE TEMP TRIGGER changes_seen_${i} AFTER ${on} BEGIN UPDATE changes_seen SET ${kind} = ${kind} + 1; END;`,
  ).join('\n')}
`);
const readChanges = sqlite.prepare('SELECT * FROM changes_seen');

/** A value that differs whenever anything in `kinds` has changed since it was last read. */
export function changeStamp(...kinds: Change[]): string {
  const row = readChanges.get() as Record<Change, number>;
  return kinds.map((k) => row[k]).join('.');
}

export class IdSet {
  private bits: Uint32Array | null = null;

  /** `ids` must be distinct. */
  constructor(readonly ids: Int32Array) {}

  get size(): number {
    return this.ids.length;
  }

  has(id: number): boolean {
    this.bits ??= this.buildBits();
    return ((this.bits[id >>> 5] ?? 0) & (1 << (id & 31))) !== 0;
  }

  private buildBits(): Uint32Array {
    let max = 0;
    for (const id of this.ids) if (id > max) max = id;
    const bits = new Uint32Array((max >>> 5) + 1);
    for (const id of this.ids) bits[id >>> 5] |= 1 << (id & 31);
    return bits;
  }

  filter(keep: (id: number) => boolean): IdSet {
    return new IdSet(this.ids.filter(keep));
  }
}

/** Runs a query whose only column is `id`. As one string: a row object per id takes twice as long. */
function selectIds(sql: string, params: SQLQueryBindings[]): IdSet {
  const [[text]] = sqlite.query(`SELECT group_concat(id) FROM (${sql})`).values(...params) as [[string | null]];
  if (!text) return new IdSet(new Int32Array(0));
  const ids = new Int32Array((text.length >> 1) + 1);
  let n = 0;
  let id = 0;
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    if (code === 44) {
      ids[n++] = id;
      id = 0;
    } else id = id * 10 + code - 48;
  }
  ids[n++] = id;
  return new IdSet(ids.slice(0, n));
}

const cache = new Map<string, { stamp: string; value: unknown }>();
/** A Discover profile alone reads up to 240 tags. */
const CACHE_SIZE = 400;

/** `compute()`, reused until something in `kinds` changes. */
export function cachedUntil<T>(key: string, kinds: Change[], compute: () => T): T {
  const stamp = changeStamp(...kinds);
  const hit = cache.get(key);
  cache.delete(key);
  const entry = hit?.stamp === stamp ? hit : { stamp, value: compute() };
  // Re-inserted on every use, so the first key is always the least recently used.
  cache.set(key, entry);
  if (cache.size > CACHE_SIZE) cache.delete(cache.keys().next().value!);
  return entry.value as T;
}

export interface IdQuery {
  /** Selects distinct media ids, as `id`. */
  sql: string;
  params: SQLQueryBindings[];
  /** What can change the answer. With `ids` among them, it only ever holds media that exist. */
  kinds: Change[];
}

export const allMedia: IdQuery = { sql: 'SELECT id FROM media', params: [], kinds: ['ids'] };

export function idSet({ sql, params, kinds }: IdQuery): IdSet {
  return cachedUntil(`${sql}\n${JSON.stringify(params)}`, kinds, () => selectIds(sql, params));
}

/** Below this many candidates, checking them one by one beats reading a whole library's ids. */
const FEW = 1000;

/** Media in every one of `lookups` that also meet `conds`, a WHERE on `media m`. */
export function matchingMedia(lookups: IdQuery[], conds: string[], params: SQLQueryBindings[]): IdSet {
  const where = conds.join(' AND ');
  const plain: IdQuery | null = conds.length
    ? { sql: `SELECT m.id FROM media m WHERE ${where}`, params, kinds: ['ids', 'attrs'] }
    : null;
  if (!lookups.length) return idSet(plain ?? allMedia);

  const key = `match\n${JSON.stringify([lookups.map((l) => [l.sql, l.params]), where, params])}`;
  const kinds = [...new Set<Change>([...lookups.flatMap((l) => l.kinds), 'ids', 'attrs'])];
  return cachedUntil(key, kinds, () => {
    const [first, ...rest] = lookups.map(idSet).sort((a, b) => a.size - b.size);
    const found = rest.length ? first.filter((id) => rest.every((s) => s.has(id))) : first;
    if (plain && found.size <= FEW) {
      return selectIds(`SELECT m.id FROM media m WHERE m.id IN (SELECT value FROM json_each(?)) AND ${where}`, [
        `[${found.ids.join(',')}]`,
        ...params,
      ]);
    }
    // Nothing stops a tag link from outliving its media row.
    if (!plain && lookups.some((l) => l.kinds.includes('ids'))) return found;
    const allowed = idSet(plain ?? allMedia);
    return found.filter((id) => allowed.has(id));
  });
}

/** Every shuffleKey() value is below this prime. */
export const SHUFFLE_RANGE = 2147483647;

/** `x mod SHUFFLE_RANGE` for a whole 0 <= x < 2^53. The range is 2^31 - 1, so the high bits just add on. */
function modRange(x: number): number {
  const high = Math.floor(x / 2147483648);
  const r = high + (x - high * 2147483648);
  return r >= SHUFFLE_RANGE ? (r >= 2 * SHUFFLE_RANGE ? modRange(r) : r - SHUFFLE_RANGE) : r;
}

/** a * b mod SHUFFLE_RANGE for a, b below 2^31, in steps that a double holds exactly. */
function mulRange(a: number, b: number): number {
  const high = b >>> 16;
  return modRange(modRange(a * high) * 65536 + a * (b & 0xffff));
}

/**
 * A pseudo-random number that is stable per id and seed. Squared, because a plain multiply-and-add
 * modulo a prime only rotates one fixed circle of items: each shuffle started somewhere else on it, but
 * every picture was always followed by the same one.
 */
export function shuffleKey(seed: number): (id: number) => number {
  const s = Math.trunc(seed) % SHUFFLE_RANGE;
  const offset = s < 0 ? s + SHUFFLE_RANGE : s;
  return (id) => {
    const k = modRange(mulRange(modRange(id), 1103515245) + offset);
    return mulRange(k, k);
  };
}

export interface Ranked {
  id: number;
  key: number;
}

/**
 * The first `limit` of `ids` in (key, id) order that come after `after`. One pass with a bounded
 * insertion instead of sorting everything.
 */
export function topByKey(
  ids: Int32Array,
  keyOf: (id: number) => number,
  order: 'asc' | 'desc',
  limit: number,
  after?: Ranked,
): Ranked[] {
  const sign = order === 'asc' ? 1 : -1;
  const before = (ka: number, ia: number, kb: number, ib: number) =>
    (ka === kb ? sign * (ia - ib) : sign * (ka - kb)) < 0;
  if (limit >= ids.length) {
    return Array.from(ids, (id) => ({ id, key: keyOf(id) }))
      .filter((r) => !after || before(after.key, after.id, r.key, r.id))
      .sort((a, b) => (before(a.key, a.id, b.key, b.id) ? -1 : 1));
  }
  const top: Ranked[] = [];
  let worst = 0;
  let worstId = 0;
  for (let i = 0; i < ids.length; i++) {
    const id = ids[i];
    const key = keyOf(id);
    if (top.length === limit && !before(key, id, worst, worstId)) continue;
    if (after && !before(after.key, after.id, key, id)) continue;
    if (top.length === limit) top.pop();
    let lo = 0;
    let hi = top.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (before(top[mid].key, top[mid].id, key, id)) lo = mid + 1;
      else hi = mid;
    }
    top.splice(lo, 0, { id, key });
    ({ key: worst, id: worstId } = top[top.length - 1]);
  }
  return top;
}
