import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from './bridge/bridge';

/**
 * Uploading clips to YouTube and TikTok (19 Nov 2026): what the launcher says
 * about each site (video_upload.hpp), and one hook the Socials page and the
 * Clips page share. While a sign-in is waiting in the player's browser, it
 * asks again every two seconds.
 */
export type UploadSite = 'youtube' | 'tiktok';

export interface UploadAccount {
  /** The host has our app keys for this site. */
  ready: boolean;
  connected: boolean;
  name: string;
  /** The sign-in: idle, waiting, done or failed. */
  state: 'idle' | 'waiting' | 'done' | 'failed';
  message: string;
}

export interface UploadAccounts {
  youtube: UploadAccount;
  tiktok: UploadAccount;
  /** Why the host could not be asked, when it could not. */
  note: string;
}

export interface UploadStatus {
  state: 'idle' | 'uploading' | 'processing' | 'done' | 'failed';
  provider: string;
  file: string;
  message: string;
  url: string;
  percent: number;
}

export const UPLOAD_SITE_LABEL: Record<UploadSite, string> = { youtube: 'YouTube', tiktok: 'TikTok' };

const errorText = (reason: unknown) => (reason instanceof Error ? reason.message : String(reason));

// Reads and changes the links to YouTube and TikTok.
export function useUploadAccounts(status: string) {
  const [accounts, setAccounts] = useState<UploadAccounts | null>(null);
  const [error, setError] = useState<string | null>(null);
  const timer = useRef(0);

  const read = useCallback(() => {
    window.clearTimeout(timer.current);
    bridge
      .invoke('uploads/accounts')
      .then((answer) => {
        setAccounts(answer);
        if (answer.youtube.state === 'waiting' || answer.tiktok.state === 'waiting') {
          timer.current = window.setTimeout(read, 2000);
        }
      })
      .catch((reason: unknown) => setError(errorText(reason)));
  }, []);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    read();
    return () => window.clearTimeout(timer.current);
  }, [status, read]);

  const connect = (site: UploadSite) => {
    setError(null);
    bridge
      .invoke('uploads/connect', { provider: site })
      .then(read)
      .catch((reason: unknown) => setError(errorText(reason)));
  };

  const disconnect = (site: UploadSite) => {
    setError(null);
    bridge
      .invoke('uploads/disconnect', { provider: site })
      .then(read)
      .catch((reason: unknown) => setError(errorText(reason)));
  };

  return { accounts, error, connect, disconnect, refresh: read };
}
