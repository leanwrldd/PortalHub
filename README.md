# Portal Hub

A Satisfactory 1.2 mod (SML 3.12) that changes two things about portals:

- **One Main Portal, many Satellites.** Any number of Satellite Portals can link to the same
  Main Portal. Walking into a satellite takes you to its main. Walking into the main takes you
  to its *active* satellite, which is the one you picked most recently in the main's menu.
- **No Singularity Cells.** Portals heat up and stay open without fuel. Cells put in the fuel
  slot are not used up.

Power works as in vanilla: the main and every linked satellite draw power while the link is
open, and the active satellite needs power for the main to open.

## Using it

- From a **satellite's** menu, pick a main, even one that already has a satellite.
- From the **main's** menu, pick one of its satellites to make it the exit. The others stay
  linked.
- Unlinking a satellite only removes that satellite. Unlinking from the main removes the
  active satellite and makes another one active, if there is one.

## How it works

Vanilla keeps one partner per portal (`mLinkedPortal`), and every link is mutual. The mod keeps
that mutual pair for the main and its active satellite, so heat-up, power and teleporting out
of the main all run on unchanged vanilla code. Extra satellites point at the main without the
main pointing back. Since a portal sends you to whatever it points at, they lead to the main. A
world subsystem opens and closes them along with the main and cleans up links when a portal is
dismantled. See the comment block at the top of `Source/PortalHub/Private/PortalHub.cpp`.

## Not tested yet

- Multiplayer and dedicated servers.
- Removing the mod from a save that uses extra satellites. They keep pointing at their main.
  Unlinking one in vanilla may also unlink the main's own satellite.

## Building

First time (builds the editor, creates the `FGGameFeatureData` asset, runs Alpakit Dev):

```powershell
.\Scripts\first-package.ps1 -RegenerateHeaders
```

After that: `.\Scripts\package.ps1` (Dev) or `.\Scripts\package.ps1 -Release`.
