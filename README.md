# Portal Hub

A Satisfactory 1.2 mod (SML 3.12) that changes how portals work.

Get it from [ficsit.app](https://ficsit.app/mod/PortalHub) or through Satisfactory Mod Manager.


- **One Main Portal, many Satellites.** Any number of Satellite Portals can link to the same
  Main Portal. Walking into a satellite takes you to its main.
- **Destination picker.** Walking into a main with two or more open satellites opens a
  "Choose a destination" window listing them by name and distance. Click one, or press its
  number (1-9). Past five satellites the list scrolls (mouse wheel or arrow keys). Esc or Cancel keeps you where you are; step out and back in to choose again.
  With only one open satellite, the main sends you there directly, as in vanilla.
- **No Singularity Cells.** Portals heat up and stay open without fuel. Cells put in the fuel
  slot are not used up. The main portal's menu shows '"No Fuel" Setting Active' instead of a
  no-fuel warning.
- **Faster trips.** Mod settings > Portal Hub > "Portal travel time (%)", default 25 (four times
  faster than vanilla). In multiplayer the host's or server's setting applies.

Power works as in vanilla: the main and every linked satellite draw power while the link is
open, and the active satellite needs power for the main to open.

## Using it

- From a **satellite's** menu, pick a main, even one that already has a satellite.
- From the **main's** menu, pick one of its satellites to make it the default exit (shown as
  "default exit" in the picker). The others stay linked.
- Unlinking a satellite only removes that satellite. Unlinking from the main removes the
  active satellite and makes another one active, if there is one.

## How it works

Vanilla keeps one partner per portal (`mLinkedPortal`), and every link is mutual. The mod keeps
that mutual pair for the main and its active satellite, so heat-up, power and teleporting out
of the main all run on unchanged vanilla code. Extra satellites point at the main without the
main pointing back. Since a portal sends you to whatever it points at, they lead to the main. A
world subsystem opens and closes them along with the main and cleans up links when a portal is
dismantled. See the comment block at the top of `Source/PortalHub/Private/PortalHub.cpp`.

## Removing the mod

Extra satellites in a save keep pointing at their main after the mod is removed. Unlinking
one in vanilla may also unlink the main's own satellite, so unlink extra satellites before
removing the mod.

## Building

First time (builds the editor, creates the `FGGameFeatureData` asset, runs Alpakit Dev):

```powershell
.\Scripts\first-package.ps1 -RegenerateHeaders
```

After that: `.\Scripts\package.ps1` (Dev) or `.\Scripts\package.ps1 -Release`.
