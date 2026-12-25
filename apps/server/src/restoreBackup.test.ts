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
fs.renameSync(killedLog, `${file}-wal`);
fs.copyFileSync(backup, file);

const { sqlite } = await import('./db');
const { dropForeignLog } = await import('./lib/storage');

test('a backup restored after a crash is not overwritten by the log of the database it replaces', () => {
  expect(sqlite.query('PRAGMA integrity_check').all()).toEqual([{ integrity_check: 'ok' }]);
  expect(sqlite.query(`SELECT COUNT(*) AS c FROM settings WHERE key LIKE 'before-%'`).get()).toEqual({ c: 5000 });
  expect(sqlite.query(`SELECT * FROM settings WHERE key = 'after'`).get()).toBeNull();
});

test('the log of the database in use is kept', () => {
  sqlite.exec(`INSERT INTO settings (key, value) VALUES ('fresh', '1')`);
  const size = fs.statSync(`${file}-wal`).size;
  expect(size).toBeGreaterThan(0);
  dropForeignLog(file);
  expect(fs.statSync(`${file}-wal`).size).toBe(size);
});

test('changes made since the restore are kept, even while the file still looks like a backup', async () => {
  // Older versions opened a restored backup with the old log in place. When that happened to work, the
  // header stayed a backup's until the first checkpoint, with everything done since only in the log.
  const db = path.join(dataDir, 'reopened.db');
  const log = path.join(dataDir, 'reopened.log');
  const open = (change: string) => {
    const opened = new Database(db);
    opened.exec(`PRAGMA journal_mode = WAL; ${change}`);
    return opened;
  };
  fs.copyFileSync(backup, db);
  const first = open(`INSERT INTO settings VALUES ('old', '1')`);
  fs.copyFileSync(`${db}-wal`, log);
  first.close();
  fs.copyFileSync(log, `${db}-wal`);
  fs.copyFileSync(backup, db);
  await Bun.sleep(20);
  const second = open(`INSERT INTO settings VALUES ('since-the-restore', '1')`);
  expect(fs.readFileSync(db)[18]).toBe(1);
  dropForeignLog(db);
  expect(fs.existsSync(`${db}-wal`)).toBe(true);
  second.close();
});

test('a linked database is looked at where it really is', () => {
  const real = path.join(dataDir, 'elsewhere.db');
  fs.writeFileSync(`${real}-wal`, 'old');
  fs.copyFileSync(backup, real);
  fs.symlinkSync(real, path.join(dataDir, 'link.db'));
  dropForeignLog(path.join(dataDir, 'link.db'));
  expect(fs.existsSync(`${real}-wal`)).toBe(false);
  expect(fs.readFileSync(`${real}-wal.replaced`, 'utf8')).toBe('old');
});
