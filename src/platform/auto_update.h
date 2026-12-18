// Automatic update on Windows.
//
// Installed builds carry a version.txt next to the exes (the commit they were
// built from). On start, the app asks GitHub for the latest release version.
// If it differs, the app downloads the new installer, starts it with
// --wait-pid and --launch, and exits. The installer waits for this process to
// end, replaces the installed exes, then starts the app again.
//
// Development builds have no version.txt next to the exe, so they skip the
// check. APEX_NO_UPDATE=1 disables it too; APEX_UPDATE_BASE overrides the
// download URL for local tests.

#pragma once

namespace apex::update {

// True when an update was started and this process must exit at once.
[[nodiscard]] bool checkAndRelaunch() noexcept;

} // namespace apex::update
