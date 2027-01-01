import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './RoleChip.css';

/**
 * A player's usual role (AWPer, entry, lurker, anchor, support or
 * all-rounder), worked out by the host from their last 20 analysed maps with
 * the same rule as the Playstyle panel. Shown on the party card and beside
 * each seat on the lobby screen (2 Nov 2026). Nothing is drawn while the
 * role is not known (too few maps, or an older host).
 */
const ROLES = ['awper', 'entry', 'lurker', 'anchor', 'support', 'allround'] as const;

export function RoleChip({ role }: { role?: string }) {
  const t = useT();
  if (!role || !(ROLES as readonly string[]).includes(role)) {
    return null;
  }
  return (
    <span className={`role-chip role-chip--${role}`} title={t('ply.role.title')}>
      {t(`st.role.${role}` as MessageKey)}
    </span>
  );
}
