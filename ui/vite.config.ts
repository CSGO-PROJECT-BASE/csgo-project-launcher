import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

import { defineConfig, transformWithEsbuild } from 'vite';
import type { Plugin } from 'vite';
import react from '@vitejs/plugin-react';

/** An absolute path to a file beside this config. */
const here = (file: string) => fileURLToPath(new URL(file, import.meta.url));

/**
 * One file per language, made from src/i18n/catalog.ts at build time.
 *
 * The catalog holds every word in all ten languages, and it was about half of
 * the script every player downloaded and parsed on every start -- to show one
 * language. This plugin reads the same generated catalog (it is still the one
 * source of truth, and it is not edited) and offers it as small modules:
 *
 *   virtual:i18n/en        English, key -> text. Bundled, because it is the
 *                          fallback for every other language.
 *   virtual:i18n/<code>    one other language. Its own file, fetched only by
 *                          a player who uses it.
 *   virtual:i18n/loaders   code -> () => import(that language), built from the
 *                          catalog's own LANGUAGES list, so a language added
 *                          to the catalog needs no change here.
 *
 * Each table is emitted as JSON.parse('...'): for big plain data that is
 * faster for the browser to read than the same object written as script.
 */
function i18nByLanguage(): Plugin {
  const PREFIX = 'virtual:i18n/';
  const catalogFile = here('./src/i18n/catalog.ts');
  let cached: {
    source: string;
    languages: string[];
    messages: Record<string, Record<string, string | undefined>>;
  } | null = null;

  async function readCatalog() {
    const source = readFileSync(catalogFile, 'utf8');
    if (cached && cached.source === source) return cached;
    // Type annotations stripped, then run as plain script: the catalog is
    // data only, so this is the same as importing it.
    const js = await transformWithEsbuild(source, catalogFile, { loader: 'ts', format: 'cjs' });
    const module: { exports: Record<string, unknown> } = { exports: {} };
    new Function('module', 'exports', js.code)(module, module.exports);
    const languages = (module.exports.LANGUAGES as { code: string }[]).map((language) => language.code);
    const messages = module.exports.MESSAGES as Record<string, Record<string, string | undefined>>;
    cached = { source, languages, messages };
    return cached;
  }

  return {
    name: 'csgo-project-i18n-by-language',
    resolveId(id) {
      return id.startsWith(PREFIX) ? '\0' + id : null;
    },
    async load(id) {
      if (!id.startsWith('\0' + PREFIX)) return null;
      this.addWatchFile(catalogFile);
      const { languages, messages } = await readCatalog();
      const name = id.slice(PREFIX.length + 1);
      if (name === 'loaders') {
        const lines = languages
          .filter((code) => code !== 'en')
          .map((code) => `  ${JSON.stringify(code)}: () => import(${JSON.stringify(PREFIX + code)}),`);
        return `export default {\n${lines.join('\n')}\n};\n`;
      }
      if (!languages.includes(name)) this.error(`The catalog has no language '${name}'.`);
      const table: Record<string, string> = {};
      for (const [key, entry] of Object.entries(messages)) {
        const text = entry[name];
        if (typeof text === 'string') table[key] = text;
      }
      return `export default JSON.parse(${JSON.stringify(JSON.stringify(table))});\n`;
    },
  };
}

/**
 * Asks for the first screen's fonts as soon as the page starts loading.
 *
 * Every font is `font-display: block` (see styles/fonts.css), so no text is
 * drawn until its font has arrived. Without this the browser only discovered
 * it needed them after it had read all the script and the styles and laid the
 * screen out -- and only then started fetching them, with the text invisible
 * meanwhile. There are three font files, each a variable font carrying every
 * weight -- Fraunces Soft for headings, Sofia Sans for reading text and Sofia
 * Sans Semi Condensed for labels (R2, 20 Oct 2026) -- and the first screen
 * uses all three. The player launcher only: the host window is small and does
 * not need the head start.
 */
function preloadFirstScreenFonts(): Plugin {
  const FIRST_SCREEN = /^(FrauncesSoft|SofiaSans|SofiaSansSemiCondensed)-Variable-[\w-]+\.ttf$/;
  let base = '/';
  return {
    name: 'csgo-project-preload-fonts',
    configResolved(config) {
      base = config.base;
    },
    transformIndexHtml: {
      order: 'post',
      handler(_html, context) {
        if (!context.bundle || !context.filename.endsWith('index.html')) return;
        return Object.values(context.bundle)
          .filter((file) => FIRST_SCREEN.test(file.fileName.split('/').pop() ?? ''))
          .map((file) => ({
            tag: 'link',
            attrs: {
              rel: 'preload',
              as: 'font',
              href: `${base}${file.fileName}`,
              // Fonts are always fetched in CORS mode; without this the
              // preloaded copy would not be the one the page uses.
              crossorigin: '',
            },
            injectTo: 'head' as const,
          }));
      },
    },
  };
}

// Paths here are relative to this file's folder (the Vite project root), which
// is why nothing from 'node:path' is needed to build them -- with one
// exception: Rollup's `input` is resolved against the process working
// directory rather than the Vite root, so those two entries are absolute.
export default defineConfig({
  plugins: [react(), i18nByLanguage(), preloadFirstScreenFonts()],

  // The launcher's own assets/ folder IS the public root. The native shell maps
  // that folder to the root of the virtual host, so `/fonts/...`,
  // `/icon_nav_play.png` and `/maps/dust2.jpg` resolve identically under
  // `vite dev` and inside WebView2 -- no second copy of the art to keep in
  // sync, and dev behaves like production.
  publicDir: '../assets',

  // The bundle is served from assets/ui, i.e. /ui/ on the virtual host.
  // An absolute base (rather than './') is what lets public assets keep their
  // root-relative URLs while the app's own chunks resolve under /ui/.
  base: '/ui/',

  build: {
    outDir: '../assets/ui',
    emptyOutDir: true,
    assetsDir: 'assets',
    // publicDir is the assets tree we are building INTO. Copying it would
    // recursively duplicate 14 MB of art into assets/ui on every build.
    copyPublicDir: false,
    sourcemap: true,
    target: 'chrome110', // WebView2 evergreen; no legacy transpilation needed

    // TWO pages out of one build.
    //
    //   index.html  the launcher every player runs
    //   host.html   the community host's window (`--host-ui`)
    //
    // Separate entries rather than one page with a flag, and the difference
    // is what ends up in the bundle. host.tsx does not import the inventory
    // grid, the shop, trades, the map veto, the item catalog or the
    // translation catalog, so on a host none of them are downloaded, parsed,
    // or resident in memory -- they are absent, not hidden. Rollup still
    // shares everything the two pages genuinely have in common (React, the
    // bridge, Diagnostics, the tokens) in a common chunk, so the host page
    // costs very little on top of a build we were doing anyway.
    //
    // Adding an entry here is all it takes: Vite emits `host.html` next to
    // `index.html` in assets/ui, which is the path web_view_host.cpp
    // navigates to as https://csgoproject.assets/ui/host.html.
    rollupOptions: {
      input: {
        index: here('./index.html'),
        host: here('./host.html'),
      },
    },
  },

  server: { port: 5173, strictPort: true },
});
