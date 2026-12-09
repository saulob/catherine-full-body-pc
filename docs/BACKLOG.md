# After 0.1.0

Work deliberately left out of 0.1.0. Nothing here is implemented or promised by a date.

| item | notes |
| --- | --- |
| True ultrawide | wider than 16:9 without stretching: game camera and 2D layout |
| Unlimited frame rate | kept only to read older settings; it needs its own timing model |
| Multiplayer above 30 FPS | 0.1.0 is online at 30 FPS only, enforced by the game and the lobby |
| Linux validation | the code, tests and AppImage scripts exist (docs/LINUX.md); the Linux build, its suites and play on Linux are still to be run |
| Steam Deck validation | controls, the 1280x800 launcher, display, performance, suspend and resume on a real Deck |
| Linux stack overflow report | the fault handler has no alternate signal stack, so a stack overflow leaves no crash report |
| Game's save error trace | `s_eError : 0x1` after loads and saves: confirm its meaning in the game's code |
| RecompLauncher | manifest and `--prepare` entry point, as Dragon's Crown Pro PC and Alienation PC |
| Installer | a ZIP is the only distribution today |
| New cheats | |
| Discord presence | |
| Loading time with Brazilian Portuguese | observed at 60 FPS, 1440p: 18563 ms to build the 188 translation resources and 1471 ms to compose the menu art, at start-up; measure and investigate before changing anything |
| Translation revisions | Stray Sheep and the other proper names stay as they are |
| Deleting the former Workers | `cfb-online`, `cfb-reports`, `cfb-lobby`: server/online/README.md, "Deleting the former Workers" |
