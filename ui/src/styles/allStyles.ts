// ---------------------------------------------------------------------------
// Every screen's stylesheet, loaded up front, in one fixed order.
//
// The pages themselves are loaded on demand (see App.tsx), which keeps their
// script out of the first screen. Their STYLES are not split the same way, on
// purpose. Where two stylesheets set the same thing, the one read later wins,
// and splitting the pages would make that order depend on which page a player
// happened to open first -- so a page could look different from one day to
// the next. Importing every stylesheet here, in the order the launcher has
// always had them, keeps every screen looking exactly as it did. The styles
// are small; the page scripts were the heavy part.
//
// This list is the order the build produced before the pages were split. A
// new stylesheet does not have to be added here: it still loads with its page.
// Add it here (at the end) only if it has to be in place before that page's
// script arrives.
// ---------------------------------------------------------------------------

import '../components/AcceptMatchPopup.css';
import '../components/FirstRunGuide.css';
import '../components/Monogram.css';
import '../components/Avatar.css';
import '../components/Notifications.css';
import '../components/ProfileMenu.css';
import '../components/Select.css';
import '../components/Header.css';
import '../components/Sidebar.css';
import '../components/AppShell.css';
import '../components/Background.css';
import '../components/UpdateGate.css';
import '../components/NewsPanel.css';
import '../components/NextSteps.css';
import '../components/PartyInviteDialog.css';
import '../components/PartyCard.css';
import '../components/StaleLauncherBanner.css';
import '../components/PendingFriendCode.css';
import '../components/CopyButton.css';
import '../components/ItemCard.css';
import '../components/ItemFilterBar.css';
import '../pages/TradeCompose.css';
import '../pages/PlayerInventory.css';
import '../components/ReferralPanel.css';
import '../pages/Friends.css';
import '../pages/Home.css';
import '../components/ClearUnderPanel.css';
import '../components/StorageUnitPopover.css';
import '../pages/Inventory.css';
import '../pages/Missions.css';
import '../pages/Profile.css';
import '../components/TeamStatsTab.css';
import '../components/MatchDetail.css';
import '../components/MatchAnalysis.css';
import '../components/PlayAnalysis.css';
import '../components/MatchRow.css';
import '../components/LobbyPopulation.css';
import '../components/LookingForGroup.css';
import '../components/SeasonSelect.css';
import '../pages/Rankings.css';
import '../pages/Rewards.css';
import '../components/ConnectTimer.css';
import '../pages/Veto.css';
import '../pages/Play.css';
import '../components/ProfileStats.css';
import '../components/TeamLogo.css';
import '../components/ProfileTeamLine.css';
import '../components/DiscordPanel.css';
import '../components/LocalePanel.css';
import '../pages/Settings.css';
import '../pages/Shop.css';
import '../pages/TradeCenter.css';
import '../components/LftToggle.css';
import '../components/TeamDirectory.css';
import '../components/TeamInviteBox.css';
import '../components/TeamRoster.css';
import '../components/WeekGrid.css';
import '../components/TeamSeasonBanner.css';
import '../components/TeamMatchDetail.css';
import '../components/TeamMatchList.css';
import '../components/TeamFormPips.css';
import '../components/TeamRadar.css';
import '../pages/Team.css';
import '../pages/Players.css';
import '../pages/Leaderboard.css';
import '../components/MajorBracket.css';
import '../pages/SignIn.css';
// The redesign's motion layer (15 Nov 2026): last, so it sits over every page.
import './effects.css';
