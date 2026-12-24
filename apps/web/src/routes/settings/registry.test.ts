import { expect, mock, test } from 'bun:test';

// Release notes come from a Vite-only glob import; the registry only needs the component to exist.
mock.module('../../lib/releases', () => ({ releases: [] }));

const { ALL_SETTINGS_KEYS, KEYS_SET_ELSEWHERE, SECTIONS, SETTINGS, entryKeys, resolveSection, settingHref } =
  await import('./registry');
const { highlightSegments, queryTerms, searchSettings } = await import('./search');
const { LINKED_SETTINGS, settingLink } = await import('../../lib/settingLinks');
const ids = (query: string) => searchSettings(query).map((s) => s.id);

test('every Settings key appears in exactly one registry entry, or is named as set elsewhere', () => {
  const owners = new Map<string, string[]>();
  for (const entry of SETTINGS) {
    for (const key of entryKeys(entry)) owners.set(key, [...(owners.get(key) ?? []), entry.id]);
  }
  for (const key of ALL_SETTINGS_KEYS) {
    const ids = owners.get(key) ?? [];
    const elsewhere = key in KEYS_SET_ELSEWHERE;
    expect({ key, count: ids.length + (elsewhere ? 1 : 0) }).toEqual({ key, count: 1 });
  }
  expect(ALL_SETTINGS_KEYS).toHaveLength(20);
  expect(owners.get('confidence_threshold')).toEqual(['confidence-threshold']);
  expect(owners.get('confidence_threshold_character')).toEqual(['character-threshold']);
  expect(owners.get('character_detection_enabled')).toEqual(['character-detection']);
  expect(owners.get('discover_enabled')).toEqual(['discover-enabled']);
  expect(owners.get('backup_keep')).toEqual(['backup-keep']);
  expect(Object.keys(KEYS_SET_ELSEWHERE).sort()).toEqual(['downloader_concurrency', 'ui_style_chosen']);
});

test('ids are unique kebab-case and every entry sits in a known section', () => {
  const ids = SETTINGS.map((s) => s.id);
  expect(new Set(ids).size).toBe(ids.length);
  for (const id of ids) expect(id).toMatch(/^[a-z0-9]+(-[a-z0-9]+)*$/);
  const sectionIds = new Set(SECTIONS.map((s) => s.id));
  for (const entry of SETTINGS) expect(sectionIds.has(entry.section)).toBe(true);
});

test('there are nine sections in three sidebar groups, each with at least one setting', () => {
  expect(SECTIONS.map((s) => `${s.group}/${s.id}`)).toEqual([
    'Preferences/general',
    'Preferences/playback',
    'Library/libraries',
    'Library/tagging',
    'Library/processing',
    'Library/jobs',
    'System/security',
    'System/storage',
    'System/about',
  ]);
  for (const section of SECTIONS) expect(SETTINGS.some((s) => s.section === section.id)).toBe(true);
});

test('a group is contiguous within its section, so it renders as one panel', () => {
  const seen = new Set<string>();
  let previous = '';
  for (const entry of SETTINGS) {
    const key = `${entry.section}|${entry.group}`;
    if (key !== previous) {
      expect(seen.has(key)).toBe(false);
      seen.add(key);
    }
    previous = key;
  }
});

test('old ?tab= keys open the section that now holds their settings', () => {
  expect(resolveSection('behavior').id).toBe('general');
  expect(resolveSection('appearance').id).toBe('general');
  expect(resolveSection('system').id).toBe('storage');
  expect(resolveSection('releases').id).toBe('about');
  expect(resolveSection('tagging').id).toBe('tagging');
  expect(resolveSection('jobs').id).toBe('jobs');
  expect(resolveSection('nonsense').id).toBe('general');
  expect(resolveSection(null).id).toBe('general');
});

