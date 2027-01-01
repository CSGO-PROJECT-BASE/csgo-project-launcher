/**
 * Teams and League, player and admin side.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';

/** cs::AdminPermissions -- which moderation panels this account may see. */
/** team/features. */
export interface TeamFeatures {
  /** The launcher answered at all (false = old host, or transport failure). */
  available: boolean;
  /** Draw the team pages for THIS account. */
  teamMode: boolean;
  /**
   * 24 Dec 2026: the host could not be asked just now. The rest is the last
   * good answer if the launcher had one, otherwise "off"; it is not a real
   * "no", and the launcher asks again (useTeamFeatures retries).
   */
  unreadable?: boolean;
  isAdmin: boolean;
  /** Admins only: the two gate keys and what this admin may operate. */
  enabled?: boolean;
  adminPreview?: boolean;
  canAdmin?: boolean;
  canCredit?: boolean;
}

/** One team season (team_seasons). Ids are strings; times are epoch seconds UTC. */
export interface TeamSeason {
  seasonId: string;
  name: string;
  startsAt: number;
  endsAt: number;
  status: 'upcoming' | 'running' | 'finished';
  majorId: string;
  /** 24 Dec 2026: ended, its last league matches still being counted (prizes and the Major wait). */
  counting?: boolean;
  /** Admin pages: why its prizes or Major still wait, in plain words ('' = nothing waits). */
  closeNote?: string;
  createdAt?: number;
  createdBy?: string;
  updatedAt?: number;
  updatedBy?: string;
}

/** team/seasons. */
export interface TeamSeasonsView {
  available: boolean;
  seasons: TeamSeason[];
  /** The running season, or null between an admin-created gap. */
  current: TeamSeason | null;
  now: number;
  /** 20 Dec 2026: when the new League starts. Missing from an older host. */
  newLeague?: { startsAt: number; started: boolean; oldClosed: boolean };
}

/** A team as every list and header shows it. Ids are strings. */
export interface TeamSummary {
  teamId: string;
  name: string;
  tag: string;
  hasLogo: boolean;
  /** 64 px PNG, base64, when the call carried thumbs; '' otherwise. */
  logo64: string;
  ownerSteamId: string;
  createdAt: number;
  disbandedAt: number;
  memberCount: number;
  renamedAt: number;
  createdSeasonId: string;
}

export type TeamRole = 'owner' | 'manager' | 'member';

export interface TeamMember {
  steamId: string;
  name: string;
  role: TeamRole;
  joinedAt: number;
  lastSeenAt: number;
  lastLoginAt: number;
  /** 0 while placing. */
  skillRating: number;
  placing: boolean;
}

export interface TeamJoinRequest {
  requestId: string;
  teamId: string;
  steamId: string;
  name: string;
  teamName: string;
  teamTag: string;
  createdAt: number;
  status: string;
}

export interface TeamInvite {
  inviteId: string;
  teamId: string;
  steamId: string;
  name: string;
  invitedBy: string;
  invitedByName: string;
  teamName: string;
  teamTag: string;
  createdAt: number;
  expiresAt: number;
  status: string;
}

/** team/home. */
export interface TeamHome {
  available: boolean;
  team: TeamSummary | null;
  role: TeamRole | null;
  logo256?: string;
  members: TeamMember[];
  /** Managers only: what is waiting on the team. */
  requests?: TeamJoinRequest[];
  invites?: TeamInvite[];
  /** No team: what is waiting on the player. */
  myInvites?: TeamInvite[];
  myRequests?: TeamJoinRequest[];
  canClaim?: boolean;
  rosterLocked?: boolean;
  rosterLockReason?: string;
  cooldownUntil: number;
  create: { allowed: boolean; reasons: string[]; feeCents: number; minGames: number };
  walletCents: number;
  gamesPlayed: number;
  lft: { enabled: boolean; note: string };
  config: {
    maxMembers: number;
    maxManagers: number;
    renameFeeCents: number;
    renameCooldownDays: number;
    inviteExpiryDays: number;
    maxPendingRequests: number;
    logoMaxBytes: number;
    ownerInactiveDays: number;
  };
  /** Pending invites (no team) or pending join requests (manager): the sidebar badge. */
  badge: number;
  now: number;
  /** The display currency, attached by the launcher, for the fees above. */
  money?: MoneyFormat;
  /** Step 3 (on a team only): the season row and rank. */
  standing?: {
    seasonId: string;
    seasonName: string;
    seasonRunning: boolean;
    rank: number;
    points: number;
    wins: number;
    losses: number;
    matchesPlayed: number;
    minMatches: number;
  };
  /** Whether the team can enter the team queue, and why not. */
  queue?: { eligible: boolean; reasons: string[]; teamsSearching: number; challengesEnabled: boolean };
  /** The team's newest scored match within the last 30 minutes (the post-match line). */
  recentMatch?: TeamMatch | null;
  challenges?: { incoming: TeamChallenge[]; outgoing: TeamChallenge[]; accepted: TeamChallenge | null };
  /** 25 Oct 2026: matches set for a date and time, open ones and the last day's closed ones. */
  scheduled?: TeamScheduledMatch[];
}

