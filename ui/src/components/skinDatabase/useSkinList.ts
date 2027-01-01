import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from '../../bridge/bridge';
import type { SkinDatabaseProblem, SkinDatabaseQuery, SkinDatabaseRow } from '../../bridge/types';

/** Skins per question to the host. */
export const PAGE_SIZE = 50;
/** The website answers no further than this many pages. */
const MOST_PAGES = 5000;
/** Pages kept at once; the furthest from the screen goes first. */
const KEEP_PAGES = 10;
/** Ordinary scrolling moves this many rows a step at most, and loads as it goes. */
const STEP_ROWS = 5;
/** Anything faster waits to settle, so a long drag asks once and not for every page passed. */
const SETTLE_MS = 140;
/** Rows past the end of the screen that are fetched early. */
const AHEAD = 20;

interface SkinListState {
  pages: ReadonlyMap<number, readonly SkinDatabaseRow[]>;
  /** null until the first answer. */
  total: number | null;
  pricesUnavailable: boolean;
  problem: SkinDatabaseProblem;
}

const EMPTY: SkinListState = { pages: new Map(), total: null, pricesUnavailable: false, problem: '' };

const pageOf = (index: number) => Math.floor(index / PAGE_SIZE) + 1;

/**
 * The whole skin database as a list that is never all in memory: the caller
 * says which rows are on screen, and only those pages are fetched and kept,
 * one question at a time. One search per mount: the page gives the component
 * using this a new key when the search changes.
 */
export function useSkinList(query: SkinDatabaseQuery): SkinListState & {
  skinAt: (index: number) => SkinDatabaseRow | undefined;
  show: (first: number, last: number) => void;
  retry: () => void;
} {
  const [state, setState] = useState<SkinListState>(EMPTY);
  const asked = useRef(query);
  const pages = useRef<Map<number, readonly SkinDatabaseRow[]>>(new Map());
  const onScreen = useRef({ first: 0, last: 0 });
  /** How many there are, as of the last answer; null before the first. */
  const total = useRef<number | null>(null);
  const busy = useRef(false);
  /** Set by a failure, until the player presses Try again. */
  const stopped = useRef(false);
  const alive = useRef(true);
  const timer = useRef(0);

  // Loads the next part of the list.
  const load = useCallback(() => {
    if (!alive.current || busy.current || stopped.current) return;
    const end = total.current === null ? 0 : Math.min(total.current - 1, onScreen.current.last + AHEAD);
    const lastPage = Math.min(MOST_PAGES, pageOf(end));
    let wanted = pageOf(onScreen.current.first);
    while (wanted <= lastPage && pages.current.has(wanted)) wanted += 1;
    if (wanted > lastPage) return;
    const stop = (problem: SkinDatabaseProblem) => {
      stopped.current = true;
      if (alive.current) setState((before) => ({ ...before, problem }));
    };
    busy.current = true;
    bridge
      .invoke('skindb/list', { ...asked.current, page: String(wanted), perPage: String(PAGE_SIZE) })
      .then((answer) => {
        if (!alive.current) return;
        if (answer.problem !== '') {
          stop(answer.problem);
          return;
        }
        pages.current.set(wanted, answer.skins);
        total.current = answer.total;
        const middle = pageOf((onScreen.current.first + onScreen.current.last) / 2);
        while (pages.current.size > KEEP_PAGES) {
          const furthest = [...pages.current.keys()].reduce((a, b) => (Math.abs(a - middle) >= Math.abs(b - middle) ? a : b));
          pages.current.delete(furthest);
        }
        setState({
          pages: new Map(pages.current),
          total: Math.min(answer.total, MOST_PAGES * PAGE_SIZE),
          pricesUnavailable: answer.pricesUnavailable,
          problem: '',
        });
      })
      .catch(() => stop('offline'))
      .finally(() => {
        busy.current = false;
        loadRef.current();
      });
  }, []);
  const loadRef = useRef(load);
  loadRef.current = load;

  useEffect(() => {
    alive.current = true;
    load();
    return () => {
      alive.current = false;
      window.clearTimeout(timer.current);
    };
  }, [load]);

  const show = useCallback((first: number, last: number) => {
    const moved = Math.abs(first - onScreen.current.first);
    onScreen.current = { first, last };
    window.clearTimeout(timer.current);
    if (moved <= STEP_ROWS) loadRef.current();
    else timer.current = window.setTimeout(() => loadRef.current(), SETTLE_MS);
  }, []);

  const skinAt = useCallback((index: number) => state.pages.get(pageOf(index))?.[index % PAGE_SIZE], [state.pages]);

  const retry = useCallback(() => {
    stopped.current = false;
    setState((before) => ({ ...before, problem: '' }));
    loadRef.current();
  }, []);

  return { ...state, skinAt, show, retry };
}
