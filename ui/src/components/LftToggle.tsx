// "Looking for a team".

import { useEffect, useState } from 'react';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import { useT } from '../i18n/i18n';
import './LftToggle.css';

interface LftToggleProps {
  enabled: boolean;
  note: string;
  /** On a team: the tick is off and cannot be turned on. */
  onTeam: boolean;
  onNotice: (text: string, tone: 'positive' | 'warning' | 'neutral') => void;
}

/**
 * The "Looking for a team" tickbox with its optional 120-character note
 * ("rifler, EU evenings"). Lives on the Team page (no-team state) and at the
 * top of the Players tab, which is where the list it feeds is.
 *
 * The note draft is seeded from the host once and then owned here until
 * Save: a team.update re-read must not replace what somebody is typing.
 */
export function LftToggle({ enabled, note, onTeam, onNotice }: LftToggleProps) {
  const t = useT();
  const [draft, setDraft] = useState(note);
  const [editing, setEditing] = useState(false);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    if (!editing) setDraft(note);
  }, [note, editing]);

  const save = (nextEnabled: boolean, nextNote: string) => {
    setBusy(true);
    bridge
      .invoke('team/lft-set', { enabled: nextEnabled, note: nextNote })
      .then((result) => {
        onNotice(result.message, 'positive');
        setEditing(false);
      })
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => setBusy(false));
  };

  return (
    <div className={`lft${enabled ? ' lft--on' : ''}`}>
      <label className="lft__tick">
        <input
          type="checkbox"
          checked={enabled && !onTeam}
          disabled={busy || onTeam}
          onChange={(event) => save(event.target.checked, draft)}
        />
        <span className="lft__label">{t('ply.lft.label')}</span>
      </label>
      <input
        className="field lft__note"
        value={draft}
        maxLength={120}
        placeholder={t('ply.lft.placeholder')}
        disabled={busy || onTeam}
        onFocus={() => setEditing(true)}
        onChange={(event) => setDraft(event.target.value)}
        onKeyDown={(event) => {
          if (event.key === 'Enter') save(enabled, draft);
        }}
      />
      {editing && draft !== note && (
        <Button variant="primary" disabled={busy} onClick={() => save(enabled, draft)}>
          {t('ply.lft.save')}
        </Button>
      )}
      <span className="row__meta lft__hint">
        {onTeam
          ? t('ply.lft.onTeam')
          : enabled
            ? t('ply.lft.on')
            : t('ply.lft.off')}
      </span>
    </div>
  );
}
