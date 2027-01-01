/**
 * Compile-time tests for the bridge contract.
 *
 * Nothing here runs. The file is never imported, so it is not in the bundle --
 * but `tsc --noEmit` checks it as part of `npm run build`, which makes these
 * assertions part of the build.
 *
 * The negative cases use `@ts-expect-error`, which is the important half: if a
 * call that SHOULD be rejected ever becomes legal, TypeScript reports the
 * unused `@ts-expect-error` and the build fails. A type-level guarantee that is
 * only tested by things that compile is not tested at all.
 *
 * This exists because a real regression got through: `invoke` was first written
 * with a conditional rest tuple for its params, which reads well at concrete
 * call sites and cannot be resolved inside a generic wrapper. Every concrete
 * call typechecked; useCommandOnce did not.
 */

import { bridge } from './bridge';
import type { CommandName, CommandResult, HostInfo, HostStatus } from './types';

// -- positive: concrete call sites resolve to the right result types --------

export async function concreteCallSites(): Promise<void> {
  const info: HostInfo = await bridge.invoke('host/status');
  const client: HostStatus = await bridge.invoke('client/status');
  const maximized: boolean = await bridge.invoke('window/toggle-maximize');
  const state: { maximized: boolean } = await bridge.invoke('window/state');
  void info;
  void client;
  void maximized;
  void state;
}

// -- positive: a generic wrapper still compiles ----------------------------
//
// This is useCommandOnce's exact shape: K is still open when invoke is called.

export function genericWrapper<K extends CommandName>(command: K): Promise<CommandResult<K>> {
  return bridge.invoke(command);
}

// -- negative: each of these MUST stay a compile error ---------------------

export async function rejectedCallSites(): Promise<void> {
  // A command name that does not exist.
  // @ts-expect-error unknown command name
  await bridge.invoke('client/statuss');

  // The wrong result type.
  // @ts-expect-error host/status returns HostInfo, not number
  const wrongType: number = await bridge.invoke('host/status');
  void wrongType;

  // @ts-expect-error window/state returns an object, not boolean
  const alsoWrong: boolean = await bridge.invoke('window/state');
  void alsoWrong;

  // Params passed to a command that takes none.
  // @ts-expect-error window/close takes no parameters
  await bridge.invoke('window/close', { force: true });

  // @ts-expect-error host/status takes no parameters
  await bridge.invoke('host/status', 5);
}

// -- events: the same guarantees on the push channel ----------------------

export function eventSubscriptions(): void {
  const stop = bridge.on('client.status-changed', () => {});
  stop();

  // @ts-expect-error unknown event name
  bridge.on('client.status-chagned', () => {});
}

// -- the runtime command list stays exhaustive ----------------------------
//
// EXPECTED_COMMANDS is what the stale-launcher check compares against, and it
// has to be a RUNTIME list because a type is erased. That makes it the one
// place a new command can be forgotten without anything noticing -- so the
// omission is made a compile error here.

import { EXPECTED_COMMANDS, OPTIONAL_COMMANDS } from './contract';

// Every entry is a real command name. `satisfies` in contract.ts already says
// so; this restates it where the negative cases live.
const _names: readonly CommandName[] = EXPECTED_COMMANDS;
void _names;
const _optionalNames: readonly CommandName[] = OPTIONAL_COMMANDS;
void _optionalNames;

/**
 * Fails to compile unless `T` is `never`.
 *
 * The first attempt at this was `const x: Record<Missing, never> = {} as Record<Missing, never>`,
 * which type-checks no matter what Missing is -- a cast always compiles. It was
 * written, it looked like a check, and removing 'trade/mine' from the list
 * below passed. A constraint is what actually bites.
 */
type AssertNever<T extends never> = T;

// Every command name appears in one of the two lists. One added to
// BridgeCommands and forgotten in both leaves it in this Exclude, which is then
// not `never`.
//
// Both lists are needed here, and only EXPECTED_COMMANDS is used by
// missingCommands(): the split is the whole point. A command that a player
// build genuinely does not have must not be counted against it, and a command
// that every build should have must be. Accounting for both here is what stops
// "make the banner shut up" from being solved by quietly moving a name into
// OPTIONAL_COMMANDS -- that is now a deliberate edit to a list whose comment
// says what it means.
type Listed = (typeof EXPECTED_COMMANDS)[number] | (typeof OPTIONAL_COMMANDS)[number];
export type NoCommandUnlisted = AssertNever<Exclude<CommandName, Listed>>;

// The two lists are disjoint. A name in both would be checked as required and
// documented as optional, and the one that bit would depend on read order.
type Overlap = (typeof EXPECTED_COMMANDS)[number] & (typeof OPTIONAL_COMMANDS)[number];
export type NoCommandInBothLists = AssertNever<Overlap>;
