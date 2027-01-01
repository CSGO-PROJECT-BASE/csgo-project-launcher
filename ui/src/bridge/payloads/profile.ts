/**
 * Player profiles, levels, member perks and Case Watch.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { PresenceLabel } from './friends';
import type { RankStep } from './player';
import type { RecentMatch } from './matches';
import type { TradeItem } from './trading';

/**
 * The Play page's bonus bar (4 Nov 2026): first win of the day, the 7 day
 * streak, welcome back and the party bonus, from the host.
 */
export interface BonusStatus {
  firstWinReady: boolean;
  /** Days in a row so far (0 when broken or not started). */
  streakDays: number;
  streakTarget: number;
  streakPlayedToday: boolean;
  /** The streak was finished today (its bundle was given). */
  streakDoneToday: boolean;
  streakCases: number;
  /** Last match was a week or more ago: the next one pays the welcome back reward. */
  welcomeBack: boolean;
  welcomeBackMoneyCents: number;
  welcomeBackMoney: string;
  partyBonus: boolean;
  /** When the UK day ends (the first win comes back). */
  dayEndsAt: number;
  /** Bonuses given in the last 6 hours, newest first. */
  recent: { kind: 'first_win' | 'streak' | 'party' | 'welcome_back' | 'come_and_play' | string; detail: string; at: number }[];
}

/** End of match drops for one result: guaranteed cases, skins, and random slots. */
export interface DropTable {
  cases: number;
  skins: number;
  random: number;
}

/** admin/member-perks: what the Supporter and Supporter+ memberships give. */
export interface MemberPerks {
  /** Who may make highlight clips. "daily": members as many as they like, everyone else freeClips a day. */
  clips: 'members' | 'daily' | 'everyone' | 'off';
  /** 19 Nov 2026, free and paid limits. */
  freeClips: number;
  lockReplay: boolean;
  replayHours: number;
  lockStats: boolean;
  lockCoach: boolean;
  nameColours: boolean;
  /** Off: members get exactly what a player without a membership gets. */
  extraDrops: boolean;
  supporterWin: DropTable;
  supporterLoss: DropTable;
  plusWin: DropTable;
  plusLoss: DropTable;
  /** 25 Oct 2026: the auction tax each membership pays, in percent. */
  taxSupporter: number;
  taxPlus: number;
  /** Percentage points each membership adds to quick sell rates. */
  quickSupporter: number;
  quickPlus: number;
  /** The most of each the host accepts. */
  saleLimits: { tax: number; quick: number };
  /** The most of each the game servers accept. */
  limits: DropTable;
  defaults: MemberPerks;
  message?: string;
}

/** The Elo host's answer about one player's rank. */
export interface ProfileElo {
  known: boolean;
  ratingVisible?: boolean;
  placementsPlayed?: number;
  placementsRequired?: number;
  /** null while the host is withholding it -- never substituted with a zero. */
  skillRating?: number | null;
  rankTier?: string | null;
  /** The Wingman rating, same rules. Absent from a host older than it. */
  wingman?: {
    ratingVisible: boolean;
    placementsPlayed: number;
    placementsRequired: number;
    skillRating: number | null;
    rankTier: string | null;
  };
  /** Every rank and where it starts, for the next rank bar (23 Dec 2026). */
  ladder?: RankStep[];
  /** The least a win pays (15). */
  winAtLeast?: number;
}

/**
 * Lifetime totals across every scored map, straight out of `elo_history`.
 *
 * This is everything the profile's Performance radar is derived from. The
 * derivations, in one place so they cannot drift (and so nobody has to guess
 * which denominator a figure uses):
 *
 *   KILLS  avg kills per MATCH        kills / matches
 *   ADR    avg damage per ROUND       damage / rounds
 *   K/D    ratio, 2dp                 kills / deaths
 *   WIN%   games won vs lost          wins / (wins + losses)   -- not rounds
 *   SURV   % of rounds survived       1 - (deaths / rounds)
 *   HS%    headshots as % of kills    headshots / kills
 *
 * SURV works because you die at most once per round, so `deaths` IS the count
 * of rounds not survived. There is no separate column for it and none is
 * needed.
 */
export interface ProfileStats {
  matches: number;
  wins: number;
  losses: number;
  ties: number;
  kills: number;
  deaths: number;
  damage: number;
  /** Rounds played: SUM(rounds_won + rounds_lost). */
  rounds: number;
  headshots: number;
  /**
   * How many stored matches actually reported a headshot.
   *
   * 0 headshots over 200 matches is indistinguishable from "the column was
   * added and nothing has written to it yet", and showing HS% 0 for the second
   * case would be the schema lying about the player. When this is 0, the radar
   * renders HS% as unavailable rather than as zero.
   *
   * Undefined at runtime on a launcher built before this field existed --
   * read it defensively, as `hasHeadshotData` in Profile.tsx does.
   */
  headshotMatches: number;
}

export interface ProfileMatches {
  known: boolean;
  error?: string;
  stats?: ProfileStats;
  rows?: RecentMatch[];
  /**
   * Every season this player has scored maps in, oldest first, as INTERNAL
   * season numbers (see season.ts). What the profile's season picker is built
   * from; the figures behind each option come from `elo/season-stats`.
   *
   * Undefined on a launcher built before the picker existed.
   */
  seasons?: number[];
}

