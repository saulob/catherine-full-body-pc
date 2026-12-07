Catherine: Full Body - PC Port @VERSION@ (Windows x64)
=======================================================

A native Windows port of the PS4 release of Catherine: Full Body. No game files are included: bring your own legally
obtained, decrypted PS4 package of a supported build.

Supported builds
  CUSA14836 USA 1.00, CUSA15036 Europe 1.00 and 1.01 (recognized by their metadata and executable, not the file name).

Requirements
  Windows 10 or 11, 64-bit; a GPU with a current Vulkan driver.

Installing
  1. Unzip this folder anywhere you can write to (not Program Files).
  2. Start catherine_full_body.exe. On the Play page choose "Install game..." and select your .pkg.
  3. Press PLAY.

Your data
  Everything stays next to the program: user\ (settings cfb.ini, saves, shader cache, My reports), logs\ (one log per
  run) and game\ (the installed game). Nothing is installed elsewhere.

Updates
  When it opens, the launcher asks GitHub whether a newer release exists. Nothing is installed until you choose
  UPDATE NOW and then RESTART TO UPDATE; your settings, saves, logs and installed game are kept. To update by hand
  instead, copy user\ and game\ into the new version's folder.

Frame rate
  30 FPS ("Original") is the game's own rate and the only one for online matches. 60 to 240 FPS are experimental and
  single player only.

Online play and Bug Report
  Both use the port's online service. Online play is off until you turn it on; a bug report is sent only when you press
  Send report. Preview shows what goes out; a crash report sent with it is not filtered.

Licence
  GPL-2.0-or-later (LICENSE.txt). The licences of the bundled components are in licenses\; MSYS2-PACKAGES.txt lists
  each library with its version and source package. Source code:
  https://github.com/saulob/catherine-full-body-pc

Catherine: Full Body is a trademark of ATLUS / SEGA. This port is not affiliated with or endorsed by them.
