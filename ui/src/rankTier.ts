/**
 * CSS class for a rank tier NAME.
 *
 * The name itself is never derived here. It comes from the Elo host through
 * `rankTier`, which is the same string cs::rank_tier_for_rating produces --
 * the ladder is Star / A1-A3 / B1-B3 / C / D / E, and a second ladder invented
 * in TypeScript is how "Dust2" got onto the web page instead of "Dust 2".
 *
 * All this does is pick a colour for a label the launcher already chose.
 */
export function tierClass(rank: string): string {
  if (rank === 'Star') return 'star';
  const letter = rank.slice(0, 1).toLowerCase();
  return 'abcde'.includes(letter) && letter !== '' ? letter : 'e';
}
