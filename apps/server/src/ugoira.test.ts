import { expect, test } from 'bun:test';
import fs from 'node:fs';
import path from 'node:path';
import AdmZip from 'adm-zip';
import sharp from 'sharp';
import { useTestConfig } from './testConfig';

const dataDir = useTestConfig('ugoira');
const { tryConvertUgoiraZip } = await import('./services/ugoira');

async function ugoira(id: number, spoil?: (frame: Buffer) => Buffer): Promise<string> {
  const zip = new AdmZip();
  for (let i = 0; i < 4; i++) {
    const frame = await sharp({ create: { width: 64, height: 48, channels: 3, background: `#${i}0${i}080` } })
      .jpeg()
      .toBuffer();
    zip.addFile(`${String(i).padStart(6, '0')}.jpg`, i === 2 && spoil ? spoil(frame) : frame);
  }
  const file = path.join(dataDir, `${id}_p0.zip`);
  zip.writeZip(file);
  return file;
}

test('a pixiv zip becomes a gif with every frame and the zip goes', async () => {
  const zip = await ugoira(1);
  const gif = await tryConvertUgoiraZip(zip);
  expect(gif).toBe(zip.replace('.zip', '.gif'));
  expect((await sharp(gif!, { animated: true }).metadata()).pages).toBeGreaterThanOrEqual(4);
  expect(fs.existsSync(zip)).toBe(false);
});

test('a zip with a frame that does not decode is kept, and no gif is left', async () => {
  const zip = await ugoira(2, () => Buffer.from('not a picture'));
  expect(await tryConvertUgoiraZip(zip)).toBeNull();
  expect(fs.existsSync(zip)).toBe(true);
  expect(fs.readdirSync(dataDir).filter((f) => f.startsWith('2_'))).toEqual(['2_p0.zip']);
});