/** team/get. */
export interface TeamView {
  available: boolean;
  team: TeamSummary;
  logo256: string;
  members: TeamMember[];
  viewer: {
    role: TeamRole | null;
    onAnotherTeam: boolean;
    pendingRequestId: string | null;
    canRequest: boolean;
    reasons: string[];
  };
  requests?: TeamJoinRequest[];
  invites?: TeamInvite[];
  maxMembers: number;
  now: number;
}

/** team/list. */
export interface TeamListView {
  available: boolean;
  teams: TeamSummary[];
  maxMembers: number;
}

/** team/of. */
export interface TeamOfView {
  available: boolean;
  team: TeamSummary | null;
  role: TeamRole | null;
  joinedAt?: number;
}

export interface LftPlayer {
  steamId: string;
  name: string;
  note: string;
  skillRating: number;
  placing: boolean;
  gamesPlayed: number;
  lastSeenAt: number;
  since: number;
}

/** team/lft-list. */
export interface LftListView {
  available: boolean;
  players: LftPlayer[];
  /** The viewer is an owner/manager: rows get an Invite button. */
  canInvite: boolean;
  now: number;
}

/** team/player-search. */
export interface PlayerSearchResult {
  players: { steamId: string; name: string; onTeam: boolean }[];
}

/** One team match, from the perspective of `teamId`. */
export interface TeamMatch {
  matchId: string;
  seasonId: string;
  map: string;
  playedAt: number;
  source: 'queue' | 'challenge' | 'major';
  farmed: boolean;
  voided: boolean;
  voidReason: string;
  teamId: string;
  teamName: string;
  teamTag: string;
  opponentId: string;
  opponentName: string;
  opponentTag: string;
  roundsFor: number;
  roundsAgainst: number;
  pointsDelta: number;
  result: 'W' | 'L' | 'T';
  lobbyId: string;
}

export interface TeamMatchPlayerLine {
  steamId: string;
  name: string;
  kills: number;
  deaths: number;
  headshots: number;
  damage: number;
  rounds: number;
  disconnected: boolean;
  /** False when elo_history has no row for this player on this map. */
  eloKnown: boolean;
  eloBefore: number;
  eloAfter: number;
  eloDelta: number;
  placement: boolean;
}

export interface TeamMatchSide {
  teamId: string;
  name: string;
  tag: string;
  logo64: string;
  rounds: number;
  pointsDelta: number;
  winner: boolean;
  /** The viewer's own team (or side A when they were in neither). */
  mine: boolean;
  /** Standing in the match's season as the table reads NOW. rank 0 = unranked. */
  standing: {
    rank: number;
    teamsRanked: number;
    points: number;
    wins: number;
    losses: number;
    roundDiff: number;
    matchesPlayed: number;
    minMatches: number;
  };
  players: TeamMatchPlayerLine[];
  totals: { kills: number; deaths: number; headshots: number; damage: number };
}

/** team/match. */
export interface TeamMatchDetail {
  available: boolean;
  match: TeamMatch;
  season: TeamSeason | null;
  /** Side A first, then B; `mine` marks the viewer's. */
  teams: TeamMatchSide[];
  rounds: number;
  now: number;
}

export interface TeamLeaderboardRow {
  teamId: string;
  name: string;
  tag: string;
  logo64: string;
  /** 1-based; every team is ranked from its first day (8 Oct 2026). */
  rank: number;
  points: number;
  rawPoints: number;
  wins: number;
  losses: number;
  roundDiff: number;
  matchesPlayed: number;
  /** Whether this placement would be paid at season end (matchesPlayed >= minMatches). */
  rewardEligible: boolean;
  disbanded: boolean;
  memberCount: number;
  /** Last five results, oldest first: "WLWWT". */
  form: string;
  /** New league seasons only (24 Dec 2026): the score with two decimals, the sum behind it, and draws. */
  score?: string;
  scoreSum?: string;
  draws?: number;
}

