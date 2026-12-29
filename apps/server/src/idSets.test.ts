import { describe, expect, test } from 'bun:test';
import { useTestConfig } from './testConfig';

useTestConfig('idsets', { port: 18793 });

const { db, sqlite, schema } = await import('./db');
const { changeStamp, idSet, IdSet, matchingMedia, shuffleKey, SHUFFLE_RANGE, topByKey } = await import('./lib/idSets');
const { inOrder } = await import('./lib/mediaOrder');
const { scoreNative } = await import('./lib/nativeVectors');
const { packFloat16, unpackFloat16 } = await import('./lib/vectors');

const library = db.insert(schema.libraries).values({ name: 'ids', createdAt: 1 }).returning().get();
let added = 0;
const addMedia = (values: Partial<typeof schema.media.$inferInsert> = {}) => {
  const n = added++;
  return db
    .insert(schema.media)
    .values({
      libraryId: library.id,
      source: 'folder',
      path: `/nowhere/${n}.png`,
      filename: `${n}.png`,
      type: 'image',
      sizeBytes: (n * 7919) % 1000,
      createdAt: n,
      ...values,
    })
    .returning()
    .get().id;
};
const tag = db.insert(schema.tags).values({ name: 'common' }).returning().get();
const tagged = {
  sql: 'SELECT media_id AS id FROM media_tags WHERE tag_id = ?',
  params: [tag.id],
  kinds: ['links' as const],
};
const link = (mediaId: number) => db.insert(schema.mediaTags).values({ mediaId, tagId: tag.id }).run();

describe('shuffleKey', () => {
  test('matches exact integer arithmetic for any id and seed', () => {
    const P = BigInt(SHUFFLE_RANGE);
    for (const seed of [0, 1, 7, -5, 2147483646, 2147483647, -2147483648, 9_007_199_254_740_991]) {
      const key = shuffleKey(seed);
      for (const id of [1, 2, 3, 1234, 65535, 65536, 8_162_000, 2_147_483_646]) {
        const k = (BigInt(id) * 1103515245n + (BigInt(seed) % P)) % P;
        expect(key(id)).toBe(Number((k * k) % P));
      }
    }
  });
});

describe('topByKey', () => {
  test('pages through the same order as a full sort, both ways, ties by id', () => {
    const ids = Int32Array.from({ length: 500 }, (_, i) => i + 1);
    const key = (id: number) => (id * 37) % 23;
    for (const dir of ['asc', 'desc'] as const) {
      const sorted = [...ids].sort((a, b) => (key(a) - key(b) || a - b) * (dir === 'asc' ? 1 : -1));
      const seen: number[] = [];
      for (;;) {
        const last = seen.at(-1);
        const page = topByKey(ids, key, dir, 60, last === undefined ? undefined : { id: last, key: key(last) });
        seen.push(...page.map((r) => r.id));
        if (page.length < 60) break;
      }
      expect(seen).toEqual(sorted);
      expect(topByKey(ids, key, dir, 1000).map((r) => r.id)).toEqual(sorted);
    }
  });
});

describe('cached sets', () => {
  test('follow every write that changes what they hold', () => {
    const a = addMedia();
    const b = addMedia({ type: 'video' });
    link(a);
    const videos = () => [...matchingMedia([tagged], ['m.type = ?'], ['video']).ids];
    expect([...idSet(tagged).ids]).toEqual([a]);
    expect(videos()).toEqual([]);
    link(b);
    expect([...idSet(tagged).ids]).toEqual([a, b]);
    expect(videos()).toEqual([b]);
    sqlite.query(`UPDATE media SET type = 'video' WHERE id = ?`).run(a);
    expect(videos()).toEqual([a, b]);
    sqlite.query('DELETE FROM media_tags WHERE media_id = ?').run(a);
    expect(videos()).toEqual([b]);
  });

  test('leave out a tag link whose media row is gone', () => {
    link(987_654);
    expect(idSet(tagged).has(987_654)).toBe(true);
    expect(matchingMedia([tagged], [], []).has(987_654)).toBe(false);
  });

  test('watching something does not throw them away', () => {
    const id = addMedia();
    const before = changeStamp('ids', 'attrs', 'names', 'links', 'boards');
    sqlite.query('UPDATE media SET view_progress = 0.5, last_viewed_at = 5, dwell_seconds = 9 WHERE id = ?').run(id);
    expect(changeStamp('ids', 'attrs', 'names', 'links', 'boards')).toBe(before);
  });

  test('membership', () => {
    const set = new IdSet(Int32Array.from([1, 31, 32, 63, 64, 1000]));
    expect([0, 1, 30, 31, 32, 33, 64, 999, 1000, 1001, 5_000_000].filter((id) => set.has(id))).toEqual([
      1, 31, 32, 64, 1000,
    ]);
  });
});

test('a broad filter walks the same order as sorting its matches, even when they sit at the far end', () => {
  sqlite.transaction(() => {
    for (let i = 0; i < 2600; i++) addMedia();
  })();
  const all = sqlite.query('SELECT id, created_at, size_bytes, lower(filename) AS name FROM media').all() as {
    id: number;
    created_at: number;
    size_bytes: number;
    name: string;
  }[];
  // Over the size where matches stop being looked up one by one, and all of them the oldest items.
  const old = new IdSet(
    Int32Array.from(
      all.filter((m) => m.created_at < 1800),
      (m) => m.id,
    ),
  );
  for (const [sort, column] of [
    ['recent', 'created_at'],
    ['size', 'size_bytes'],
    ['name', 'name'],
  ] as const) {
    for (const dir of ['asc', 'desc'] as const) {
      const sign = dir === 'asc' ? 1 : -1;
      const expected = all
        .filter((m) => old.has(m.id))
        .sort((a, b) => (a[column] < b[column] ? -sign : a[column] > b[column] ? sign : sign * (a.id - b.id)))
        .map((m) => m.id);
      const order = { sort, dir, seed: 1 };
      const first = inOrder(old, order, 60);
      const second = inOrder(old, { ...order, libraryId: library.id }, 60, first.at(-1));
      expect([...first, ...second].map((r) => r.id)).toEqual(expected.slice(0, 120));
      expect(inOrder(old, order, 2 ** 31).map((r) => r.id)).toEqual(expected);
    }
  }
});

// Needs apps/server/native/build.sh to have run; the app does without it.
test.skipIf(!scoreNative)('native scores match the JavaScript ones', () => {
  for (const dims of [4, 16, 37, 512]) {
    const rows = Array.from({ length: 50 }, (_, r) =>
      Float32Array.from({ length: dims }, (_, d) => Math.sin(r * 31 + d)),
    );
    const query = Float32Array.from({ length: dims }, (_, d) => Math.cos(d));
    const halves = new Uint16Array(50 * dims);
    rows.forEach((row, r) => new Uint8Array(halves.buffer, r * dims * 2, dims * 2).set(packFloat16(row)));
    const scores = new Float64Array(50);
    scoreNative!(halves, query, 50, dims, scores);
    rows.forEach((row, r) => {
      const stored = unpackFloat16(packFloat16(row));
      expect(scores[r]).toBeCloseTo(
        stored.reduce((sum, v, d) => sum + v * query[d], 0),
        3,
      );
    });
  }
});
