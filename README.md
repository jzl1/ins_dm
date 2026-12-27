# ins_dm — Team Deathmatch & Free-for-All for Insurgency: MIC

Standalone C++ Valve Server Plugin (VSP) for *Insurgency: Modern Infantry Combat* (Source 2006 / HL2SDK Episode 1).
Zero MetaMod or SourceMod dependency.

## Features
- **Team Deathmatch (`mode 1`) & Free-for-All (`mode 2`):** Live-switchable via `ins_dm set mode 0|1|2` using the single-ConCommand `CfgVar` pattern (avoids Source 2006 ConVar autocomplete crashes).
- **Hybrid Smart Spawns:** Loads per-map custom spawn configs (`cfg/ins_dm/<map>.cfg`), falls back to map-wide sampling of existing v4..v9 `.nav` meshes (`addons/insbots_nav/<map>.nav` or `maps/<map>.nav`), then `ins_spawnpoint` entities — scored by hull clearance, enemy LOS, and engagement distance.
- **Individual Respawns & Spawn Protection:** Per-player respawn delay (default `2.5s`) with spawn protection (default `1.5s`, semi-transparent via `spawn_protection_alpha`, broken immediately on firing via `CINSPlayer::NoteWeaponFired`).
- **Full DM Weapon Menu (`!guns`):** Native `ShowMenu` + `menuselect` loadout picker (all USMC & Iraqi rifles/SMGs/LMGs/shotguns/snipers/pistols; explosives toggleable, default off), active-magazine refill on kill, auto-slotting for joiners, and `ins_dm loadout <userid> <primary> [secondary]` for external scripting.
- **Match Lifecycle & Cleanup:** Optional warmup, configurable TDM/FFA score & time limits, compact `HudMsg` scoreboard, end-of-match top-3 summary, `sm_nextmap` / `mapcycle.txt` rotation, and built-in dropped-weapon / ragdoll cleanup.

## Quick Configuration (`cfg/ins_dm.cfg`)
```cfg
ins_dm set mode 1
ins_dm set scorelimit_tdm 75
ins_dm set scorelimit_ffa 30
ins_dm set timelimit 15
ins_dm set respawn_delay 2.5
ins_dm set spawn_protection 1.5
ins_dm set spawn_protection_alpha 128
ins_dm set allow_explosives 0
ins_dm set refill_on_kill 1
```

## Building
- **Windows (x86 MSVC):** run `compile_msvc.bat` -> produces `ins_dm.dll`
- **Linux (i386/i686 g++):** run `make -C linux` -> produces `ins_dm_i486.so`

## License

Released under the [GNU General Public License v3.0](LICENSE).

Copyright (c) 2026 jzl1

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, version 3 of the License.

This program is distributed in the hope that it will be useful, but WITHOUT
ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along with
this program. If not, see <https://www.gnu.org/licenses/>.

### What this means in practice

You are free to run, study, modify and redistribute ins_dm, including on your
own server and including as part of a paid server hosting service. If you
distribute a modified version, you must make its complete source code available
under the same license, and you may not add restrictions of your own on top.
