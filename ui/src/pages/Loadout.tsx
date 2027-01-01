import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from '../components/Button';
import { Icon } from '../components/Icon';
import { CharmMarkTile, ItemCard, cardArtKeys, rarityClass, splitItemName } from '../components/ItemCard';
import { ItemPreview3D } from '../components/ItemPreview3D';
import { LoadoutPreview3D } from '../components/LoadoutPreview3D';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import { useInventory } from '../bridge/useBridge';
import type { BridgeStatus, EquipTeam, InventoryEntry } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import { formatFloat } from '../wear';
import { useItemImages } from './inventoryImages';
import { LOADOUT_GROUPS, SLOT_GLOVES, SLOT_MELEE, slotForItem, stockWeapons } from './loadoutSlots';
import type { LoadoutTeam } from './loadoutSlots';
import './Loadout.css';

/**
 * The loadout (20 Oct 2026): what each side carries into a match, slot by
 * slot, the way the game's own Loadout screen lays it out -- a side switch,
 * then knife, gloves and the Zeus (21 Nov 2026), pistols, SMGs, rifles and
 * heavy. Equipping moved
 * here from the inventory's selection bar.
 *
 * A slot shows what is equipped in it, or the stock weapon(s) it falls back
 * to. Clicking a slot opens the skins that fit it; picking one equips it for
 * the side being shown (or for both, where the weapon exists on both). The
 * launcher does the equipping (inventory/equip) and refuses while the game
 * is running, because the game owns the loadout then -- its message is shown
 * as it is.
 *
 * Three loadouts (30 Nov 2026): a row of three above the board. The one that
 * is on is what the board shows and what the game uses; pressing another
 * switches to it (loadout/switch), which keeps what was on under the loadout
 * being left. One never used before starts as a copy of what is on. A
 * launcher or host without the feature answers loadout/sets with an error,
 * and the row is simply not drawn.
 *
 * Names (30 Nov 2026): the pencil on a tile turns its name into a text box.
 * Enter or clicking away saves it (loadout/rename), Escape leaves it as it
 * was, and an empty name goes back to "Loadout 1" and so on. Only the player
 * sees their names.
 */

interface LoadoutSets {
  active: number;
  sets: Array<{ id: number; used: boolean; items: number; name: string }>;
}

/** The longest name a loadout can have (the host cuts at the same length). */
const LOADOUT_NAME_MAX = 24;

interface LoadoutProps {
  status: BridgeStatus;
}

interface Picking {
  slot: number;
  team: LoadoutTeam;
}

