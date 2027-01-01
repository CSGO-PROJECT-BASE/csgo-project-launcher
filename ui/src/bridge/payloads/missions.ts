/**
 * Missions and creator codes.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** One row of the mission board, as `missions/list` sends it. */
export interface MissionSummary {
  id: number;
  title: string;
  description: string;
  /** Which of the two tracks the mission belongs to: matches played, or won. */
  track: 'play' | 'win';
  /**
   * How often it can be done: once ever, or again every UK day or week. A
   * repeating mission counts only the matches inside its current day or week.
   * Absent from an older launcher, which only had lifetime missions.
   */
  period?: 'lifetime' | 'daily' | 'weekly';
  /** When a repeating mission starts again (unix seconds); 0 for lifetime. */
  resetsAt?: number;
  target: number;
  /**
   * What this mission pays when it is claimed -- the EFFECTIVE figure.
   *
   * The catalog's own reward is one of five bands (1 / 3 / 5 / 8 / 10 cents,
   * 15 for a track's capstone), chosen by the effort the mission asks for; an
   * admin may have set a different one in the Missions tab, and this is what
   * the ledger will record when the card is claimed. See missions.hpp.
   */
  rewardCents: number;
  reward: string;
  /**
   * Already clamped to `target` by the launcher.
   *
   * Counted on the community host from elo_history -- the same rows the
   * profile page reads -- for maps the player stayed to the end of. A map
   * they disconnected from counts as neither played nor won.
   */
  progress: number;
  /** The objective is met. Says nothing about whether it has been paid. */
  complete: boolean;
  /** The reward has been paid. */
  claimed: boolean;
  /**
   * Done and owed -- `complete && !claimed`.
   *
   * Three states, not two, and the middle one is the reason this page has a
   * button. Opening the board used to pay out every finished mission
   * automatically, so there was never a state a player could act on.
   */
  claimable: boolean;
  /**
   * Season Pass Stars it pays as well (6 Nov 2026), as the host says: 0
   * for none, and absent from a launcher from before the pass.
   */
  rewardStars?: number;
}

/**
 * The whole board.
 *
 * `missions` is empty when signed out -- the classic launcher's board is only
 * reachable behind sign-in, so there is no signed-out view to reproduce, and a
 * catalog rendered with zero progress would read as real progress.
 */
export interface MissionsView {
  signedIn: boolean;
  walletCents?: number;
  wallet?: string;
  currency?: string;
  /**
   * The host's own counts, unclamped: maps played to the end, and maps won.
   * What every bar on the board is measured against, shown once at the top so
   * a player can check the bars against the numbers.
   */
  played?: number;
  won?: number;
  /**
   * True when played/won above are this season's matches only. False for the
   * season that was running when season missions came in (25 Oct 2026),
   * where they are every match so far and the missions first start again
   * when the next season begins.
   */
  perSeason?: boolean;
  /**
   * Everything finished and unpaid, totalled by the launcher.
   *
   * Summed there rather than here because the total is money: adding cents up
   * on this side and then formatting them would be a second formatter, and
   * the whole point of sending both halves is that there is only ever one.
   */
  readyCents?: number;
  ready?: string;
  /** The Stars of everything finished and unpaid (6 Nov 2026). */
  readyStars?: number;
  /** How many of the catalog's missions this player has finished. */
  completed?: number;
  missions: MissionSummary[];
}

/** "Invite a friend" on the Missions page. */
export interface ReferralView {
  /** This player's own friend code. */
  code: string;
  /** Who brought this player in; '' when nobody. */
  referredBy: string;
  /** New enough (first 14 days, before match five) to still enter a code. */
  canEnterCode: boolean;
  /** The case this player received for joining with a code; '' = not yet. */
  joinedCase: string;
  /** How many cases that was (20 Dec 2026); 0 for the one case given before then. */
  joinedCases?: number;
  matchesNeeded: number;
  /** How many cases each side gets now. */
  rewardCases?: number;
  /** Players who used this player's creator code: -1 when they have none. Numbers only, never who. */
  creatorUsed?: number;
  /** How many of those earned the reward. */
  creatorRewarded?: number;
  /** Everyone this player brought in, newest first. */
  friends: ReferralFriend[];
}

/** One friend brought in with this player's code. */
export interface ReferralFriend {
  steamId: string;
  name: string;
  /** Matches they have finished (maps not left early), in total. */
  matches: number;
  /** Both players have been given their case. */
  rewarded: boolean;
  /** The case YOU received for bringing them in; '' = not yet. */
  caseName: string;
  /** How many cases that was; 0 for the one case given before 20 Dec 2026. */
  cases?: number;
  /** No reward for this one (the new player played on your own PC, or one already rewarded). */
  refused?: boolean;
}

/** A creator code (admin/creator-codes). */
export interface CreatorCode {
  code: string;
  /** Whose code it is. */
  steamId: string;
  ownerName: string;
  label: string;
  createdAt: number;
  /** Players who typed it, and how many of them earned the reward. */
  joined: number;
  finished: number;
}

/** What a used friend or creator code pays (admin/creator-codes, 20 Dec 2026). */
export interface ReferralSettings {
  cheap: number;
  medium: number;
  expensive: number;
  /** The creator's wallet money, in US cents. */
  creatorCents: number;
  /** Staff are told when one player has brought in this many. */
  alertFrom: number;
  /** Unopened cases are taken back after a cheating ban within this many days. */
  takeBackDays: number;
}

/** Something staff should look at about a reward. */
export interface ReferralAlert {
  id: string;
  kind: string;
  inviterId: string;
  inviterName: string;
  newId: string;
  newName: string;
  creator: boolean;
  paidCount: number;
  at: number;
}

