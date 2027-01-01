// Type declarations for the Node built-ins this project uses.
//
// vite.config.ts runs in Node, not in the browser, so it can import Node's
// own modules. TypeScript still needs to be told what they look like, and
// the full @types/node package is a large dependency to pull in for the one
// function the config actually calls.
//
// If @types/node is ever added to package.json, this file can be deleted:
// the real declarations take over and nothing else has to change.

declare module 'node:fs' {
  /** Reads a whole text file. */
  export function readFileSync(path: string, encoding: 'utf8'): string;
}

declare module 'node:url' {
  /** Turns a file:// URL into an absolute path for this platform. */
  export function fileURLToPath(url: string | URL): string;
}