// The Loadout page.
export function Loadout({ status }: LoadoutProps) {
  const { t, currency } = useI18n();
  const { inventory, error, loading, refresh } = useInventory(status, 'value', '', currency);
  const { images, request } = useItemImages();
  const [team, setTeam] = useState<LoadoutTeam>('CT');
  const [picking, setPicking] = useState<Picking | null>(null);
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // The combo preview (20 Oct 2026): a weapon in this side's gloves, in
  // first person -- see LoadoutPreview3D.
  const [combo, setCombo] = useState<{ weaponItemId: number; gloveItemId: number; team: LoadoutTeam; title: string; subtitle: string } | null>(null);
  // Gloves on their own (14 Nov 2026): the gloves slot had no 3D button at
  // all, because the in-hand preview shows a weapon in the gloves, not the
  // gloves. Gloves now open the same 3D viewer the inventory uses.
  const [gloveView, setGloveView] = useState<InventoryEntry | null>(null);
  // Three loadouts (30 Nov 2026). Null until read, and when the launcher
  // or the host does not have them.
  const [sets, setSets] = useState<LoadoutSets | null>(null);
  const [switchingTo, setSwitchingTo] = useState<number | null>(null);
  // Goes up on every switch, so the board is drawn in afresh.
  const [boardKey, setBoardKey] = useState(0);
  // Renaming: which loadout's name is a text box right now, and what has
  // been typed. The ref stops one rename being saved twice (Enter, then the
  // text box losing focus as it goes away).
  const [renaming, setRenaming] = useState<number | null>(null);
  const [draft, setDraft] = useState('');
  const renameSettled = useRef(true);

  const readSets = useCallback(async () => {
    try {
      setSets(await bridge.invoke('loadout/sets'));
    } catch {
      setSets(null);
    }
  }, []);
  useEffect(() => {
    if (status === 'ready') void readSets();
  }, [readSets, status]);

  // Every equippable skin, with its slot worked out once.
  const bySlot = useMemo(() => {
    const map = new Map<number, InventoryEntry[]>();
    for (const item of inventory?.items ?? []) {
      if (!item.canEquip.t && !item.canEquip.ct) continue;
      const slot = slotForItem(item);
      if (slot === null) continue;
      const list = map.get(slot) ?? [];
      list.push(item);
      map.set(slot, list);
    }
    return map;
  }, [inventory]);

  const equippedIn = useCallback(
    (slot: number, side: LoadoutTeam) => (bySlot.get(slot) ?? []).find((item) => item.equipped.includes(side)) ?? null,
    [bySlot],
  );
  const choicesFor = useCallback(
    (slot: number, side: LoadoutTeam) =>
      (bySlot.get(slot) ?? []).filter((item) => (side === 'T' ? item.canEquip.t : item.canEquip.ct)),
    [bySlot],
  );

  // Artwork for what is equipped on this side (and for the open picker).
  useEffect(() => {
    const keys: string[] = [];
    for (const group of LOADOUT_GROUPS) {
      for (const slot of group.slots) {
        const item = equippedIn(slot, team);
        if (item?.artKey) keys.push(item.artKey);
      }
    }
    if (picking) for (const item of choicesFor(picking.slot, picking.team)) keys.push(...cardArtKeys(item));
    const wanted = keys.filter(Boolean);
    if (wanted.length > 0) request(wanted);
  }, [team, picking, equippedIn, choicesFor, request]);

  const equip = useCallback(
    async (item: InventoryEntry, side: EquipTeam) => {
      setBusy(true);
      setNotice(null);
      try {
        const result = await bridge.invoke('inventory/equip', { itemId: item.id, team: side });
        setNotice(result.message || null);
        setPicking(null);
        refresh();
      } catch (reason) {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      } finally {
        setBusy(false);
      }
    },
    [refresh],
  );

  // Back to the stock weapon for ONE side. The launcher's unequip clears
  // every side at once, so an item that is also on the other side is put
  // back there straight after.
  const useDefault = useCallback(
    async (item: InventoryEntry, side: LoadoutTeam) => {
      setBusy(true);
      setNotice(null);
      const other: LoadoutTeam = side === 'T' ? 'CT' : 'T';
      try {
        let result = await bridge.invoke('inventory/equip', { itemId: item.id, team: 'none' });
        if (item.equipped.includes(other)) {
          result = await bridge.invoke('inventory/equip', { itemId: item.id, team: other });
        }
        setNotice(result.message || null);
        setPicking(null);
        refresh();
      } catch (reason) {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      } finally {
        setBusy(false);
      }
    },
    [refresh],
  );

  // What a loadout is called: the player's own name, or "Loadout 2".
  const setLabel = useCallback(
    (id: number) => sets?.sets.find((set) => set.id === id)?.name || t('lo.set.label').replace('{n}', String(id)),
    [sets, t],
  );

  const startRename = (id: number, current: string) => {
    renameSettled.current = false;
    setDraft(current);
    setRenaming(id);
  };
  const cancelRename = () => {
    renameSettled.current = true;
    setRenaming(null);
  };
  const saveRename = async (id: number, previous: string) => {
    if (renameSettled.current) return;
    renameSettled.current = true;
    setRenaming(null);
    const wanted = draft.trim();
    if (wanted === previous) return;
    try {
      const result = await bridge.invoke('loadout/rename', { id, name: wanted });
      setSets((current) =>
        current && { ...current, sets: current.sets.map((set) => (set.id === result.id ? { ...set, name: result.name } : set)) },
      );
    } catch (reason) {
      setNotice(reason instanceof Error ? reason.message : String(reason));
    }
  };

  // Switch to another of the three loadouts. The launcher says no while the
  // game is running, the same as an equip, and its message is shown as it is.
  const switchTo = useCallback(
    async (to: number) => {
      setBusy(true);
      setSwitchingTo(to);
      setNotice(null);
      setPicking(null);
      try {
        const result = await bridge.invoke('loadout/switch', { to });
        // A function as the replacement, so a name with a dollar sign in it
        // is put in exactly as typed.
        const label = setLabel(result.active);
        const lines = [(result.fresh ? t('lo.set.fresh') : t('lo.set.switched')).replace('{name}', () => label)];
        if (result.missing > 0) lines.push(t('lo.set.missing').replace('{n}', String(result.missing)));
        setNotice(lines.join(' '));
        setBoardKey((key) => key + 1);
        refresh();
      } catch (reason) {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      } finally {
        await readSets();
        setBusy(false);
        setSwitchingTo(null);
      }
    },
    [readSets, refresh, setLabel, t],
  );

  // How many items the loadout that is on holds: counted here, from what is
  // equipped, because that is the live answer.
  const itemsOn = useMemo(
    () => (inventory?.items ?? []).filter((item) => item.equipped.length > 0).length,
    [inventory],
  );

  const slotLabel = (slot: number, side: LoadoutTeam) => {
    if (slot === SLOT_MELEE) return t('lo.slot.knife');
    if (slot === SLOT_GLOVES) return t('lo.slot.gloves');
    return stockWeapons(slot, side).join(' / ');
  };

  const sideName = (side: LoadoutTeam) => (side === 'T' ? t('lo.team.t') : t('lo.team.ct'));

  // Gloves open the normal 3D viewer; everything else opens in hand.
  const inspectSlotItem = (item: InventoryEntry, slot: number, side: LoadoutTeam) => {
    if (slot === SLOT_GLOVES) setGloveView(item);
    else previewInHand(item, side);
  };

  // The weapon in this side's gloves, in first person.
  const previewInHand = (item: InventoryEntry, side: LoadoutTeam) => {
    const gloves = equippedIn(SLOT_GLOVES, side);
    setCombo({
      weaponItemId: item.id,
      gloveItemId: gloves?.id ?? 0,
      team: side,
      title: item.name,
      subtitle: `${gloves ? gloves.name : `${t('lo.slot.gloves')} · ${t('lo.default')}`} · ${sideName(side)}`,
    });
  };

  return (
    <div className="loadout">
      <Panel
        title={t('nav.loadout')}
        subtitle={t('lo.subtitle')}
        actions={
          <div className="loadout__sides" role="tablist" aria-label={t('nav.loadout')}>
            {(['CT', 'T'] as const).map((side) => (
              <button
                key={side}
                type="button"
                role="tab"
                aria-selected={team === side}
                className={`loadout__side loadout__side--${side.toLowerCase()}${team === side ? ' loadout__side--on' : ''}`}
                onClick={() => setTeam(side)}
              >
                {sideName(side)}
              </button>
            ))}
          </div>
        }
      >
        {sets && (
          <div className="loadout__sets" role="radiogroup" aria-label={t('lo.set.aria')}>
            {sets.sets.map((set) => {
              const on = set.id === sets.active;
              const meta = on
                ? t('lo.set.items').replace('{n}', String(itemsOn))
                : set.used
                  ? t('lo.set.items').replace('{n}', String(set.items))
                  : t('lo.set.unused');
              const stockLabel = t('lo.set.label').replace('{n}', String(set.id));
              const label = set.name || stockLabel;
              const editing = renaming === set.id;
              const waiting = busy && !on && switchingTo !== set.id;
              return (
                <div
                  key={set.id}
                  className={`loadout-set${on ? ' loadout-set--on' : ''}${switchingTo === set.id ? ' loadout-set--switching' : ''}${waiting ? ' loadout-set--waiting' : ''}`}
                >
                  {editing ? (
                    <div className="loadout-set__main loadout-set__main--editing">
                      <span className="loadout-set__number" aria-hidden="true">{set.id}</span>
                      <span className="loadout-set__text">
                        <input
                          className="loadout-set__input"
                          type="text"
                          value={draft}
                          maxLength={LOADOUT_NAME_MAX}
                          placeholder={stockLabel}
                          aria-label={t('lo.set.nameField')}
                          autoFocus
                          spellCheck={false}
                          onFocus={(event) => event.currentTarget.select()}
                          onChange={(event) => setDraft(event.target.value)}
                          onBlur={() => void saveRename(set.id, set.name)}
                          onKeyDown={(event) => {
                            if (event.key === 'Enter') {
                              event.preventDefault();
                              void saveRename(set.id, set.name);
                            } else if (event.key === 'Escape') {
                              event.stopPropagation();
                              cancelRename();
                            }
                          }}
                        />
                        <span className="loadout-set__meta">{meta}</span>
                      </span>
                    </div>
                  ) : (
                    <button
                      type="button"
                      role="radio"
                      aria-checked={on}
                      className="loadout-set__main"
                      title={!on && !set.used ? t('lo.set.unusedHint') : undefined}
                      disabled={busy || on}
                      onClick={() => void switchTo(set.id)}
                    >
                      <span className="loadout-set__number" aria-hidden="true">{set.id}</span>
                      <span className="loadout-set__text">
                        <span className="loadout-set__name" title={label}>{label}</span>
                        <span className="loadout-set__meta">{meta}</span>
                      </span>
                    </button>
                  )}
                  {/* Beside the tile's button rather than inside it: a
                      button cannot hold another button. */}
                  {!editing && (
                    <button
                      type="button"
                      className="loadout-set__rename"
                      title={t('lo.set.rename')}
                      aria-label={`${t('lo.set.rename')}: ${label}`}
                      disabled={busy}
                      onClick={() => startRename(set.id, set.name)}
                    >
                      <Icon name="pencil" size={14} />
                    </button>
                  )}
                  {on && <span className="loadout-set__tag">{t('lo.set.on')}</span>}
                </div>
              );
            })}
          </div>
        )}
        {notice && <p className="notice loadout__notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
        {loading && !inventory && <p className="row__meta">{t('common.loading')}</p>}

        {/* The key goes up on a switch, so the board is drawn in afresh
            (the short rise in Loadout.css). */}
        <div key={boardKey} className={`loadout__board loadout__board--${team.toLowerCase()}`}>
          {LOADOUT_GROUPS.map((group) => (
            <section key={group.key} className="loadout__group">
              <h3 className="overline loadout__group-title">{t(group.key)}</h3>
              <ul className="loadout__slots">
                {group.slots.map((slot) => {
                  const item = equippedIn(slot, team);
                  const owned = choicesFor(slot, team).length;
                  const art = item?.artKey ? images.get(item.artKey) : undefined;
                  const name = item ? splitItemName(item.name, item.statTrak, item.souvenir) : null;
                  return (
                    <li key={slot} className="loadout__slot-cell">
                      <button
                        type="button"
                        className={`loadout-slot${item ? ` card--${rarityClass(item.rarity)}` : ' loadout-slot--stock'}`}
                        onClick={() => setPicking({ slot, team })}
                        disabled={busy}
                      >
                        <span className="loadout-slot__label" title={slotLabel(slot, team)}>
                          {slotLabel(slot, team)}
                        </span>
                        <span className="loadout-slot__well" aria-hidden="true">
                          {art && <img src={art} alt="" draggable={false} />}
                          {/* the charm or sticker slab on the equipped gun (11 Dec 2026) */}
                          {item && <CharmMarkTile dbItemId={item.dbItemId} className="loadout-slot__charm" />}
                          <span className="loadout-slot__bar" />
                        </span>
                        <span className="loadout-slot__name">
                          {item && name ? (
                            <>
                              <span className="loadout-slot__finish">
                                {item.statTrak && <span className="loadout-slot__quality">StatTrak™ </span>}
                                {name.finish || name.weapon}
                              </span>
                              {name.finish && <span className="loadout-slot__weapon">{name.weapon.replace(/^★\s*/, '')}</span>}
                            </>
                          ) : (
                            <span className="loadout-slot__finish loadout-slot__finish--stock">{t('lo.default')}</span>
                          )}
                        </span>
                        <span className="loadout-slot__owned">{t('lo.owned').replace('{n}', String(owned))}</span>
                      </button>
                      {/* On the picture, beside the tile rather than inside
                          it: a button cannot hold another button. */}
                      {item && (
                        <button
                          type="button"
                          className="loadout-slot__preview"
                          title={slot === SLOT_GLOVES ? t('itm.preview.open') : t('lo.previewHand')}
                          aria-label={`${slot === SLOT_GLOVES ? t('itm.preview.open') : t('lo.previewHand')}: ${item.name}`}
                          aria-haspopup="dialog"
                          onClick={() => inspectSlotItem(item, slot, team)}
                        >
                          <Icon name="inspect" size={16} />
                        </button>
                      )}
                    </li>
                  );
                })}
              </ul>
            </section>
          ))}
        </div>
      </Panel>

      {picking && (
        <LoadoutPicker
          title={`${slotLabel(picking.slot, picking.team)} · ${sideName(picking.team)}`}
          side={picking.team}
          choices={choicesFor(picking.slot, picking.team)}
          equipped={equippedIn(picking.slot, picking.team)}
          images={images}
          busy={busy}
          onEquip={equip}
          onDefault={useDefault}
          onClose={() => setPicking(null)}
          onPreview={(item) => inspectSlotItem(item, picking.slot, picking.team)}
          previewLabel={picking.slot === SLOT_GLOVES ? t('itm.preview.open') : t('lo.previewHand')}
        />
      )}

      {combo && (
        <LoadoutPreview3D
          weaponItemId={combo.weaponItemId}
          gloveItemId={combo.gloveItemId}
          team={combo.team}
          title={combo.title}
          subtitle={combo.subtitle}
          onClose={() => setCombo(null)}
        />
      )}

      {gloveView && (
        <ItemPreview3D
          source={{ itemId: gloveView.id }}
          title={gloveView.statTrak ? `StatTrak\u2122 ${gloveView.name}` : gloveView.name}
          subtitle={[
            gloveView.wear,
            gloveView.floatValue !== null ? formatFloat(gloveView.floatValue) : null,
            gloveView.pattern !== null ? `#${gloveView.pattern}` : null,
          ].filter(Boolean).join('  \u00b7  ')}
          dbItemId={gloveView.dbItemId}
          detail={{ floatValue: gloveView.floatValue, stickers: gloveView.stickers }}
          onClose={() => setGloveView(null)}
        />
      )}
    </div>
  );
}

function LoadoutPicker({
  title,
  side,
  choices,
  equipped,
  images,
  busy,
  onEquip,
  onDefault,
  onClose,
  onPreview,
  previewLabel,
}: {
  title: string;
  side: LoadoutTeam;
  choices: InventoryEntry[];
  equipped: InventoryEntry | null;
  images: Map<string, string>;
  busy: boolean;
  onEquip: (item: InventoryEntry, side: EquipTeam) => void;
  onDefault: (item: InventoryEntry, side: LoadoutTeam) => void;
  onClose: () => void;
  /** Opens the item in 3D: a weapon in this side's gloves, or gloves on their own. */
  onPreview?: (item: InventoryEntry) => void;
  previewLabel?: string;
}) {
  const { t } = useI18n();
  const [chosen, setChosen] = useState<InventoryEntry | null>(equipped);
  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  const bothSides = chosen !== null && chosen.canEquip.t && chosen.canEquip.ct;
  const alreadyHere = chosen !== null && chosen.equipped.includes(side);

  return (
    <div
      className="dialog-overlay"
      role="dialog"
      aria-modal="true"
      aria-labelledby="loadout-picker-title"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <div className="dialog dialog--lg loadout-picker">
        <header className="loadout-picker__head">
          <p className="overline">{t('nav.loadout')}</p>
          <h2 id="loadout-picker-title" className="loadout-picker__title">{title}</h2>
        </header>
        <div className="loadout-picker__body">
          {choices.length === 0 ? (
            <p className="row__meta">{t('lo.pick.empty')}</p>
          ) : (
            <ul className="loadout-picker__grid">
              {choices.map((item) => (
                <li key={item.id}>
                  <ItemCard
                    item={item}
                    images={images}
                    variant="compact"
                    selected={chosen?.id === item.id}
                    onToggle={() => setChosen(item)}
                    onInspect={onPreview ? () => onPreview(item) : undefined}
                    inspectLabel={previewLabel ?? t('lo.previewHand')}
                  />
                </li>
              ))}
            </ul>
          )}
        </div>
        <footer className="loadout-picker__actions">
          {equipped && (
            <Button disabled={busy} onClick={() => onDefault(equipped, side)}>
              {t('lo.useDefault')}
            </Button>
          )}
          <span className="loadout-picker__spacer" />
          <Button onClick={onClose}>{t('am.close')}</Button>
          {bothSides && (
            <Button disabled={busy || chosen === null} onClick={() => chosen && onEquip(chosen, 'both')}>
              {t('lo.equipBoth')}
            </Button>
          )}
          <Button
            variant="primary"
            disabled={busy || chosen === null || alreadyHere}
            onClick={() => chosen && onEquip(chosen, side)}
          >
            {alreadyHere ? t('lo.equipped') : t('lo.equip')}
          </Button>
        </footer>
      </div>
    </div>
  );
}
