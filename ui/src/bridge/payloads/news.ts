/**
 * News.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** One article in the community news feed. */
export interface NewsItem {
  /** The backend's own id. May be empty on a feed that does not set one. */
  id: string;
  title: string;
  /** Unix seconds. 0 when the feed did not date the article. */
  publishedAt: number;
  /** A sentence or two. May be empty. */
  summary: string;
  /**
   * Where "read more" goes. Empty when the article has no page of its own,
   * which is the cue to render no link rather than a dead one.
   *
   * Opened in the player's BROWSER, not in the WebView: navigating the
   * launcher's own WebView to a web page replaces the launcher with a web
   * page, and there is no back button.
   */
  url: string;
}

export interface NewsFeed {
  /** False when no feed is configured or it could not be read. Not an error. */
  available: boolean;
  /** Why, in words the panel prints verbatim. Empty when available. */
  reason: string;
  items: NewsItem[];
}
