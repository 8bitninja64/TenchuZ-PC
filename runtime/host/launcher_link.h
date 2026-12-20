#pragma once
// The way back from the game to Recomp Hub ("Open Launcher"), also when the launcher was skipped.

namespace tz::host::launcher_link {

// Recomp Hub started this game and waits for it (RECOMP_HUB_RETURN), or lies next to it.
bool available();
// Asks the waiting Recomp Hub to open its window once the game has closed, or starts the one next
// to the game. True: the caller saves and quits.
bool open();
// A restarted game is no longer the one Recomp Hub waits for: call before starting it.
void forgetWaitingLauncher();

}  // namespace tz::host::launcher_link
