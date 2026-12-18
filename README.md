CloudBoy - Project Overview for Support Agents
A hand-off briefing: what this device is, how it is built, how it should behave right now, and where problems usually come from. Written for an AI agent (or person) who has never seen the project.
1. What it is, in one paragraph
CloudBoy is a one-of-a-kind, personal gadget built by Jef (a hobbyist, not a professional developer). It is a small battery-or-USB-powered box built around a XIAO ESP32-S3 Sense board. It does two jobs:
1.	Wireless Game Boy Printer. A Game Boy (with a Game Boy Camera cartridge) is plugged into it with a link cable. The ESP32 pretends to be a Game Boy Printer, receives the 160x144, 4-shade picture the Game Boy "prints", and saves it to an SD card.
2.	Digital camera. The XIAO Sense has a built-in camera; the device can take JPEG photos (and show a live preview).
Everything is viewed and controlled from a web page served by the ESP32 itself over its own WiFi hotspot (no internet needed). The page is a retro, Game Boy-styled gallery and control panel with a guest login and an admin login. The project is personal and is not redistributed.
2. Physical pieces
Part	Role	Notes
XIAO ESP32-S3 Sense (8 MB PSRAM)	The brain. Runs the printer emulation, camera, web server, WiFi hotspot.	Arduino-programmed over USB-C (native USB, no separate USB chip).
Sense expansion board	Carries the camera and the microSD slot.	Camera reported by the page as an OV-series sensor (page text says OV3660).
microSD card (FAT32)	Stores every picture, the web page itself, settings and music.	Wired on GPIO21 (CS), 7 (SCK), 8 (MISO), 9 (MOSI). If the SD card is missing the page cannot even load.
Game Boy + Game Boy Camera	Source of the printed pictures.	Connected through a link-cable lead to the XIAO.
Game Boy link lead	3 signal lines + ground.	GPIO1 = data from the Game Boy (SOUT), GPIO2 = clock (interrupt), GPIO4 = reply to the Game Boy (SIN). Level-shifting/wiring details are not recorded here - ask Jef if relevant.
Two push buttons	Physical shortcuts.	GPIO5 = take photo. GPIO6 was "video" but video was removed, so it does nothing now.
Power	USB-C (battery optional).	The battery-voltage monitor is switched off (see section 9).
Status LED	Disabled.	GPIO21 is shared with the SD card chip-select, so the LED is turned off in software.
The user's PC: Windows (spaces in folder paths, so always quote paths). Sketch folder is a normal Arduino IDE folder.
3. Toolchain and how it is flashed
•	Arduino IDE with ESP32 board package 3.3.x (recent). Library needed: WebSockets by Markus Sattler. Everything else is built in.
•	Board settings (Tools menu): Board = esp32 > XIAO_ESP32S3; PSRAM = OPI PSRAM; USB CDC On Boot = Enabled (this is what makes the Serial Monitor work); Serial Monitor baud = 57600.
•	Flashing normally works by just pressing Upload. If the board is crash-looping or Windows says "USB device not recognized" / the COM port vanishes mid-upload: unplug USB, hold the BOOT button, plug USB back in while holding, keep holding ~3 seconds, release. The board is then in download mode (the COM number often changes). Upload immediately. Optionally enable Tools > Erase All Flash Before Sketch Upload for that one upload.
•	After flashing, the web page is NOT part of the sketch. It is a single file, index.html, copied by hand to the SD card at /www/index.html. Changing the page = copy a new file to the card; changing behavior of the board = re-flash.
4. Firmware files (Arduino sketch folder)
File	What it does
CloudBoy.ino	Setup/loop, boot banner, crash counter and safe mode, wiring of callbacks between modules. Sets the loop task stack to 16 KB.
config.h	All pins, WiFi name, passwords, camera sizes, paths, limits. First place to look for any setting.
printer.h	Game Boy Printer protocol engine (interrupt-driven): receives bytes, 4096-byte ring buffer, verifies the 16-bit checksum, decodes the run-length compression, handles timeouts/resync, fires a "print started" callback.
storage.h	SD card init, saving/loading the 160x144 pictures as BMP files, file numbering.
camera.h	Camera init, photo capture (UXGA JPEG), a small QVGA thumbnail saved with each new photo, live-preview frames, retry if a capture fails.
battery.h	Battery voltage reading (currently disabled - safe against invalid pins).
temperature.h	Reads the chip's internal temperature for the page's TEMP indicator.
buttons.h	Debounced physical buttons (photo button active; video button unused).
auth.h	Two accounts: Guest (view + download) and Admin (everything). Session tokens, 60-minute timeout.
cb_webserver.h	The biggest file. HTTP server (port 80), WebSocket server (port 81), WiFi hotspot start-up, every endpoint, remembered-router logic, music library, shared-look file. (It is named cb_webserver.h on purpose: a file called webserver.h collides with the library's WebServer.h on Windows because file names are case-insensitive. If an old webserver.h is still in the sketch folder it must be deleted.)
5. Where things live on the SD card
/images/IMG###.bmp     Game Boy pictures (160x144, 4 gray shades, up to 999)
/photos/PHT###.jpg     digital photos (UXGA JPEG)
/thumbs/PHT###.jpg     small thumbnails of NEW photos only (older photos load full size)
/edits/EDT###.png|jpg  "Save as copy" results made in the web page
/music/*.mp3           background music library (max 12 MB per file)
/videos/               leftover from the removed video feature
/www/index.html        the web page itself
/www/bg.jpg            optional background picture
/www/userdata.json     tags, custom picture palettes, custom names, custom themes (admin writes it)
/www/pub.json          the shared look: theme, overlay darkness, background flag, active music track, loop flag
Settings stored in the ESP32's own flash (not SD): remembered WiFi routers and the router on/off choice (Preferences, namespace cloudboy). Passwords are never sent back to the browser.
6. How it works (data flow)
Game Boy print path: Game Boy sends printer-protocol packets over the link cable, the interrupt handler in printer.h collects them into a ring buffer, the main loop checks the checksum and decompresses, and rows are pushed to every connected browser over the WebSocket (print_start, then print_rows in batches of 8 rows, then print_done with the new picture number). When the print ends the picture is saved to /images as a BMP.
Camera path: the Photo button (or the Take Photo button in the page) captures a JPEG into /photos, then a small thumbnail into /thumbs. Live preview is an MJPEG stream (/stream) and is deliberately heavy: it makes the board run warm and blocks other requests while running.
Web server: one single-threaded Arduino WebServer. Long operations (a 10 MB music upload, streaming a big photo, reading free space on a big SD card) briefly block everything else. This is normal, not a hang.
Login: the page has a splash screen and a Guest/Admin login. Guest's password is built into the page (gallery, matching ACCOUNT_VIEWER_PASS). Admin's default is admin1234 (ACCOUNT_ADMIN_PASS in config.h). A token returned by /login is passed as ?token= on every later request (images, audio and downloads use the query string because plain <img>/<audio> tags cannot send headers).
WebSocket (port 81): pushes live events: auth_required/auth_ok/auth_failed, status, print_start, print_rows, print_done, photo_saved, camera events/errors.
Main HTTP endpoints (all need a token unless noted): /login /logout /whoami /status - /images /photos /edits /musiclist (lists of numbers or names) - /thumb/N, /img/N, /photo/N, /edit/N, /music?f=name (the files) - /photo (take photo, admin), /stream (admin) - /save (store a processed picture), /copy (store an edited PNG/JPEG copy), /delete/N, /delete/photo/N, /delete/edit/N, /deleteall (admin) - /userdata (tags etc.), /pub (shared look; GET is public so the login screen can match; POST is admin) - /bg (background picture, public), /upload-bg, /delete-bg - /music/upload, /music/delete?f= - /router (internet-access settings) - /sdinfo (SD usage) - /diag (health report, admin) - /reboot, /shutdown. /video/* routes still exist but answer "removed". /setwifi is a leftover stub that only restarts.
7. What the web page does right now
The page is one file (~195 KB) with an RPG-dialog-box look (double-line framed boxes), a pixel font (Press Start 2P), 11+ color themes plus user-made themes. Only the RPG skin remains.
Guest sees: Gallery only. GB Prints / Photos / Edits tabs, viewer, download, and - while a Game Boy print is transferring - a live print preview at the right edge of the gallery that fades away when the picture lands.
Admin also sees:
•	Darkroom tab: one preview square (shows the Game Boy print by default; shows the camera only while Live Preview is switched on; an incoming print always takes priority and switches the camera off), a Photo button, camera resolution/quality, last shot, recent prints.
•	Settings tab: Background image + overlay darkness; WiFi (hotspot info + internet access through a router: Saved-networks dropdown, SSID, PASSWD, Allow-access toggle, status); Accounts info; Interface (Theme dropdown, Add theme dialog, Music: drop zone, Track dropdown, Loop toggle); Device (board info, SD usage, camera status, Health button).
•	Delete, rename, tags, palettes, Save-as-copy, multi-select tools (Multiple Exposure, Trichrome, Stop Motion/GIF).
Viewer behavior worth knowing:
•	Game Boy pictures open in a large viewer with 57+ picture palettes, a separate frame palette, rotate, negative, no-frame, tags, rename (pencil icon), download, delete, close. Edits are temporary. Pressing Download while edited gives the edited picture (PNG); closing an edited picture (admin) asks Save as copy (goes to the Edits tab) or Discard. Gallery thumbnails of Game Boy pictures are always plain black-and-white/gray, never recolored by the page theme.
•	Digital photos have Rotate, B&W and Negative with the same save-as-copy / download-edited behavior (copies are JPEG).
Top bar: logo (links to focusedpriorities.com), TEMP and BATT indicators, a speaker icon (appears only when music exists; click for a volume slider, mute on the left, full on the right), role badge, OFF (power) and LOGOUT. The old CONNECTED/SD/CAM pills are hidden; NOT CONNECTED or NO SD flash red only when something is wrong. Footer: only the link focusedpriorities.com.
Music: any number of MP3s kept in /music. A new upload becomes the active track; the Track dropdown switches or deletes tracks; the choice is shared (stored in pub.json). The browser downloads the chosen file once after login and plays it locally; browsers block sound until the first tap/click.
Shared look: theme, overlay darkness and background picture are stored on the device (pub.json) and loaded before login, so every phone/PC shows the same appearance.
8. What "healthy" looks like
1.	Serial Monitor (57600) after a reset shows the CLOUDBOY banner, then [Boot] reset reason 1 (or similar power-on code), crashes in a row: 0, then camera/SD/WiFi lines such as [WiFi] Hotspot started, ending with a ready message. No Guru Meditation Error lines. Once a minute a [Health] line is printed.
2.	WiFi network CloudBoy appears (open, no password). The page is at http://192.168.4.1.
3.	Login works (Guest and Admin), gallery loads, a Game Boy print shows live in the Darkroom/Gallery and appears as a new picture.
4.	Settings > Device > Health shows: camera ready, bad packets 0, lost bytes 0, plenty of free heap/PSRAM.
Safe mode: the sketch counts consecutive crash resets (stored in RTC memory, cleared by a real power cycle). After 2 crashes in a row it starts without the camera; after 4 it also skips the SD card. The boot log says [SAFE MODE] ... when this happens. Unplug and replug USB to reset the counter once the cause is fixed.
9. History an agent must know (so old mistakes are not repeated)
•	The big crash-loop was the battery pin. PIN_BATT_ADC was GPIO43, which has no ADC on the ESP32-S3 (ADC pins are GPIO1-20). The ESP32 core's analogReadMilliVolts() then uses uninitialised memory and panics (LoadProhibited, register values like 0xa5a5a5a5 - the stack-fill pattern). Because it depended on stack contents it looked random: random reboots, boot loops, USB dropping every second (Windows "device not recognized"), uploads failing. Fixed: battery pin = -1 (off) and the code refuses any pin outside 1-20. If a battery monitor is wanted it must use an ADC pin such as GPIO3 (D2, free).
•	Captive DNS and mDNS are off (CB_CAPTIVE_DNS 0, CB_MDNS 0 in config.h). They were disabled while chasing that crash and the real cause turned out to be the battery pin, so they can be re-tried one at a time if wanted.
•	Video recording was removed because it never stopped reliably and made the board hot. UI is gone, /video/start answers "removed", physical video button does nothing.
•	Old bugs already fixed: 128x112 vs 160x144 stride, unprotected 650-byte receive buffer, checksum never verified, 13x export too large for memory (exports are now 1x/4x/8x), gallery assuming numbers 1..count (now uses the real file numbers), live stream blocking the loop.
•	Roles were simplified: only Guest and Admin exist now (the old Family role is unused). Guests can download; only Admin can use camera/printer/settings.
•	Font licence: the "Game Boy Startup" font may not be used as a web font or modified. Only a rendered logo bitmap on the splash screen comes from it; all UI text uses the OFL-licensed Press Start 2P. Do not embed that font in the page.
•	Internet access through a router (Settings > WiFi): the board runs hotspot + router connection at once (AP+STA). It remembers up to 8 routers that actually connected. Side effect: connecting can move the hotspot to the router's channel and briefly drop devices joined to the hotspot. A permanent public URL through Cloudflare was discussed but not built (it would need a separate always-on helper such as a Raspberry Pi running cloudflared; WebSockets can be carried by a tunnel with a second route for port 81, which the page does not yet use).
•	Earlier symptoms (resolved): a Game Boy "no connection" error and the camera refusing to take a photo until reboot were reported earlier. Jef confirms both are resolved and have no effect on the current build, so they are not open issues. If something similar ever returns, treat it as new and use the Health dialog and the once-a-minute [Health] serial line.
•	Verification status: features were tested in a desktop browser against a simulated device and host-compiled where possible; they were then used on the real hardware by Jef, who reports they work. Anything new should still be treated as untested on hardware until Jef confirms.
10. Troubleshooting map
Symptom	Most likely cause	What to do / ask for
Upload fails, COM port disappears, Windows pops "USB not recognized"	Board is crash-looping (resets every second)	BOOT-button download mode (section 3), then flash. Ask for the Serial Monitor text (first ~30 lines after reset).
Serial shows Guru Meditation Error / repeats the banner	A crash in setup or loop	Ask for the full panic text including Backtrace: and EXCVADDR. Check for an analog read on a non-ADC pin, stack overflow, bad SD/camera. Safe mode lines tell which stage.
[SAFE MODE] printed	2+ crashes in a row	Fix the cause, then power-cycle once to clear.
Hotspot "CloudBoy" not visible	Crash before WiFi start, or hotspot failed (serial says HOTSPOT FAILED)	Check serial; try without SD/camera; recheck config.h flags.
Page loads a blank/old page or "could not load"	/www/index.html missing/old on the SD card, or SD problem	Re-copy index.html; check SD (FAT32, seated), check Settings > Device SD line.
Top bar flashes NOT CONNECTED	HTTP link lost (WiFi range, board rebooted)	Check serial for resets; reconnect to the hotspot.
Top bar flashes NO SD	Card removed/unreadable	Reseat or reformat the card (FAT32).
Gallery thumbnails missing or numbers odd	Files missing or corrupt on SD	List /images on a PC; check file names IMG###.bmp.
Photo "works but takes long"	UXGA JPEG over hotspot is slow; old photos have no small thumbnail	Lower CAM_PHOTO_FRAMESIZE in config.h; new photos already get thumbnails.
Camera will not capture	Camera init failed or in safe mode	Health dialog, serial [Camera] lines; the code retries once by re-initialising.
Game Boy shows a printer error / nothing arrives	Link wiring, clock/data lines swapped, level or ground problem, or checksum errors	Health: bad packets/lost bytes counters; serial lines from printer.h.
No sound	Browser autoplay rule, volume 0, or no track	Tap the page once; check speaker icon (red slash = muted); Settings > Interface > Track.
Router connection never shows connected	Wrong password, 5 GHz-only network (ESP32 is 2.4 GHz only), or hotspot channel clash	Check the status line in the WiFi box and serial [Router] lines.
Settings changes (theme/overlay/background) differ per device	pub.json could not be written, or logged in as Guest (guests cannot save)	Log in as Admin, change once, check the SD card for /www/pub.json.
A page edit "did nothing"	Only the sketch was flashed, or the SD still has the old page	Remember the two separate deliverables: firmware (flash) and index.html (SD card).

