import { expect, test } from 'bun:test';
import { Database } from 'bun:sqlite';
import fs from 'node:fs';
import path from 'node:path';
import { useTestConfig } from './testConfig';

const dataDir = useTestConfig('restore-backup');
const file = path.join(dataDir, 'tbge.db');
const backup = path.join(dataDir, 'backup.db');
const killedLog = path.join(dataDir, 'killed.db-wal');

// A backup, changes made after it, and a server that was killed: its last changes are only in the log.
const live = new Database(file, { create: true });
live.exec(`PRAGMA journal_mode = WAL;
CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 5000)
INSERT INTO settings SELECT 'before-' || i, hex(randomblob(20)) FROM n;`);
live.exec(`VACUUM INTO '${backup}'`);
live.exec(`DELETE FROM settings WHERE rowid % 3 = 0; PRAGMA wal_checkpoint(TRUNCATE);
INSERT INTO settings VALUES ('after', '1'); DELETE FROM settings WHERE rowid % 50 = 1;`);
fs.copyFileSync(`${file}-wal`, killedLog);
live.close();

// What Settings says to do: copy the backup over the database.
fs.copyFileSync(backup, file);
fs.renameSync(killedLog, `${file}-wal`);

const { sqlite } = await import('./db');

test('a backup restored after a crash is not overwritten by the log of the database it replaces', () => {
  expect(sqlite.query('PRAGMA integrity_check').all()).toEqual([{ integrity_check: 'ok' }]);
  expect(sqlite.query(`SELECT COUNT(*) AS c FROM settings WHERE key LIKE 'before-%'`).get()).toEqual({ c: 5000 });
  expect(sqlite.query(`SELECT * FROM settings WHERE key = 'after'`).get()).toBeNull();
});

test('the log of the database in use is kept', async () => {
  const { dropForeignLog } = await import('./lib/storage');
  sqlite.exec(`INSERT INTO settings (key, value) VALUES ('fresh', '1')`);
  const size = fs.statSync(`${file}-wal`).size;
  expect(size).toBeGreaterThan(0);
  dropForeignLog(file);
  expect(fs.statSync(`${file}-wal`).size).toBe(size);
});
