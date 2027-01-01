// Images imported from script. Vite copies each into the build (under
// assets/ui/assets, with a content hash in its name) and hands back its URL.
declare module '*.webp' {
  const url: string;
  export default url;
}

// Vite's import.meta.glob, as images.ts uses it: every matching file, already
// imported, as path -> URL.
interface ImportMeta {
  glob<T = unknown>(
    pattern: string,
    options?: { eager?: boolean; import?: string; query?: string },
  ): Record<string, T>;
}
