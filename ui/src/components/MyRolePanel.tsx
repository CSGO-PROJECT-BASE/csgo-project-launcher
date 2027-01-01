import { useEffect, useState } from 'react';

import type { CoachRoleChoice } from '../analysis';
import { bridge } from '../bridge/bridge';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { Panel } from './Panel';

/**
 * 22 Dec 2026, "My role" for the personal coach: the role the player plays on
 * each side, or "let the coach work it out", and whether they lead the team.
 * Next to each pick it always shows what the coach thinks they play from
 * their last 15 maps. Used by the coach and this page only: team balancing
 * and the lobby never read it, and nothing here touches rating or ranks.
 */
const T_ROLES = ['entry', 'second', 'lurker', 'support', 'awper'];
const CT_ROLES = ['anchor', 'rotator', 'aggressor', 'awper'];

/**
 * 22 Dec 2026: loads the signed-in player's own role from the host's coach
 * route, which shows it to Supporters and above only. A player whose
 * membership has ended keeps their saved pick; the box just does not show.
 */
export function MyRoleBox({ mode }: { mode: string }) {
  const t = useT();
  const [state, setState] = useState<{ access: string; choice?: CoachRoleChoice }>({ access: 'loading' });
  const [attempt, setAttempt] = useState(0);
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('profile/coach', { role: true, mode })
      .then((result) => {
        if (!cancelled) setState({ access: result.access, choice: result.coachRole as CoachRoleChoice | undefined });
      })
      .catch(() => {
        if (!cancelled) setState({ access: 'unknown' });
      });
    return () => {
      cancelled = true;
    };
  }, [mode, attempt]);
  if (state.access === 'open') return <MyRolePanel choice={state.choice} />;
  if (state.access === 'unknown') {
    return (
      <Panel title={t('st.myrole.title')}>
        <p className="row__meta row__meta--wrap">{t('coach.unknown')}</p>
        <button type="button" className="btn btn--secondary" onClick={() => setAttempt((n) => n + 1)}>
          {t('common.retry')}
        </button>
      </Panel>
    );
  }
  return null;  // loading, or no membership
}

// Your role: what the coach thinks and what you pick.
export function MyRolePanel({ choice }: { choice: CoachRoleChoice | undefined }) {
  const t = useT();
  const [tRole, setTRole] = useState(choice?.t ?? '');
  const [ctRole, setCtRole] = useState(choice?.ct ?? '');
  const [igl, setIgl] = useState(choice?.igl === true);
  const [note, setNote] = useState('');
  const [busy, setBusy] = useState(false);
  // What the host has. A pick that failed to save goes back to it, so the
  // page never shows a role as picked that was not saved (review, 23 Dec 2026).
  const [saved, setSaved] = useState({ t: choice?.t ?? '', ct: choice?.ct ?? '', igl: choice?.igl === true });

  useEffect(() => {
    setTRole(choice?.t ?? '');
    setCtRole(choice?.ct ?? '');
    setIgl(choice?.igl === true);
    setSaved({ t: choice?.t ?? '', ct: choice?.ct ?? '', igl: choice?.igl === true });
  }, [choice?.t, choice?.ct, choice?.igl]);

  const save = (next: { t: string; ct: string; igl: boolean }) => {
    setBusy(true);
    setNote('');
    bridge
      .invoke('profile/coach-role-set', next)
      .then(() => {
        setSaved(next);
        setNote(t('st.myrole.saved'));
      })
      .catch(() => {
        setTRole(saved.t);
        setCtRole(saved.ct);
        setIgl(saved.igl);
        setNote(t('st.myrole.failed'));
      })
      .finally(() => setBusy(false));
  };

  const roleName = (role: string) => t(`st.role.${role}` as MessageKey);
  const suggestion = (seen: { role: string } | undefined) =>
    seen && seen.role ? t('st.myrole.suggest').replace('{role}', roleName(seen.role)) : '';

  const side = (
    label: MessageKey,
    value: string,
    roles: string[],
    seen: { role: string } | undefined,
    onPick: (role: string) => void,
  ) => (
    <label className="myrole__side">
      <span className="myrole__label">{t(label)}</span>
      <select className="myrole__select" value={value} disabled={busy} onChange={(event) => onPick(event.target.value)}>
        <option value="">{t('st.myrole.auto')}</option>
        {roles.map((role) => (
          <option key={role} value={role}>
            {roleName(role)}
          </option>
        ))}
      </select>
      {suggestion(seen) && <span className="row__meta">{suggestion(seen)}</span>}
    </label>
  );

  return (
    <Panel title={t('st.myrole.title')} subtitle={t('st.myrole.text')}>
      <div className="myrole">
        {side('st.myrole.t', tRole, T_ROLES, choice?.seenT, (role) => {
          setTRole(role);
          save({ t: role, ct: ctRole, igl });
        })}
        {side('st.myrole.ct', ctRole, CT_ROLES, choice?.seenCT, (role) => {
          setCtRole(role);
          save({ t: tRole, ct: role, igl });
        })}
        <label className="myrole__igl">
          <input
            type="checkbox"
            checked={igl}
            disabled={busy}
            onChange={(event) => {
              setIgl(event.target.checked);
              save({ t: tRole, ct: ctRole, igl: event.target.checked });
            }}
          />
          <span>{t('st.myrole.igl')}</span>
        </label>
        {note && <p className="row__meta">{note}</p>}
      </div>
    </Panel>
  );
}
