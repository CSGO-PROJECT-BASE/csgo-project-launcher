import { MESSAGES, type MessageKey } from './i18n/catalog';

// What the recording reader says about a recording it cannot use, in the
// player's own language (20 Dec 2026). The launcher only ever passes on the
// sentences in include/csgo_project/recording_reader_words.hpp; a fault of
// the reader itself stays in the launcher log. Each sentence is found by its
// English words. Any other message is shown exactly as it came.
const KEYS: MessageKey[] = ['rec.unreadable', 'rec.notInIt', 'rec.noHighlight', 'rec.noRounds'];

export function explainRecordingError(message: string, t: (key: MessageKey) => string): string {
  const key = KEYS.find((one) => MESSAGES[one].en === message);
  return key ? t(key) : message;
}
