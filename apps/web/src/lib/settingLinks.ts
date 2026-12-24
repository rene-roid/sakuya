/**
 * The settings other pages link to, by the section each one is in. The settings registry knows them
 * all, but importing it would make every page that links to one download the whole settings page.
 * registry.test.ts keeps the two in step.
 */
export const LINKED_SETTINGS = {
  trash: 'storage',
  'semantic-search': 'tagging',
  'character-detection': 'tagging',
  'character-models': 'tagging',
  'discover-enabled': 'general',
  'library-manager': 'libraries',
} as const;

export const settingLink = (id: keyof typeof LINKED_SETTINGS) => `/settings?tab=${LINKED_SETTINGS[id]}#${id}`;