/** team/leaderboard. */
export interface TeamLeaderboard {
  available: boolean;
  season: TeamSeason | null;
  seasons: { seasonId: string; name: string; status: string }[];
  /** Every team, in rank order (the name is historical: nobody is unranked any more). */
  ranked: TeamLeaderboardRow[];
  /** Season matches a team needs before its placement pays a reward. */
  minMatches: number;
  /** A season of the new league (24 Dec 2026): ranked by score. Absent from older hosts. */
  league?: boolean;
  /** New league seasons: the numbers the score rule's text needs. */
  rules?: { minRounds: number; sameFivePerSeason: number; startMatches: number; startAverage: number };
  pointsFloor: boolean;
  teamsSearching: number;
  now: number;
  money?: MoneyFormat;
}

/** One named catalog item a Major placement gives. */
export interface TeamRewardItem {
  name: string;
  quantity: number;
  statTrak: boolean;
}

/** One placement's prize, paid per rostered member. Money is US cents. */
export interface TeamRewardTier {
  placement: number;
  cheap: number;
  medium: number;
  expensive: number;
  /** League only; the Major pays money from the prize pool (10 Oct 2026). */
  moneyCents: number;
  /** Major only: this placement's share of the prize pool, in percent. */
  poolPercent: number;
  /** Major only; the leaderboard's is always empty. */
  items: TeamRewardItem[];
  updatedBy: string;
  updatedAt: number;
}

/** team/rewards: both prize tables (8 Oct 2026). */
export interface TeamRewards {
  available: boolean;
  league: TeamRewardTier[];
  major: TeamRewardTier[];
  /** Season matches a team needs before its leaderboard placement is paid. */
  minMatches: number;
  maxPlacements: number;
  maxCases: number;
  /** 24 Nov 2026: the Major's own cases-per-band limit (higher than the league's). Absent from older hosts. */
  maxMajorCases?: number;
  maxItems: number;
  maxItemQuantity: number;
  maxMoneyCents: number;
  /** False on a host with no inventory to pay from (items cannot be checked or paid). */
  granterReady: boolean;
  /** The Major prize pool, US cents; -1 when this host cannot read it (10 Oct 2026). */
  poolCents: number;
  money: MoneyFormat;
}

// ---- the auction house (10 Oct 2026) --------------------------------------

/** One ledger row of admin/team-reward-grants. */
export interface TeamRewardGrant {
  seasonId: string;
  kind: 'league' | 'major';
  teamId: string;
  teamName: string;
  steamId: string;
  name: string;
  placement: number;
  moneyCents: number;
  cases: string[];
  items: TeamRewardItem[];
  itemsGranted: boolean;
  /** 24 Dec 2026: on the admin's list; error says why. Paying skips it until an admin answers. */
  needsAdmin?: boolean;
  moneyCredited: boolean;
  complete: boolean;
  error: string;
  createdAt: number;
  completedAt: number;
}

/** admin/team-rewards-pay's summary. */
export interface TeamRewardPaySummary {
  kind: 'league' | 'major';
  seasonId: string;
  seasonName: string;
  paid: number;
  already: number;
  resumed: number;
  skipped: number;
  failed: number;
  /** 24 Dec 2026: prizes put on the admin's list (could not be given, or might already have been). */
  held?: number;
  teams: {
    teamId: string;
    name: string;
    placement: number;
    status: 'paid' | 'already' | 'skipped' | 'failed' | 'check';
    detail: string;
  }[];
}

export interface TeamAvailabilityBlock {
  /** 0 = Sunday .. 6 = Saturday, UTC. */
  day: number;
  /** Minutes from 00:00 UTC; end is exclusive. */
  start: number;
  end: number;
}

export interface TeamMapAxis {
  map: string;
  engine: string;
  games: number;
  wins: number;
  inPool: boolean;
}

export interface TeamPlayerStatRow {
  steamId: string;
  name: string;
  role: TeamRole | 'former';
  joinedAt: number;
  current: boolean;
  skillRating: number;
  placing: boolean;
  matches: number;
  kills: number;
  deaths: number;
  headshots: number;
  damage: number;
  rounds: number;
}

