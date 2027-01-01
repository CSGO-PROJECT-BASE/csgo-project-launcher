/**
 * Shared native <-> React contract.
 *
 * The payload types are GENERATED from the C++ that sends them -- see
 * generated.ts and tools/generate_bridge_types.py. They are not transcribed by
 * hand any more, because transcription drifts silently: a field added on the
 * native side and forgotten here reads as `undefined` and the page just shows
 * nothing.
 *
 * The hand-written types are in payloads/, one file per feature (split up on
 * 19 Dec 2026); this file passes them all on, so pages import from here.
 *
 * payloads/commands.ts holds the COMMAND MAP: the set of commands the
 * launcher answers and the result each one produces. It has to match
 * register_bridge_commands() in src/bridge_commands.cpp (and the feature files in src/bridge), and it is what makes a
 * mistyped command name a compile error instead of a promise that rejects at
 * runtime.
 */

export type { BackendMode, HostStatus } from './generated';
export type { MoneyFormat } from '../money';

export * from './payloads/connection';
export * from './payloads/commands';
export * from './payloads/player';
export * from './payloads/missions';
export * from './payloads/friends';
export * from './payloads/matchmaking';
export * from './payloads/ratings';
export * from './payloads/inventory';
export * from './payloads/pass';
export * from './payloads/stickers';
export * from './payloads/charms';
export * from './payloads/itemPreview';
export * from './payloads/trading';
export * from './payloads/party';
export * from './payloads/matches';
export * from './payloads/shop';
export * from './payloads/seasons';
export * from './payloads/news';
export * from './payloads/teams';
export * from './payloads/auction';
export * from './payloads/skinDatabase';
export * from './payloads/profile';
export * from './payloads/cup';
export * from './payloads/duels';
export * from './payloads/quickSell';
export * from './payloads/major';
export * from './payloads/quickOpen';
export * from './payloads/tradeUps';
export * from './payloads/montage';
export * from './payloads/clipsAndDemos';
export * from './payloads/servers';
export * from './payloads/settings';
export * from './payloads/events';
export * from './payloads/joinLauncher';
export * from './payloads/warmup';
