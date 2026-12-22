Catherine: Full Body - PC Port @VERSION@ (Linux x86_64 and Steam Deck)
========================================================================

A native Linux port of the PS4 release of Catherine: Full Body: the same program as the Windows release, built for
Linux. No game files are included: bring your own legally obtained, decrypted PS4 package, or an already extracted
game folder, of a supported build.

Supported builds
  CUSA14836 USA 1.00, CUSA15036 Europe 1.00 and 1.01 (recognized by their metadata and executable, not the file name).

Requirements
  A 64-bit Linux with glibc 2.31 or later (Ubuntu 20.04, SteamOS 3 and newer), a graphics card and driver with
  Vulkan 1.3 (Mesa RADV on the Steam Deck), a processor with AVX and LZCNT, X11 or Wayland, and about 13 GB of free
  space for the installed game. Updates and Bug Report use the system's curl program. No Wine or Proton is used.
  The port has not been played on a Linux desktop or tested on a Steam Deck yet.

Installing
  1. Put CatherineFullBodyPC-v@VERSION@-x86_64.AppImage in a folder you can write to and make it executable
     (chmod +x, or Properties > Permissions in your file manager).
  2. Start it. On the Play page choose "Install game...", then "From PKG file..." and select your .pkg, or
     "From extracted folder..." and select the game folder you already extracted (the one with eboot.bin,
     sce_module and sce_sys). The .pkg or the folder is only read.
  3. Press PLAY.
  Without FUSE (some containers and minimal systems) the AppImage unpacks itself to a temporary folder and runs from
  there; nothing else is needed.

Steam Deck
  In Desktop Mode, copy the AppImage to a folder in your home, make it executable and add it to Steam with "Add a
  Non-Steam Game". Leave Compatibility (Proton) off. If the launcher is set to start straight into the game, put
  --launcher in Launch Options to open it. The launcher fits the 1280x800 screen and reads the Deck's controls as a
  controller; Steam + X opens the keyboard for text fields. The port has not been checked on a Deck yet.

Brazilian Portuguese
  A translation made for this port: Gameplay > Text Language > Portuguese (Brasil). Voices are unchanged, and some
  text can still appear in English, more of it on the European builds.

Trophy Key
  The Trophies page imports it from a shadPS4 keys.json or config.toml. In Game Mode, or without zenity or kdialog, the
  launcher's own file chooser opens and works with a controller.

Your data
  Everything stays next to the AppImage: user/ (settings cfb.ini, saves, shader cache, My reports), logs/ (one log per
  run) and game/ (the installed game). When that folder is read-only they go to ~/.local/share/CatherineFullBodyPC
  ($XDG_DATA_HOME). Nothing is ever written inside the AppImage. Settings and saves are the same files as on Windows.

Updates
  When it opens, the launcher asks GitHub whether a newer release exists. Nothing is installed until you choose
  UPDATE NOW and then RESTART TO UPDATE: the new AppImage, checked against its SHA-256, replaces this file in place
  with the same permissions, the previous one is kept until the new one is started, and your data is kept. To update
  by hand instead, replace the AppImage file; user/ and game/ stay where they are.

Frame rate
  30 FPS ("Original") is the default and the only rate for online play. 60, 90, 120, 144, 165 and 240 FPS render every
  frame natively, without interpolation, on CUSA14836 USA 1.00 only; the European builds run at 30 FPS. 60 FPS has been
  played through on Windows; 90 to 240 FPS need more play testing.

Online play and Bug Report
  Online cooperative and competitive play (Ranked, Casual and Friend Match) and Bug Report use the port's online
  service, the same as the Windows release; no PlayStation Network account is needed. Online play is off until you turn
  it on in the launcher's Online page; both players need the same game build, 30 FPS and the same Enable DLC Content
  setting. Windows and Linux are designed to play together; that has not been tested yet. A bug report is sent only
  when you press Send report. Preview shows what goes out; a crash report sent with it is not filtered.

Known limitation
  A stack overflow ends the program without a crash report.

Licence
  GPL-2.0-or-later (LICENSE.txt). The licences of the bundled components are in usr/share/licenses inside the AppImage;
  SYSTEM-PACKAGES.txt lists each bundled library with its source. Source code:
  https://github.com/saulob/catherine-full-body-pc

Catherine: Full Body is a trademark of ATLUS / SEGA. This port is not affiliated with or endorsed by them.
