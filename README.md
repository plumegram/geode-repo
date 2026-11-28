# LAN Live Builder (Geode 6 prototype)

This project targets Geometry Dash 2.2091 / Geode 6 on Windows. The intended session is one Builder (in the editor) and one Player (in Play), on the same Wi-Fi/LAN. Builder listens on the configured TCP port; Player connects to Builder LAN IP. Windows Firewall must allow the game on the private network.

The mod sends a full level snapshot over length-prefixed TCP every 10 seconds. The receiver replaces level objects in the active PlayLayer through Geode's setup routines; it does not recreate the scene or reset the player's current attempt.

## Build and install

Push this folder to a GitHub repository. The workflow in `.github/workflows/build.yml` builds a Windows `.geode` package on every push, pull request, or manual run. Download `lan-live-builder-windows` from the completed workflow run's Artifacts section and install the `.geode` file with Geode.

In the mod settings, choose `builder` on the editor computer. Choose `player` on the other computer and enter the builder's local IPv4 address. Both computers must be on the same LAN, and Windows Firewall must allow Geometry Dash on a private network.

