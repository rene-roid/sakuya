import { describe, expect, test } from 'bun:test';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { REPO_ROOT } from '@sakuya/shared/config';

/** Run a script from an unrelated folder, with stand-ins for bun and git that only note how they were called. */
function runElsewhere(script: string, failing = ''): { exitCode: number; calls: string[] } {
  const home = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'sakuya-scripts-')));
  const log = path.join(home, 'calls');
  fs.mkdirSync(path.join(home, 'bin'));
  fs.mkdirSync(path.join(home, '.sakuya'));
  for (const name of ['bun', 'git']) {
    const stub = `#!/bin/sh\necho "$PWD: ${name} $*" >> "${log}"\n[ "${name} $*" != "${failing}" ]\n`;
    fs.writeFileSync(path.join(home, 'bin', name), stub, { mode: 0o755 });
  }
  const { exitCode } = Bun.spawnSync(['bash', path.join(REPO_ROOT, script)], {
    cwd: home,
    env: { HOME: home, PATH: `${home}/bin:/usr/bin:/bin` },
    stdin: 'ignore',
  });
  const calls = fs.readFileSync(log, 'utf8').trim().split('\n');
  fs.rmSync(home, { recursive: true });
  return { exitCode, calls };
}

describe.skipIf(process.platform === 'win32')('setup.sh, run.sh and update.sh', () => {
  test('work on their own folder, wherever they are started from', () => {
    for (const script of ['setup.sh', 'run.sh', 'update.sh']) {
      const { exitCode, calls } = runElsewhere(script);
      expect([script, exitCode]).toEqual([script, 0]);
      expect(calls.filter((call) => !call.startsWith(`${REPO_ROOT}: `))).toEqual([]);
      expect(calls).toContain(`${REPO_ROOT}: bun install`);
    }
  });

  test('a Bun that cannot upgrade itself does not leave the new version without its dependencies', () => {
    const { exitCode, calls } = runElsewhere('update.sh', 'bun upgrade');
    expect(exitCode).toBe(0);
    expect(calls.at(-1)).toBe(`${REPO_ROOT}: bun install`);
  });
});

test('the .bat scripts go to their own folder first', () => {
  for (const script of ['setup.bat', 'run.bat', 'update.bat']) {
    const commands = fs.readFileSync(path.join(REPO_ROOT, script), 'utf8').split(/\r?\n/);
    expect(commands.findIndex((line) => line.startsWith('cd /d "%~dp0"'))).toBeGreaterThan(0);
    expect(commands.findIndex((line) => line.startsWith('cd /d'))).toBeLessThan(
      commands.findIndex((line) => /\b(bun|git)\b/.test(line)),
    );
  }
});
