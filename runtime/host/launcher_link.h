#pragma once
// The game's launcher (Recomp Hub, shipped as launcher(.exe) next to the game): opened first when the
// game is started on its own, and the way back from the game ("Open Launcher").

namespace tz::host::launcher_link {

// Recomp Hub started this game and waits for it (RECOMP_HUB_RETURN), or lies next to it.
bool available();
// Asks the waiting Recomp Hub to open its window once the game has closed, or starts the one next
// to the game. True: the caller saves and quits.
bool open();
// A restarted game is no longer the one Recomp Hub waits for, and starts as the game again (not
// the launcher): call before starting it.
void forgetWaitingLauncher();
// TenchuZ started with no arguments by the player: starts the launcher next to it in place of the
// game and returns true (the caller exits). False when there is none, or when a launcher, a test, a
// restart (TENCHU_NO_LAUNCHER) or multiplayer started the game.
bool openInsteadOfGame();

}  // namespace tz::host::launcher_link
