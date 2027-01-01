/**
 * When this bundle started executing, in milliseconds from the navigation.
 *
 * Stage 9: the launcher can time everything up to handing WebView2 a URL, and
 * nothing after it. This is the first thing the PAGE can say about itself.
 *
 * Its own module, and imported by main.tsx before anything else, for two
 * reasons. It has to be evaluated as early as possible or it measures the
 * wrong thing -- and putting it in main.tsx made App.tsx import main.tsx,
 * which imports App.tsx. That cycle happens to work, because the value is only
 * read inside an effect long after both modules finish evaluating. "Happens to
 * work" is not a reason to keep a cycle in the entry point.
 */
export const pageBootMs = Math.round(performance.now());
