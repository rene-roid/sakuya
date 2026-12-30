import { describe, expect, test } from 'bun:test';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const ROOT = path.resolve(import.meta.dir, '../..');
const VERSION = JSON.parse(fs.readFileSync(path.join(ROOT, 'package.json'), 'utf8')).version;

/**
 * Run a script of a copy of the checkout from an unrelated folder, with stand-ins for git and curl that only
 * note how they were called. curl "downloads" a build whose program does the same.
 */
function runElsewhere(script: string, installed?: string) {
  const home = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'sakuya-scripts-')));
  const checkout = path.join(home, 'my checkout');
  const log = path.join(home, 'calls');
  for (const file of [script, 'package.json', 'sakuya.config.example.json', 'cpp/tools/get.sh']) {
    fs.mkdirSync(path.dirname(path.join(checkout, file)), { recursive: true });
    fs.copyFileSync(path.join(ROOT, file), path.join(checkout, file));
  }
  const program = (file: string, name: string, more = '') => {
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, `#!/bin/bash\necho "$PWD: ${name}" >> "${log}"\n${more}`, { mode: 0o755 });
  };
  program(path.join(home, 'bin/git'), 'git $*');
  const platform = { x64: 'linux-x64', arm64: process.platform === 'darwin' ? 'darwin-arm64' : 'linux-arm64' }[process.arch as 'x64'];
  const build = `Sakuya-server-${VERSION}-${platform}`;
  program(path.join(home, build, 'sakuya'), 'new sakuya');
  program(path.join(home, 'bin/curl'), 'curl', `while [ "$1" != --output ]; do shift; done; tar -C "${home}" -czf "$2" ${build}\n`);
  if (installed) {
    program(path.join(checkout, 'bin/sakuya'), 'installed sakuya');
    fs.writeFileSync(path.join(checkout, 'bin/.from'), `${installed}\n`);
  }
  fs.mkdirSync(path.join(home, '.sakuya'));

  const { exitCode } = Bun.spawnSync(['bash', path.join(checkout, script)], {
    cwd: home,
    env: { HOME: home, PATH: `${home}/bin:/usr/bin:/bin` },
    stdin: 'ignore',
  });
  const calls = fs.existsSync(log) ? fs.readFileSync(log, 'utf8').trim().split('\n') : [];
  const files = fs.readdirSync(checkout);
  fs.rmSync(home, { recursive: true });
  return { exitCode, calls: calls.map((call) => call.replace(`${checkout}: `, '')), files };
}

describe.skipIf(process.platform === 'win32')('setup.sh, run.sh and update.sh', () => {
  test('setup gets the build of this version and makes a config', () => {
    const { exitCode, calls, files } = runElsewhere('setup.sh');
    expect([exitCode, calls]).toEqual([0, ['curl']]);
    expect(files).toContain('bin');
    expect(files).toContain('sakuya.config.json');
  });

  test('run starts what is there, and gets it first when nothing is', () => {
    expect(runElsewhere('run.sh', VERSION).calls).toEqual(['installed sakuya']);
    expect(runElsewhere('run.sh').calls).toEqual(['curl', 'new sakuya']);
  });

  test('update pulls, then gets a build only when the version has changed', () => {
    expect(runElsewhere('update.sh', VERSION).calls).toEqual(['git pull']);
    expect(runElsewhere('update.sh', '1.0.0').calls).toEqual(['git pull', 'curl']);
  });
});

test('the .bat scripts go to their own folder first', () => {
  for (const script of ['setup.bat', 'run.bat', 'update.bat']) {
    const commands = fs.readFileSync(path.join(ROOT, script), 'utf8').split(/\r?\n/);
    const first = commands.find((line) => !/^(@echo off|rem .*|)$/.test(line));
    expect([script, first]).toEqual([script, 'cd /d "%~dp0"']);
  }
});
