import { describe, expect, test } from 'bun:test';
import { decodeCursor, encodeCursor, intParam, localUrl, sanitizeFilename } from './http';

const status = (fn: () => unknown) => {
  try {
    fn();
  } catch (err) {
    return (err as { status?: number }).status;
  }
  return undefined;
};

describe('intParam', () => {
  test('accepts non-negative integers', () => {
    expect(intParam('0')).toBe(0);
    expect(intParam('42')).toBe(42);
  });

  test('anything else is a 400', () => {
    for (const bad of ['-1', '1.5', 'abc', 'NaN', 'Infinity', '1e400']) expect(status(() => intParam(bad))).toBe(400);
  });
});

test('localUrl is an address a browser can open, whatever the server is bound to', () => {
  const hosts = ['127.0.0.1', '0.0.0.0', '::', '::1', '192.168.1.5'];
  expect(hosts.map((host) => new URL(localUrl(host, 3777)).host)).toEqual([
    '127.0.0.1:3777',
    'localhost:3777',
    'localhost:3777',
    '[::1]:3777',
    '192.168.1.5:3777',
  ]);
});

describe('cursors', () => {
  test('round-trip the sort key and tiebreakers', () => {
    const parts = [1_700_000_000_000, 'Ünïcode name.png', null, 42];
    const cursor = encodeCursor(parts);
    expect(cursor).toMatch(/^[\w-]+$/); // base64url: safe in a query string as is
    expect(decodeCursor(cursor)).toEqual(parts);
  });

  test('anything that did not come from encodeCursor is a 400', () => {
    const encode = (value: unknown) => Buffer.from(JSON.stringify(value)).toString('base64url');
    for (const bad of ['not base64 at all', encode({ a: 1 }), encode([{ nested: true }]), encode([[1]]), encode('x')]) {
      expect(status(() => decodeCursor(bad))).toBe(400);
    }
  });
});

describe('sanitizeFilename', () => {
  test('keeps an ordinary name', () => {
    expect(sanitizeFilename('My Photo (1) [edit].jpg')).toBe('My Photo (1) [edit].jpg');
  });

  test('drops any directory part, including Windows separators', () => {
    expect(sanitizeFilename('../../etc/passwd')).toBe('passwd');
    expect(sanitizeFilename('..\\..\\evil.png')).not.toMatch(/[\\/]/);
  });

  test('replaces characters outside the safe set', () => {
    expect(sanitizeFilename('a:b*c?"<>|.png')).toBe('a_b_c_.png');
  });

  test('keeps the end of a long name, so the extension survives', () => {
    const long = sanitizeFilename(`${'x'.repeat(300)}.webm`);
    expect(long).toHaveLength(180);
    expect(long.endsWith('.webm')).toBe(true);
    expect(Buffer.byteLength(sanitizeFilename(`${'東'.repeat(200)}.webm`))).toBeLessThanOrEqual(180);
  });

  test('keeps letters of any script', () => {
    expect(sanitizeFilename('東京 夜.png')).toBe('東京 夜.png');
    expect(sanitizeFilename('Крылья é.jpg')).toBe('Крылья é.jpg');
  });
});
