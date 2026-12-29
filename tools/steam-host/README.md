# Valve's Steam client next to this library

Off by default, a choice of the player for one game in GamePort. This library answers the game as always, and hands Valve's own
Android client only what it cannot give itself: the lobbies of Steam and its network. The hook gives it the client and the session
of the account. The work is in [dll/gp_duo.cpp](../../dll/gp_duo.cpp).

- With the option off, Valve's library is neither looked for nor loaded, and `gp_duo::stand_in` gives back the object it was given.
- Valve's client answers `SteamMatchMaking`, `SteamNetworkingSockets` and `SteamNetworkingUtils`. For the other players of a lobby it
  also gives the names, pictures and rich presence. Everything of the player is answered here: identity, tickets, saves,
  achievements, scores, voice.
- Kept here too: the list of servers (its answers are objects of the game that Valve's client would call from another thread, which
  could not be tried without an account), `SteamNetworkingMessages` (could not be proven either) and the old `ISteamNetworking`,
  for which this client has no transport.
- Who answers is decided once, at the first call to one of the three interfaces, for the whole run. That call waits 4 seconds at
  most, and none waits more than 15 seconds after the hook announced the client. After that this library answers.
- What comes before that first call is not lost: the presence the game wrote is given to the client once it is chosen, and a request to
  join another player is given to the game as soon as the client has it.
- Steam's invite window (`ActivateGameOverlayInviteDialog`) opens on neither side: it belongs to the overlay, a program Android does not
  have.
- The client is refused when it is signed in with another account than the one the game was made for.
- The list of the account's games comes a few seconds after the sign-in, and is empty until then: the game is only said to be
  missing from a list that came. A list that never comes is a silence of Steam.
- The client is never told that the game runs: GamePort alone declares the game played, and asks for the tickets.
- One build only. It is called by the places its functions have, so the file is checked by its SHA-256 before it is loaded
  (`OfficialClientBuild` in the hook of GamePort).
- Both libraries are named `libsteamclient.so`, and a game asks for that name. This one must be loaded first and carry the name inside
  the file too (`-soname` in `android/build_shim.sh`), else Android gives the game Valve's. It is checked after each load.
- The local ports of the client are closed ([dll/gp_closed_door.h](../../dll/gp_closed_door.h)). It listens on 127.0.0.1:57343 for
  any program of the device, which on Android means any app could use the account. The listening sockets get a filter that drops
  everything, and the client is not started where that filter cannot be set.
- The client refuses a process that names its game (`SteamAppId`). It is given an environment of its own, by replacing its `getenv` and
  `setenv`: the one of the game is never touched.

## Trying it without an account

`tools/duo-trial/game.cpp` is a small game that speaks to Steam through a real `libsteam_api.so` and does what the hook does. A
library built with `GP_SHIM_FLAGS=-DGP_DUO_TRIAL` accepts to run signed in as nobody, which reaches the network of Steam but creates
no lobby. That flag is never set for the library given to GamePort.

## Changing the build

1. Take the new address, size and SHA-256 from Valve's client manifest.
2. Build `probe.cpp` for arm64 with the NDK, run it on a device beside the new library, with `HOME` set to an empty folder and
   no account: it lists the functions of the engine, user and friends interfaces.
3. `python3 names.py <libsteamclient.so> <output of the probe>` names them from the text their own code uses.
4. Check the constants at the top of `gp_duo.cpp`, then the ports, then a real sign-in.
