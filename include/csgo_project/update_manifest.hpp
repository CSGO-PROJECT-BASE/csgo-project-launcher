#pragma once

// ---------------------------------------------------------------------------
// The pre-sign-in update gate.
//
// A launcher whose files do not match the ones the community is running is not
// a launcher with a cosmetic problem: it speaks a different bridge contract, it
// may hold a stale item catalog, and every failure it produces looks like a
// server fault to the player and to whoever reads the support thread. So the
// check happens BEFORE the sign-in screen is usable, and a mismatch is a stop
// rather than a warning.
//
// HOW THE CHECK WORKS -- and why it does no hashing.
//
// This mirrors the installer exactly, because it has to agree with it. The
// installer's model is:
//
//   * `manifest.json` at the patch bucket root is the release. It lists every
//     file with a sha256, a size and the content-addressed key it is stored
//     under.
//   * After a successful install or update, the installer writes THAT DOCUMENT
//     VERBATIM into the install root as `.cs_manifest.json`. It is not a
//     summary and not a re-scan: it is the release the installer just finished
//     putting on disk, saved as the client's record of what it has.
//   * Its own update check is `diff_manifests(remote, local)` -- a comparison
//     of the two DOCUMENTS by path and sha256. It never re-hashes the install.
//
// So this does the same thing. Reading 8,226 files and hashing 34GB to
// rediscover what the installer already wrote down would take minutes at every
// startup, and would answer a different question from the one the installer
// asks -- which is how the launcher and the installer would end up disagreeing
// about whether an install is current.
//
// The local manifest's PRESENCE is itself meaningful: the installer writes it
// only after a run completes, so a missing one means no install has ever
// finished here.
//
// WHAT IS NOT DONE HERE. This downloads nothing and repairs nothing. The
// installer owns updating; this owns saying, once and clearly, that the
// installer needs to be run. Keeping the two apart is what stops the launcher
// from needing to overwrite itself while it is running.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <string>
#include <vector>

namespace cs {

/** How the check ended. Three outcomes, and they are not interchangeable. */
enum class UpdateStatus {
    /** Local and remote manifests describe the same release. */
    UpToDate,
    /**
     * They do not. The player must run the installer; sign-in stays locked.
     */
    OutOfDate,
    /**
     * The check itself could not run -- offline, the manifest endpoint did not
     * answer, or this install has no `.cs_manifest.json` at all.
     *
     * Deliberately NOT folded into OutOfDate. "Your install is behind, update
     * it" and "we could not reach the server, try again" call for different
     * actions, and telling somebody with a flaky connection to reinstall is how
     * a working install gets destroyed.
     */
    CheckFailed,
};

struct UpdateCheckResult {
    UpdateStatus status = UpdateStatus::CheckFailed;
    /** The version on disk, from `.cs_manifest.json`. May be empty. */
    std::string localVersion;
    /** The version the community is on, from the remote manifest. May be empty. */
    std::string remoteVersion;
    /**
     * A sample of the paths that differ, in manifest order. Capped -- see
     * kMaxReportedMismatches -- because a release that touched four hundred
     * files produces four hundred paths and the player's next action is the
     * same either way.
     */
    std::vector<std::string> changed;
    /** Files whose hash differs or that the release adds. */
    int changedCount = 0;
    /** Files the release removes. */
    int removedCount = 0;
    /** Phrased for a player. Never a log line, never a URL, never a path. */
    std::string message;
};

/**
 * Where the release manifest lives.
 *
 * The installer's R2_PATCH_BASE_URL + "/manifest.json". Not the coordinator:
 * the coordinator is the matchmaking/community host and may be down, moved, or
 * self-hosted by a community running its own, whereas the manifest is a
 * property of the RELEASE and is served from one place for everybody.
 */
inline constexpr const char* kUpdateManifestUrl =
    "https://updatedownloads.example.com/manifest.json";

/** The installer's LOCAL_MANIFEST_FILENAME. Written into the install root. */
inline constexpr const char* kLocalManifestFilename = ".cs_manifest.json";

/**
 * Compares this install's `.cs_manifest.json` against the release manifest.
 *
 * BLOCKING: one HTTP round trip for a ~2MB document, plus parsing two of them.
 * Run it off the UI thread.
 *
 * The manifest format, both ends -- the installer's own, not one invented here:
 *
 *   {
 *     "schema_version": 1,
 *     "version": "0.0.1",
 *     "generated_at": "2026-08-17T18:55:39Z",
 *     "file_count": 8226,
 *     "files": [
 *       { "path": "assets/app.ico",
 *         "sha256": "a22e375c...",
 *         "size": 196124,
 *         "r2_key": "files/a2/2e/a22e375c....gz" }
 *     ]
 *   }
 *
 * `files` is an ARRAY of objects, not a map. `size` and `r2_key` are the
 * installer's business -- what it downloads and how big it will be -- and are
 * ignored here. `path` and `sha256` are the comparison.
 */
UpdateCheckResult check_for_updates(const std::filesystem::path& installDirectory,
                                    const std::string& manifestUrl = kUpdateManifestUrl);

}  // namespace cs
