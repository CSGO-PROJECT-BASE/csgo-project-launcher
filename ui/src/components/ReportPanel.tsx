import { useState } from 'react';

import { Panel } from './Panel';
import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import '../pages/Profile.css';

/**
 * The report form, ported from the classic modal.
 *
 * A panel rather than an overlay: the GDI version was a modal because the
 * renderer had no other way to own the input focus. Here it can sit in the
 * page, which means the profile it is about stays visible while it is filled
 * in -- and there is no way to end up looking at a report form with no idea
 * whose profile is behind it.
 *
 * Also opened from a match scoreboard, where it carries the match id so the
 * moderators can go straight to that match (and its recording).
 *
 * The page sends preset INDICES and the explanation. It does not compose the
 * report body: the launcher does that, in the format the admin panel reads.
 */
// In the order the launcher numbers them: the page sends the index. New
// reasons go on the end, to match kReasonLabels in profile_commands.cpp.
const REPORT_REASONS: MessageKey[] = [
  'report.reason.smurfing',
  'report.reason.cheating',
  'report.reason.text',
  'report.reason.voice',
  'report.reason.trolling',
];

export function ReportPanel({
  name,
  steamId,
  matchId,
  onClose,
  onDone,
}: {
  name: string;
  steamId: string;
  /** The match the report is about, when it is filed from a scoreboard. */
  matchId?: string;
  onClose: () => void;
  onDone: (message: string) => void;
}) {
  const t = useT();
  const [selected, setSelected] = useState<ReadonlySet<number>>(new Set());
  const [rounds, setRounds] = useState('');
  const [explanation, setExplanation] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const toggle = (index: number) =>
    setSelected((previous) => {
      const next = new Set(previous);
      if (next.has(index)) next.delete(index);
      else next.add(index);
      return next;
    });

  const submit = () => {
    setBusy(true);
    setError(null);
    bridge
      .invoke('profile/report', {
        steamId,
        reasons: [...selected].sort((a, b) => a - b),
        rounds: rounds.trim(),
        explanation: explanation.trim(),
        ...(matchId ? { matchId } : {}),
      })
      .then((result) => onDone(result.message))
      .catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setBusy(false));
  };

  return (
    <Panel
      title={t('report.title').replace('{name}', name)}
      subtitle={t('report.subtitle')}
      actions={<Button onClick={onClose}>{t('report.cancel')}</Button>}
    >
      <div className="report-reasons">
        {REPORT_REASONS.map((label, index) => (
          <button
            key={label}
            type="button"
            className={`toggle${selected.has(index) ? ' toggle--on' : ''}`}
            aria-pressed={selected.has(index)}
            onClick={() => toggle(index)}
          >
            {t(label)}
          </button>
        ))}
      </div>
      <input
        className="field report-field"
        type="text"
        value={rounds}
        placeholder={t('report.rounds')}
        autoComplete="off"
        onChange={(event) => setRounds(event.target.value)}
      />
      <textarea
        className="field report-field report-field--area"
        value={explanation}
        placeholder={t('report.explain')}
        rows={3}
        onChange={(event) => setExplanation(event.target.value)}
      />
      <div className="profile-actions">
        <Button
          variant="danger"
          disabled={busy || selected.size === 0 || explanation.trim() === ''}
          onClick={submit}
        >
          {busy ? t('report.submitting') : t('report.submit')}
        </Button>
      </div>
      {error && <p className="notice notice--warning">{error}</p>}
    </Panel>
  );
}