test('settingHref links a setting by its section and id', () => {
  expect(settingHref('discover-enabled')).toBe('/settings?tab=general#discover-enabled');
  expect(settingHref('thumbnail-cache')).toBe('/settings?tab=processing#thumbnail-cache');
  expect(settingHref('remember-volume')).toBe('/settings?tab=playback#remember-volume');
  expect(() => settingHref('no-such-setting')).toThrow('Unknown setting: no-such-setting');
  for (const id of Object.keys(LINKED_SETTINGS) as (keyof typeof LINKED_SETTINGS)[]) {
    expect(settingLink(id)).toBe(settingHref(id));
  }
});

test('search finds settings by label, description and keywords', () => {
  expect(ids('gif')).toEqual(['gifs-as-videos', 'reclassify-gifs']);
  expect(ids('volume')).toEqual(['remember-volume']);
  expect(ids('implication')).toEqual(['tag-relations']);
  expect(ids('alias')).toEqual(['tag-relations']);
  expect(ids('hevc')).toEqual(['video-transcoding', 'transcode-videos']);
});

test('every word must match, in any field and any case', () => {
  expect(ids('video hevc')).toEqual(['video-transcoding', 'transcode-videos']);
  expect(ids('  VIDEO   Hevc ')).toEqual(['video-transcoding', 'transcode-videos']);
  expect(ids('thumbnail clear')).toEqual(['clear-thumbnails']);
  expect(ids('hevc volume')).toEqual([]);
});

test('section and group names match too', () => {
  expect(ids('playback')).toEqual(['continue-watching', 'remember-volume', 'remember-mute']);
  expect(ids('usage')).toEqual(['media-size', 'database-size', 'thumbnail-size']);
});

test('thumb finds the thumbnail rows under Media processing and the cleanup row under Storage', () => {
  const hits = searchSettings('thumb');
  expect(hits.filter((h) => h.section === 'processing').map((h) => h.id)).toEqual([
    'thumbnail-cache',
    'regenerate-thumbnails',
    'clear-thumbnails',
  ]);
  expect(hits.filter((h) => h.section === 'storage').map((h) => h.id)).toEqual([
    'home-folder',
    'thumbnail-size',
    'cleanup-orphans',
  ]);
});

test('update, version, auto-update and restart find the About updates panel', () => {
  expect(ids('update')).toEqual(['updates']);
  expect(ids('version')).toEqual(['updates', 'release-notes']);
  expect(ids('auto-update')).toEqual(['updates']);
  expect(ids('restart')).toEqual(['updates']);
});

test('backup finds the Storage backup rows and the Jobs schedule, and trash finds the trash row', () => {
  expect(ids('backup')).toEqual(['schedule-backup', 'backup-now', 'backup-keep', 'backup-schedule', 'backup-list']);
  expect(ids('restore')).toEqual(['remember-explore-filters', 'trash', 'backup-now']);
  expect(ids('trash')).toEqual(['trash']);
  expect(settingHref('trash')).toBe('/settings?tab=storage#trash');
  expect(settingHref('schedule-backup')).toBe('/settings?tab=jobs#schedule-backup');
});

test('password finds the Security rows', () => {
  expect(ids('password')).toEqual(['login-password', 'password-file']);
  expect(ids('forgot')).toEqual(['password-file']);
  expect(settingHref('login-password')).toBe('/settings?tab=security#login-password');
});

test('an empty or unmatched query finds nothing', () => {
  expect(ids('')).toEqual([]);
  expect(ids('   ')).toEqual([]);
  expect(ids('zzz')).toEqual([]);
  expect(queryTerms(' Video  HEVC ')).toEqual(['video', 'hevc']);
});

test('highlightSegments marks every occurrence of every term, merging overlaps', () => {
  expect(highlightSegments('Video transcoding', ['video'])).toEqual([
    { text: 'Video', match: true },
    { text: ' transcoding', match: false },
  ]);
  expect(highlightSegments('Transcode all videos', ['video', 'trans'])).toEqual([
    { text: 'Trans', match: true },
    { text: 'code all ', match: false },
    { text: 'video', match: true },
    { text: 's', match: false },
  ]);
  expect(highlightSegments('aaa', ['aa', 'a'])).toEqual([{ text: 'aaa', match: true }]);
  expect(highlightSegments('No match', ['zzz'])).toEqual([{ text: 'No match', match: false }]);
});
