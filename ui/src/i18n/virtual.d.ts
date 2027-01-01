// The modules the i18n plugin in vite.config.ts makes out of catalog.ts at
// build time. They are not files on disk, so TypeScript is told their shape.

/** English, always bundled: key -> text. */
declare module 'virtual:i18n/en' {
  const table: Readonly<Partial<Record<string, string>>>;
  export default table;
}

/** One loader per other language; each fetches that language's own file. */
declare module 'virtual:i18n/loaders' {
  const loaders: Readonly<
    Record<string, () => Promise<{ default: Readonly<Partial<Record<string, string>>> }>>
  >;
  export default loaders;
}

/** Any one language by code: key -> text. */
declare module 'virtual:i18n/*' {
  const table: Readonly<Partial<Record<string, string>>>;
  export default table;
}
