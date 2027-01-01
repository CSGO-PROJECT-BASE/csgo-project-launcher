/**
 * Asset URLs for the WebView2 front end.
 *
 * The native shell maps the launcher's `assets/` folder to the ROOT of the
 * virtual host (see WebViewHost::install_virtual_host), and serves the built
 * React bundle from `assets/ui/` at `/ui/`. Every file the launcher keeps
 * on disk is therefore reachable over https at its natural path:
 *
 *   assets/icon_nav_play.png  ->  https://<host>/icon_nav_play.png
 *   assets/maps/dust2.jpg     ->  https://<host>/maps/dust2.jpg
 *   assets/fonts/*.otf        ->  https://<host>/fonts/*.otf
 *
 * Images are deliberately NOT bundled. Leaving them as runtime URLs means
 * WebView2's HTTP cache holds the decoded bitmaps across navigations, which
 * is what keeps a 1000-item inventory from re-fetching on every page change.
 * Only the fonts are resolved at build time, because they must be present
 * before first paint.
 */
/**
 * Lighter copies of the three kinds of picture the launcher draws much smaller
 * than their files (the files in assets/ are untouched; they are still what
 * the installer ships and what anything else uses):
 *
 *   MINIMALIST LOGO.png   1024x1024, 1.4 MB, drawn at 44-56px in the header
 *                         and on the sign-in screens. The copy is 256x256
 *                         (sharp up to 400% Windows scaling), lossless, 14 KB.
 *   login_background.png  2 MB, the backdrop of the sign-in, update and
 *                         Discord screens -- the first thing drawn on every
 *                         start -- shown at about a quarter opacity. The copy
 *                         is the same size in pixels, 150 KB, and the
 *                         difference is below one shade in 255 once dimmed.
 *   maps/*.jpg            1920x1080, 0.4-1.7 MB each, drawn as 64x40 thumbnails
 *                         in match lists. The copies are 256x144, about 9 KB.
 *                         The veto and the admin server cards, which draw maps
 *                         large, still use the full pictures.
 *
 * Reading and decoding the full files cost memory (each full map is ~8 MB
 * once decoded) and a visible moment before they appeared.
 */
import smallLogoUrl from './images/logo-minimalist-256.webp';
import backdropUrl from './images/login-background.webp';

export const SMALL_LOGO_URL: string = smallLogoUrl;
export const BACKDROP_URL: string = backdropUrl;

const MAP_THUMBNAILS = import.meta.glob<string>('./images/maps/*.webp', {
  eager: true,
  query: '?url',
  import: 'default',
});

/**
 * A small thumbnail of a map's art, or '' when there is none -- a map added
 * later has no thumbnail until one is made, and then the caller uses the full
 * picture instead (see MatchRow).
 */
export function mapThumbnailUrl(artFile: string): string {
  const name = artFile.replace(/\.[^.]+$/, '');
  return MAP_THUMBNAILS[`./images/maps/${name}.webp`] ?? '';
}

export function assetUrl(relativePath: string): string {
  return '/' + relativePath.split('/').filter(Boolean).map(encodeURIComponent).join('/');
}

/**
 * Map art, from a filename the LAUNCHER resolved.
 *
 * This used to derive the filename from the map's name, which worked for eight
 * of the nine bundled maps and asked for "Dust 2.jpg" for the ninth -- a blank
 * tile with no error, because Windows had been resolving every other name
 * case-insensitively and hiding the guess. The table lives in C++ now and the
 * basename crosses the bridge; an empty one means no art is bundled.
 */
export function mapImageUrl(artFile: string): string {
  return assetUrl(`maps/${artFile}`);
}
