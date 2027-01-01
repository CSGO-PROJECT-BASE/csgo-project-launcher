// CS:GO Project UI - stylelint rules that hold the token system in place.
//
// tokens.css is the only file allowed to write raw values. Every other
// stylesheet says WHICH token it means. Install (in ui/):
//   npm i -D stylelint stylelint-declaration-strict-value stylelint-value-no-unknown-custom-properties
// Run:  npx stylelint "src/**/*.css"
//
// Values that are not design decisions (0, 100%, auto, inherit, currentColor,
// transparent, none) are always allowed.

const NEUTRAL = ['0', 'none', 'auto', 'inherit', 'initial', 'unset', 'normal', 'currentColor', 'transparent', '100%', '50%'];

export default {
  // The token files are where raw values live; they are not linted.
  ignoreFiles: ['src/styles/tokens.css', 'src/styles/fonts.css', 'src/styles/motion.css'],
  plugins: ['stylelint-declaration-strict-value', 'stylelint-value-no-unknown-custom-properties'],
  rules: {
    // 1. Every colour, type, radius, spacing, duration and z-index is a token.
    //    Shadows keep their geometry literal; their colours are still tokens
    //    (rules 4-5 below ban hex and rgb()/hsl() outside tokens.css).
    'scale-unlimited/declaration-strict-value': [
      [
        '/color$/', 'fill', 'stroke', 'background',
        'font', 'font-size', 'font-family', 'font-weight', 'line-height', 'letter-spacing',
        '/^border-radius/', 'z-index',
        'transition-duration', 'animation-duration', 'transition-timing-function', 'animation-timing-function',
        '/^(margin|padding)(-|$)/', 'gap', 'row-gap', 'column-gap',
      ],
      {
        ignoreValues: NEUTRAL,
        ignoreFunctions: { calc: true, url: true, 'linear-gradient': true, 'radial-gradient': true, 'conic-gradient': true },
        disableFix: true,
        message: 'Use a design token (var(--...)) for "${property}"; raw values belong in styles/tokens.css only.',
      },
    ],
    // 2. A token that does not exist is a bug, not a fallback (catches --text-h2).
    'csstools/value-no-unknown-custom-properties': [true, { importFrom: ['src/styles/tokens.css'] }],
    // 3. Shorthand transitions/animations must take durations from tokens too.
    'declaration-property-value-disallowed-list': {
      '/^(transition|animation)$/': ['/(^|[\\s,])\\d*\\.?\\d+m?s\\b/'],
      'border-radius': ['/^(?!var\\(|calc\\().+px/'],
    },
    'color-no-hex': true,
    'color-named': 'never',
    'function-disallowed-list': ['rgb', 'rgba', 'hsl', 'hsla'],
    // 4. No component-local keyframes for the shared motions (fade/slide/pop live in motion.css).
    'keyframes-name-pattern': ['^(cs-|[a-z][a-z0-9]*-[a-z0-9-]+)', { message: 'Name keyframes <component>-<what> or use a shared cs- motion.' }],
    // 5. Arabic: physical left/right breaks RTL. Use logical properties.
    'property-disallowed-list': [
      ['margin-left', 'margin-right', 'padding-left', 'padding-right', 'border-left', 'border-right', 'border-left-color', 'border-right-color', 'border-left-width', 'border-right-width', 'left', 'right', 'backdrop-filter'],
      { message: 'Use the logical property (margin-inline-start, inset-inline-end ...) so Arabic mirrors; backdrop-filter is not part of the system.' },
    ],
    // Arabic mirrors: start/end, never left/right.
    'declaration-property-value-disallowed-list': { 'text-align': ['left', 'right'] },
    'declaration-no-important': true,
  },
};
