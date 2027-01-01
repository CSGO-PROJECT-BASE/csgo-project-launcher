import type { MessageKey } from './i18n/catalog';

// Plain words for the Windows errors that stop the game starting (16 Dec
// 2026). The launcher only knows "Launch failed from configured path (Win32
// error 225)", which told players nothing. Two of those errors have a fix
// the player can do themselves, so they get the steps in their own language,
// with the error number kept at the end for staff:
//   225, 226  ERROR_VIRUS_INFECTED / ERROR_VIRUS_DELETED: an antivirus
//             (usually Windows Security) blocked or removed the game's exe.
//   4551      ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION: Smart App Control, or
//             a work or school app control policy, would not let it run.
//   4556      (22 Dec 2026) Smart App Control's reputation check said no:
//             the same steps as 4551.
// Any other message is shown exactly as it came.
const WINDOWS_ERROR = /\(Win32 error (\d+)\)/;

const STEPS: Record<string, MessageKey> = {
  '225': 'sys.launch.antivirus',
  '226': 'sys.launch.antivirus',
  '4551': 'sys.launch.appControl',
  '4556': 'sys.launch.appControl',
};

/**
 * The common failed starts. The launcher's English sentences are matched by
 * how they start, so each gets plain words in the player's language and, where
 * there is one, a button (LaunchHelpDialog).
 */
export type LaunchProblemKind = 'alreadyOpen' | 'missingFile' | 'blocked' | 'other';

export function launchProblemKind(message: string): LaunchProblemKind {
  if (message.startsWith('The game is already open')) return 'alreadyOpen';
  if (message.startsWith('The game file CSGO Project.exe is missing') || message.startsWith('Game executable not found')) {
    return 'missingFile';
  }
  const code = WINDOWS_ERROR.exec(message)?.[1];
  if (code && STEPS[code]) return 'blocked';
  return 'other';
}

const KIND_TEXT: Partial<Record<LaunchProblemKind, MessageKey>> = {
  alreadyOpen: 'sys.launch.alreadyOpen',
  missingFile: 'sys.launch.missingFile',
};

export function explainLaunchError(message: string, t: (key: MessageKey) => string): string {
  const code = WINDOWS_ERROR.exec(message)?.[1];
  const steps = code ? STEPS[code] : undefined;
  if (code && steps) {
    return `${t(steps)} (${t('sys.launch.windowsError').replace('{code}', code)})`;
  }
  const kindText = KIND_TEXT[launchProblemKind(message)];
  if (kindText) {
    // The host's own reason stays at the end for staff, like the Windows number.
    const detail = /could not check it \(([^)]*)\)/.exec(message)?.[1];
    return detail ? `${t(kindText)} (${detail})` : t(kindText);
  }
  return message;
}

// The old "FPS boost" start options the launcher takes out (22 Dec 2026)
// come back from it as "-high was taken out: ..." in English; these are
// shown in the player's language. Anything else is shown as it came.
const BOOST_NOTES: Record<string, MessageKey> = {
  disable_d3d9ex: 'sys.settings.args.boost.disable_d3d9ex',
  dxlevel: 'sys.settings.args.boost.dxlevel',
  high: 'sys.settings.args.boost.high',
  threads: 'sys.settings.args.boost.threads',
  nopreload: 'sys.settings.args.boost.nopreload',
  preload: 'sys.settings.args.boost.preload',
};

export function translateArgsNote(note: string, t: (key: MessageKey) => string): string {
  const name = /^-(\w+) was taken out: /.exec(note)?.[1];
  const key = name ? BOOST_NOTES[name] : undefined;
  return key ? t(key) : note;
}

export function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

// The help window for a failed start, shown over every page (App mounts
// GameProblemDialog, which listens here). Only kinds with a button open it.
type LaunchHelpListener = (kind: LaunchProblemKind) => void;
const helpListeners = new Set<LaunchHelpListener>();

export function offerLaunchHelp(message: string): void {
  const kind = launchProblemKind(message);
  if (kind !== 'alreadyOpen' && kind !== 'missingFile') {
    return;
  }
  helpListeners.forEach((listener) => listener(kind));
}

export function onLaunchHelp(listener: LaunchHelpListener): () => void {
  helpListeners.add(listener);
  return () => {
    helpListeners.delete(listener);
  };
}
