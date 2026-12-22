Catherine: Full Body - PC Port @VERSION@ (Windows x64)
=======================================================

A native Windows port of the PS4 release of Catherine: Full Body. No game files are included: bring your own legally
obtained, decrypted PS4 package, or an already extracted game folder, of a supported build.

Supported builds
  CUSA14836 USA 1.00, CUSA15036 Europe 1.00 and 1.01 (recognized by their metadata and executable, not the file name).

Requirements
  Windows 10 (1903 or newer) or Windows 11, 64-bit; a graphics card and driver with Vulkan 1.3; a processor with AVX
  and LZCNT (Intel Haswell, AMD FX or newer); about 13 GB of free space for the installed game.

Installing
  1. Unzip this folder anywhere you can write to (not Program Files).
  2. Start catherine_full_body.exe. On the Play page choose "Install game...", then "From PKG file..." and select
     your .pkg, or "From extracted folder..." and select the game folder you already extracted (the one with
     eboot.bin, sce_module and sce_sys). The .pkg or the folder is only read.
  3. Press PLAY.
  The release is not digitally signed; Windows SmartScreen may ask you to confirm the first start (More info,
  Run anyway). If the launcher window does not open, start it with
  catherine_full_body.exe --launcher --launcher-renderer software

Brazilian Portuguese
  A translation made for this port: Gameplay > Text Language > Portuguese (Brasil). Voices are unchanged, and some
  text can still appear in English, more of it on the European builds.

Your data
  Everything stays next to the program: user\ (settings cfb.ini, saves, shader cache, My reports), logs\ (one log per
  run) and game\ (the installed game). Nothing is installed elsewhere.

Updates
  When it opens, the launcher asks GitHub whether a newer release exists. Nothing is installed until you choose
  UPDATE NOW and then RESTART TO UPDATE; your settings, saves, logs and installed game are kept. To update by hand
  instead, copy user\ and game\ into the new version's folder.

Frame rate
  30 FPS ("Original") is the default and the only rate for online play. 60, 90, 120, 144, 165 and 240 FPS render every
  frame natively, without interpolation, on CUSA14836 USA 1.00 only; the European builds run at 30 FPS. 60 FPS has been
  played through; 90 to 240 FPS need more play testing.

Online play and Bug Report
  Online cooperative and competitive play (Ranked, Casual and Friend Match) and Bug Report use the port's online
  service; no PlayStation Network account is needed. Online play is off until you turn it on in the launcher's Online
  page; both players need the same game build, 30 FPS and the same Enable DLC Content setting. A bug report is sent
  only when you press Send report. Preview shows what goes out; a crash report sent with it is not filtered.

Licence
  GPL-2.0-or-later (LICENSE.txt). The licences of the bundled components are in licenses\; MSYS2-PACKAGES.txt lists
  each library with its version and source package. Source code:
  https://github.com/saulob/catherine-full-body-pc

Catherine: Full Body is a trademark of ATLUS / SEGA. This port is not affiliated with or endorsed by them.
