import { createContext, useContext } from 'react';

/**
 * How a team is opened from anywhere: a leaderboard row, a profile's team
 * line, a bracket slot. Same shape as ProfileNav, for the same reason: the
 * Team page is mounted by the shell's switch, so the argument for it cannot
 * live inside it. An empty id means "my own team" (the sidebar row).
 */
export interface TeamNav {
  openTeam: (teamId: string) => void;
}

const noop: TeamNav = {
  openTeam: () => {},
};

export const TeamNavContext = createContext<TeamNav>(noop);

export function useTeamNav(): TeamNav {
  return useContext(TeamNavContext);
}
