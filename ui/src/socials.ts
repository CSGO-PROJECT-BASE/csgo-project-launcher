/**
 * Player socials (19 Nov 2026): the sites a player can link on the Misc,
 * Socials page, and the two things the page and the profile need: turning
 * what a player types or pastes into the account name that is stored, and
 * turning a stored name back into the address of the real site.
 *
 * Only the account name is ever stored (the host checks it again with the
 * same rules, player_socials.hpp), so a profile link can only ever open the
 * real site, never somewhere else dressed up as it.
 */
export type SocialSite = 'youtube' | 'twitch' | 'tiktok' | 'kick' | 'x' | 'instagram' | 'facebook';

export interface SocialSiteInfo {
  id: SocialSite;
  label: string;
  /** The web addresses a pasted link may come from. */
  domains: string[];
  /** The page for a stored account name. */
  url: (name: string) => string;
}

export const SOCIAL_SITES: SocialSiteInfo[] = [
  {
    id: 'youtube',
    label: 'YouTube',
    domains: ['youtube.com', 'youtu.be'],
    url: (name) => (name.startsWith('channel/') ? `https://www.youtube.com/${name}` : `https://www.youtube.com/@${name}`),
  },
  { id: 'twitch', label: 'Twitch', domains: ['twitch.tv'], url: (name) => `https://www.twitch.tv/${name}` },
  { id: 'tiktok', label: 'TikTok', domains: ['tiktok.com'], url: (name) => `https://www.tiktok.com/@${name}` },
  { id: 'kick', label: 'Kick', domains: ['kick.com'], url: (name) => `https://kick.com/${name}` },
  { id: 'x', label: 'X', domains: ['x.com', 'twitter.com'], url: (name) => `https://x.com/${name}` },
  { id: 'instagram', label: 'Instagram', domains: ['instagram.com'], url: (name) => `https://www.instagram.com/${name}` },
  { id: 'facebook', label: 'Facebook', domains: ['facebook.com', 'fb.com'], url: (name) => `https://www.facebook.com/${name}` },
];

export type Socials = Partial<Record<SocialSite, string>>;

const PLAIN_NAME = /^[A-Za-z0-9._-]{1,60}$/;
const YOUTUBE_CHANNEL = /^channel\/[A-Za-z0-9_-]{10,40}$/;
const FACEBOOK_ID = /^profile\.php\?id=[0-9]{5,20}$/;

/** Whether a stored name is one the host accepts for this site. */
export function socialNameOk(site: SocialSite, name: string): boolean {
  if (name === '') return true;
  if (site === 'youtube' && YOUTUBE_CHANNEL.test(name)) return true;
  if (site === 'facebook' && FACEBOOK_ID.test(name)) return true;
  return PLAIN_NAME.test(name);
}

/**
 * What a player typed or pasted, as the account name to store. `null` when it
 * cannot be one (a link to a different site, spaces, odd characters).
 */
export function socialNameFrom(site: SocialSite, typed: string): string | null {
  let text = typed.trim();
  if (text === '') return '';
  const info = SOCIAL_SITES.find((entry) => entry.id === site);
  const looksLikeLink = /^https?:\/\//i.test(text) || /^(www\.)?[a-z0-9-]+\.[a-z]{2,}\//i.test(text);
  if (looksLikeLink && info) {
    let address: URL;
    try {
      address = new URL(/^https?:\/\//i.test(text) ? text : `https://${text}`);
    } catch {
      return null;
    }
    const host = address.hostname.toLowerCase().replace(/^(www\.|m\.|vm\.)/, '');
    if (!info.domains.some((domain) => host === domain || host.endsWith(`.${domain}`))) return null;
    const parts = address.pathname.split('/').filter(Boolean);
    if (site === 'facebook' && parts[0] === 'profile.php') {
      const id = address.searchParams.get('id') ?? '';
      text = `profile.php?id=${id}`;
    } else if (site === 'youtube' && parts[0] === 'channel' && parts[1]) {
      text = `channel/${parts[1]}`;
    } else if (site === 'youtube' && (parts[0] === 'c' || parts[0] === 'user') && parts[1]) {
      text = parts[1];
    } else {
      text = parts[0] ?? '';
    }
  }
  text = text.replace(/^@/, '');
  return socialNameOk(site, text) && text !== '' ? text : null;
}

export function socialUrl(site: SocialSite, name: string): string {
  return SOCIAL_SITES.find((entry) => entry.id === site)?.url(name) ?? '';
}

/** How a stored name is shown: "@name", or the site's own words for an id. */
export function socialShown(site: SocialSite, name: string): string {
  if (site === 'youtube' && name.startsWith('channel/')) return 'YouTube channel';
  if (site === 'facebook' && name.startsWith('profile.php')) return 'Facebook profile';
  return `@${name}`;
}
