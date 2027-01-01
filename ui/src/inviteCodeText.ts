/**
 * Spotting an invitation code in text: the page's copy of
 * include/csgo_project/invite_code_text.hpp (22 Dec 2026, review round 2
 * 23 Dec). Both are tested against tools/invite_code_text_cases.txt
 * (tools/invite_code_text_check.mjs for this one), so they cannot drift.
 *
 * Real codes: 12 characters from 23456789ABCDEFGHJKLMNPQRSTUVWXYZ, three
 * groups of four joined by dashes, in capitals. Inside a longer text only
 * that exact shape counts, with at least one digit, standing on its own. When the whole text is one
 * code, small letters and missing dashes are forgiven. Spaces between the
 * groups never count, so ordinary words are not taken for a code.
 */

const CODE_CHARS = '23456789ABCDEFGHJKLMNPQRSTUVWXYZ';

function isCodeChar(c: string, capitalsOnly: boolean): boolean {
  return CODE_CHARS.includes(capitalsOnly ? c : c.toUpperCase()) && c.length === 1;
}

/** Plain letters, digits, dashes and underscores join onto a code. */
function isJoining(c: string | undefined): boolean {
  if (c === undefined) return false;
  return /^[A-Za-z0-9_-]$/.test(c);
}

function wholeCode(text: string, needDashes = false): string {
  let letters: string;
  if (text.length === 14 && text[4] === '-' && text[9] === '-') {
    letters = text.slice(0, 4) + text.slice(5, 9) + text.slice(10, 14);
  } else if (text.length === 12 && !needDashes) {
    letters = text;
  } else {
    return '';
  }
  for (const c of letters) {
    if (!isCodeChar(c, false)) return '';
  }
  const up = letters.toUpperCase();
  return `${up.slice(0, 4)}-${up.slice(4, 8)}-${up.slice(8, 12)}`;
}

/** The code in "ABCD-EFGH-JKLM" form, or "" when there is none or more than one different one. */
/** needDashes: only the dashed shape as a whole text (the clipboard read by itself). */
export function findInviteCode(text: string, needDashes = false): string {
  if (text.length > 4000) return '';
  // The same white space the C++ trims: spaces, tabs and new lines.
  const whole = wholeCode(text.replace(/^[ \t\r\n\v\f]+|[ \t\r\n\v\f]+$/g, ''), needDashes);
  if (whole) return whole;
  let found = '';
  for (let at = 0; at + 14 <= text.length; at += 1) {
    if (at > 0 && isJoining(text[at - 1])) continue;
    let ok = true;
    let digit = false;
    for (let i = 0; i < 14 && ok; i += 1) {
      const c = text[at + i] ?? '';
      ok = i === 4 || i === 9 ? c === '-' : isCodeChar(c, true);
      digit = digit || (c >= '2' && c <= '9');
    }
    if (!ok || !digit || isJoining(text[at + 14])) continue;
    const code = text.slice(at, at + 14);
    if (found && found !== code) return '';
    found = code;
    at += 13;
  }
  return found;
}
