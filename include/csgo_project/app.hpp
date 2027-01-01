// The one call that starts the launcher window.

#pragma once

#include "csgo_project/coordinator_settings.hpp"

namespace cs {

/**
 * The launcher.
 *
 * There used to be a UiMode here, and a `--ui web` flag to opt into the React
 * front end while the GDI client stayed the default. Stage 10 of
 * docs/MIGRATION.md deleted the GDI client, so there is one front end and
 * nothing to choose between. `--ui` is still accepted on the command line and
 * ignored, because shortcuts and scripts in the wild pass it.
 */
class CsgoProjectApp {
public:
    explicit CsgoProjectApp(CoordinatorSettings settings);

    /**
     * Runs the launcher and returns the process exit code (0 = clean).
     *
     * It returned void until the headless host existed. A community host runs
     * unattended, and "did it come up?" is a question something else -- a
     * service wrapper, a scheduled task, a shell -- has to be able to ask
     * without a human reading a log. An exit code is how you answer it.
     */
    int run();

private:
    CoordinatorSettings settings_;
};

}  // namespace cs
