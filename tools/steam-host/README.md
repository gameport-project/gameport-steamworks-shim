# The official Steam client inside a game

Off by default, a choice of the player for one game in GamePort. The hook hands this library Valve's own Android client and the
session of the account; [dll/gp_steam_host.cpp](../../dll/gp_steam_host.cpp) starts it in the process of the game, and the entry
points of [dll/dll.cpp](../../dll/dll.cpp) pass the game's calls on to it.

- One build only. It is called by the places its functions have, so the file is checked by its SHA-256 before it is loaded
  (`OfficialClientBuild` in the hook of GamePort).
- Its local ports are closed ([dll/gp_closed_door.h](../../dll/gp_closed_door.h)). The client listens on 127.0.0.1:57343 for
  any program of the device, which on Android means any app could use the account. The listening sockets get a filter that drops
  everything, and the client is not started where that filter cannot be set.
- `SteamAppId` is set after the sign-in: before it, the client refuses every pipe of a process that names its game.
- Before the game is handed over, a pipe is opened as the game would. Any refusal, and 15 seconds without an answer, leave the
  game to this library for the whole run.
- Known limit: this client has no transport for the old peer-to-peer functions (`ISteamNetworking::SendP2PPacket`). Games made
  with `ISteamNetworkingSockets` or `ISteamNetworkingMessages` are the ones that can gain from it.

## Changing the build

1. Take the new address, size and SHA-256 from Valve's client manifest.
2. Build `probe.cpp` for arm64 with the NDK, run it on a device beside the new library, with `HOME` set to an empty folder and
   no account: it lists the functions of the engine, user and friends interfaces.
3. `python3 names.py <libsteamclient.so> <output of the probe>` names them from the text their own code uses.
4. Check the constants at the top of `gp_steam_host.cpp`, then the ports, then a real sign-in.