/** team/stats. */
export interface TeamStats {
  available: boolean;
  teamId: string;
  season: TeamSeason | null;
  seasons: { seasonId: string; name: string; status: string }[];
  header: {
    rank: number;
    teamsRanked: number;
    points: number;
    rawPoints: number;
    wins: number;
    losses: number;
    roundDiff: number;
    matchesPlayed: number;
    minMatches: number;
  };
  /** Last ten, oldest first. */
  form: TeamMatch[];
  maps: TeamMapAxis[];
  players: TeamPlayerStatRow[];
  /** played_at stamps over the last `activityDays`, for the local-time heatmap. */
  activity: number[];
  activityDays: number;
  availability: TeamAvailabilityBlock[];
  availabilityNudge: boolean;
  canEditAvailability: boolean;
  matchesTotal: number;
  now: number;
}

/** Why a saved league match did not count (24 Dec 2026). */
export type LeagueMatchReason =
  | ''
  | 'unfinished'
  | 'same_team'
  | 'same_five'
  | 'removed'
  | 'no_season'
  | 'late';

/** One map of the new league, from the team's side. */
export interface LeagueMatch {
  lobbyId: string;
  mapNumber: number;
  map: string;
  formedAt: number;
  playedAt: number;
  result: 'win' | 'loss' | 'draw' | 'gave_up';
  roundsFor: number;
  roundsAgainst: number;
  /** The other side queued as one party of five. */
  opponentFive: boolean;
  counted: boolean;
  points: number;
  reason: LeagueMatchReason;
  /** Empty when the other side played for no team. */
  opponentId: string;
  opponentName: string;
  opponentTag: string;
}

/** team/league-matches: a team's league matches this season, newest first. */
export interface LeagueMatchesPage {
  /** False for a season of the old league: nothing to show. */
  league: boolean;
  seasonId: string;
  seasonName: string;
  minMatches: number;
  pointsOn: boolean;
  matches: LeagueMatch[];
  total: number;
  points?: number;
  counted?: number;
  score?: string;
  scoreSum?: string;
  /** The numbers the texts need. Missing from a round 1 host. */
  rules?: { minRounds: number; sameFivePerSeason: number; startMatches: number; startAverage: number };
  /** The season has ended and its last matches are still being counted. */
  counting?: boolean;
}

/** team/matches. */
export interface TeamMatchesPage {
  available: boolean;
  matches: TeamMatch[];
  total: number;
  page: number;
  pageSize: number;
}

/** A League match set for a date and time (25 Oct 2026). */
export interface TeamScheduledMatch {
  challengeId: string;
  fromTeamId: string;
  fromName: string;
  fromTag: string;
  toTeamId: string;
  toName: string;
  toTag: string;
  /** Unix seconds. */
  scheduledAt: number;
  status: 'pending' | 'accepted' | 'declined' | 'withdrawn' | 'called_off' | 'played' | 'missed' | 'expired';
  note: string;
  awaitingTeamId: string;
  /** The viewer's team has to answer it. */
  yourTurn: boolean;
  /** Agreed, and the two teams are paired with each other right now. */
  live: boolean;
  windowOpensAt: number;
  windowClosesAt: number;
}

export interface TeamChallenge {
  challengeId: string;
  fromTeamId: string;
  fromName: string;
  fromTag: string;
  toTeamId: string;
  toName: string;
  toTag: string;
  expiresAt: number;
  accepted: boolean;
}

/** admin/team-teams: a list, or one team in full. */
export interface AdminTeamsView {
  teams?: TeamSummary[];
  team?: TeamSummary;
  logo256?: string;
  members?: (TeamMember & { cooldownUntil: number })[];
}

/** admin/team-seasons. */
export interface AdminTeamSeasons {
  available: boolean;
  seasons: TeamSeason[];
  now: number;
  defaultLengthDays: number;
  /** False while both gate keys are off: the clock is stopped. */
  rolloverActive: boolean;
}

/** One row of admin/team-config: a key from team_config.hpp with its live value. */
export interface AdminTeamConfigKey {
  key: string;
  kind: 'bool' | 'int' | 'text';
  value: string;
  defaultValue: string;
  min: number;
  max: number;
  group: string;
  description: string;
}

/** admin/team-config. */
export interface AdminTeamConfig {
  available: boolean;
  keys: AdminTeamConfigKey[];
  enabled: boolean;
  adminPreview: boolean;
  activeTeams: number;
}

/** admin/team-wipe. */
export interface AdminTeamWipeResult {
  teams: number;
  members: number;
  requests: number;
  invites: number;
  seasons: number;
  matches: number;
  majors: number;
  message: string;
}
