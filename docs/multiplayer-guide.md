# Multiplayer guide

**Experimental System Link / online multiplayer is included since v0.3.7.**
Reports of both problems and successful sessions are welcome. You can play on a
LAN, over a private VPN, or through Steam. There is no account service of our
own. Real internet sessions, Steam play between two PCs and SteamOS graphics
still need community verification.

## Install

1. Install the game normally from the
   [latest release](https://github.com/8bitninja64/TenchuZ-PC/releases/latest)
   and use the same version on every PC.
2. Run `TenchuZ.exe` (Windows) or `TenchuZ` (Linux) once and select your own disc
   image. Let preparation finish, create/load a character, then close the game.
   Do not copy a compiled game module from an older release.

Back up your saves before your first sessions. Do not share disc images, game
data, compiled modules or your saves in reports.

## Turn it on: Esc > Multiplayer

1. Press **Esc** (or Back+Start) and open the **Multiplayer** page.
2. Tick **Play with other PCs (System Link)** and choose the **Network**:
   - **LAN or VPN**: players in the same house, or connected through a private
     VPN such as [Tailscale](https://tailscale.com/), ZeroTier or Radmin VPN.
     **This PC's address** can stay on Automatic: it prefers a VPN address when
     there is one, otherwise the LAN.
   - **Steam**: Steam must be running and signed in. Steam friends who run the
     game appear by themselves. No VPN and no open ports are needed: Steam finds
     a direct path or relays the traffic. The game shows in Steam as Spacewar
     (a free Steam app every account can use), because Tenchu Z is not on Steam.
3. Set your **Online name**, then press **Restart now**. Multiplayer starts with
   the game from then on, until you turn it off.

While multiplayer is on, the game runs at 30 FPS for everyone. Your own frame
rate limit returns when you turn it off.

## Friend codes and players

Your **friend code** (for example `4K7M-Q2XD`) is shown on the Multiplayer page.
It belongs to you, not to your PC's address: it stays the same on the LAN, over a
VPN and over Steam, and when your address changes. It is stored in
`identity.key` in the game's data folder: keep a copy, because a new file means a
new friend code. Never share that file itself.

The page lists the players the game has found. One player is one row, even when
they can be reached at several addresses (LAN, VPN, Steam), shown under
**Reached at**.

- Players on your LAN appear by themselves.
- To add someone, type their **friend code** or their **IPv4 address** (a VPN
  address for internet play) and press **Add player**. Over Steam, a friend code
  finds players who are not your Steam friends, as long as they allow it
  (**Players who know my friend code can find me**).
- **Add friend** remembers a player and where they were last seen, so their game
  is searched for every time.
- **Invite** sends that player an invitation. They see a notice at the top of the
  screen and answer it on their Multiplayer page.

## Play

1. Load a character and select **System Link**. The host chooses **Create Game**;
   the others choose **Search for Game**. The games of every player on your
   Multiplayer page are searched, so nobody has to type the host's address.
2. The host selects a mission through the village leader. Each guest accepts
   that mission at the leader. Wait for everyone to be ready before leaving.

For LAN/VPN play, allow the game executable on the trusted network in your
firewall: UDP 11000/11001/11004/11010 and TCP 11003. Do not disable your firewall
or forward these ports to the public internet. Steam play needs none of this.
There is no built-in voice chat.

### The Multiplayer launchers

`Multiplayer.cmd` (Windows) and `sh Multiplayer.sh` (Linux/SteamOS Desktop Mode)
still work. They ask for this PC's address and the host's address. Their settings
apply only to that session. For SteamOS without the menu:
`sh tools/launch_system_link.sh YOUR_IPV4 HOST_IPV4` (omit HOST_IPV4 to host).
SteamOS Game Mode/controller integration has not yet been verified.

## What to report

- Two-, three- and four-player sessions, especially Windows/Linux combinations.
- Village movement, mission entry, combat/enemy synchronization and completion.
- Whether everyone sees matching results and returns to the village.
- Guest/host exits, connection interruptions and rejoining.
- Real internet sessions: whether the VPN connection is direct or relayed.
- SteamOS launch, graphics, controls and mission transitions.

Use the [multiplayer report form](https://github.com/8bitninja64/TenchuZ-PC/issues/new?template=multiplayer.yml).
Include the exact game version, OS/GPU for each player, player count, host/guest
roles, LAN or VPN, mission, FPS settings, steps to reproduce, and expected versus
actual behavior. A short video helps with synchronization problems. Successful
sessions are welcome too: tell us exactly which steps worked.

Attach logs from both host and affected guests after closing the game. They are
in the game's data folder: `%APPDATA%\TenchuZRecomp` on Windows,
`~/.local/share/TenchuZRecomp` on Linux, or `user` beside the executable for a
portable install. Look for `TenchuZ.log` and, on Windows, `multiplayer.log`; the
Windows launcher also prints the folder. Review logs for local paths and IP
addresses before posting. Save a copy before the next run overwrites them.
First-start failures also have `module_build/build.log` there.

## What has been verified

Four Windows processes on one PC completed an assisted mission and returned.
A headless Linux host and rendered Windows guest entered a mission and returned.
Two headless Linux peers progressed through a mission under simulated latency,
then returned with jitter and packet loss. A restarted guest rejoined after a
simulated outage. v0.3.6 was checked with a two-player join on one Windows PC.
These tests used copied profiles and authorized test cheats; they do not
establish normal combat accuracy, hardware SteamOS support or real internet
reliability. See [detailed evidence](multiplayer.md).
