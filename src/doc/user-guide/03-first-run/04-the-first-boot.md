# The first boot

The machine boots in three visible stages.

**The firmware splash.** The Next's own boot firmware starts, loads the keymap
and the ROMs off the SD card, and reports the firmware and core versions.

![The ZX Spectrum Next firmware splash screen](../img/boot-splash.png)

**The NextZXOS welcome.** NextZXOS starts and introduces itself. Press **Enter**
to page through the welcome screens, **Space** to skip straight to the system,
or **D** to stop it appearing on future boots.

![The NextZXOS welcome screen](../img/first-boot.png)

**The NextZXOS menu.** This is the working system: the Browser for loading
programs from the SD card, a command line, NextBASIC, and the built-in guide.
Move with the cursor keys and select with **Enter**.

![The NextZXOS main menu](../img/nextzxos-browser.png)

If you reached this screen, everything works. The whole sequence takes a few
seconds.

**Fast boot.** A plain Next start (no program to load) runs its first 15
seconds at full speed with the sound off, so the firmware splash and the NextZXOS start-up
pass quickly instead of taking about twelve seconds. Press any key to return to
normal speed at once; **Shift** is a good choice, as it does nothing else. The
key you press still reaches the program. To reach the firmware's own menu, press
**Space** while the splash shows, or set **Fast boot** to Off in
**Settings > Preferences** (`--fast-boot 0` for one run, `--fast-boot SECONDS`
for another length).

To see nothing of the start-up and have the first picture be the screen fast boot
ends on (the NextZXOS welcome, or the menu once you have turned the welcome off
with **D**), tick **Hide the screen during fast boot**
in Preferences (`--set startup.fast_boot_hide_screen=true` for one run). The
window stays black until fast boot ends; any key shows the screen at once. If
the first picture is still the start-up, raise **Fast boot**.

**Instant boot.** Tick **Instant boot into NextZXOS** in Preferences (`--instant-boot`
for one run; `--set startup.instant_boot=false` turns the saved setting off for one run) to skip
the firmware as well: JNEXT starts from a recording of the firmware boot, taken at the moment
the firmware hands over to NextZXOS. What the firmware does (its splash and its menu) does not
run; what NextZXOS does (its own start-up, your `autoexec.bas`, the menu) runs live as usual,
and the clock it reads is the live one. The first start, and the first after a file the
firmware reads changes (a new NextZXOS distribution, the `config.ini` of the machine) or the
card changes size, takes about two seconds longer to make the recording, which is kept in
`~/.jnext/warm-start/`. Editing your own files, `autoexec.bas` included, does not cost a new
recording. It applies to the launch of a plain Next with an SD card only: with a program to load
(`--load`) or in the browser it is not used (the log says so), and a hard reset or **F1**
boots the firmware as before, which is how to reach its menu. With **Fast boot** also on, fast
boot's window still ends at the same point of the boot. The CPU speed given at start does not
apply: NextZXOS has set its own by then.