export interface ProfileInventory {
  known: boolean;
  error?: string;
  items?: TradeItem[];
  /** The display currency, for the "of priced items" total. Sent with `items`. */
  money?: MoneyFormat;
  /** M39: host item ids of the showcase, in slot order (up to 8). */
  showcase?: number[];
}

export interface ProfileFriend {
  steamId: string;
  persona: string;
  presence: PresenceLabel;
}

export interface ProfileFriends {
  known: boolean;
  error?: string;
  rows?: ProfileFriend[];
}

/**
 * What only this launcher knows about its OWN account: wallet, MVP stars,
 * premium, moderation. Present on your own profile and absent on anyone
 * else's, because ClientState models the signed-in player and nobody else --
 * sending a confident zero for a stranger would be worse than sending nothing.
 */
export interface ProfileAccount {
  walletCents: number;
  wallet: string;
  mvpStars: number;
  premium: boolean;
  supporterBadge: boolean;
  banned: boolean;
  banReason: string;
  banExpiresAt: number;
  wins: number;
  losses: number;
}

export interface ProfileView {
  steamId: string;
  isOwn: boolean;
  /** May be empty for a player this launcher has no relationship with. */
  persona: string;
  /**
   * null when unknowable. The launcher can see its own status and a friend's;
   * for a stranger it has nothing, and the classic page's "Offline" there was
   * a statement about someone nobody had heard from.
   */
  presence: PresenceLabel | null;
  isFriend: boolean;
  friendRequestPending: boolean;
  elo: ProfileElo;
  matches: ProfileMatches;
  inventory: ProfileInventory;
  friends: ProfileFriends;
  account?: ProfileAccount;

  /**
   * What this player wrote about themselves. Empty means they have not.
   *
   * PUBLIC: everyone who opens the profile sees the same text. Empty is the
   * normal state and the page omits the block entirely rather than drawing an
   * empty one — a profile is not incomplete for having no bio.
   *
   * Already sanitised by the launcher: no control characters, no newlines,
   * whitespace collapsed, length capped. Render it as text.
   *
   * Undefined on a launcher built before bios existed, which reads the same as
   * empty at every use site.
   */
  bio?: string;
  /**
   * The limit, in characters, SENT rather than hard-coded here.
   *
   * The column width, the launcher's truncation and this counter have to agree,
   * and the way they stop agreeing is a number typed into a fourth place. The
   * editor counts down to whatever the launcher says.
   */
  bioMaxLength?: number;
  /** Commends this player has received from teammates. Absent from an older launcher. */
  commends?: number;
  /**
   * Whether THIS viewer may clear this bio — an admin build with a whitelisted
   * account, looking at somebody else.
   *
   * Decides whether the button is DRAWN, not whether the action is allowed:
   * the launcher re-checks the capability on the way in, as it does for every
   * moderation command.
   */
  canClearBio?: boolean;
  /**
   * Whether THIS viewer may rename this profile: their own, on a community
   * backend. Decides whether the control is drawn; the host re-validates.
   */
  canRename?: boolean;
  /**
   * Their own profile, with a name already chosen: names are locked, so the
   * page draws a button to the Shop's Name Change instead of the editor.
   */
  renameInShop?: boolean;
  /**
   * The Steam persona underneath a chosen name, on the viewer's own profile
   * only -- so the editor can say what clearing the name goes back to. Empty
   * for anybody else's profile.
   */
  steamPersona?: string;
  /** Length bounds for a chosen name, in characters, sent by the launcher. */
  nameMinLength?: number;
  nameMaxLength?: number;
  /**
   * The characters a chosen name may use besides ASCII letters and digits
   * (" _-." today), sent by the launcher so the editor can refuse the rest as
   * it is typed. The host is what actually enforces it -- the name is forced
   * onto the player on the game server, so it has to survive chat, the
   * console and the match config unchanged.
   */
  nameAllowedExtra?: string;
}

/**
 * Level, XP and Prestige (profile/progress, 2 Nov 2026). The fields marked
 * optional are only sent for your own profile.
 */
export interface ProgressView {
  isOwn: boolean;
  /** 1 to 40. */
  level: number;
  /** XP into the current level, 0 to xpPerLevel - 1. */
  levelXp: number;
  xpPerLevel: number;
  /** Prestiges done; 0 before the first. */
  prestige: number;
  /** The medal held now ("Prestige 11"), '' before the first. */
  medalName: string;
  medalDef: number;
  /** Weeks in a row that reached XP Overload, 0 when the streak has ended. */
  streak: number;
  weekXp?: number;
  weekCap?: number;
  overload?: boolean;
  bonusLeft?: number;
  /** The host is still giving XP for matches played before XP existed. */
  catchUp?: boolean;
  watchEligible?: boolean;
}

/** One Case Watch case you were given (profile/watch). */
export interface WatchCaseRow {
  caseId: string;
  assignedAt: number;
  /** 0 when not answered yet. */
  answeredAt: number;
  /** Raw map token, de_mirage. */
  map: string;
  /** cheating | griefing | clear | waiting | postponed */
  verdict: string;
  /** open | cheating | griefing | clear | split | expired */
  outcome: string;
  /** 1 right, 0 wrong, -1 not decided or split. */
  agreed: number;
  /** The case given with the XP, '' for none. */
  reward: string;
}

export interface WatchHistoryView {
  eligible: boolean;
  /** Why not, when not eligible. */
  why: string;
  decided: number;
  agreed: number;
  answered: number;
  today: number;
  perDay: number;
  watchXp: number;
  cases: WatchCaseRow[];
}
