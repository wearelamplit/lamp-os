# Changelog

Notable changes per firmware version. The version is the root `VERSION` file;
add an entry here in the **same change** that bumps it. Entries describe what's
new for someone upgrading, one short bullet per change, grouped Added / Fixed /
Changed; the commits hold the detail.

## Unreleased

### Added
- **`npm run lamp:flash:release` installs new boards too.** It reads the
  board's partition table first: a lamp is updated with its settings kept, a
  blank or factory board gets the full image, and anything else stops with
  nothing written unless `FULL=1`, which wipes the board. `lamp:flash:prebuilt`
  does the same.
- **`lamp:flash:release` takes `BAUD`**, default 460800, and finds
  PlatformIO's own `esptool` when no other is installed.

### Fixed
- **The Android app downloads firmware in release builds.** Release builds
  lacked the internet permission, so only debug builds could fetch firmware
  from GitHub.

### Changed
- **The Android app's ID is `ca.lamplit.lamp`**, the ID it will carry on
  Google Play, from `ca.lamplit.lamp_app`. The next `npm run app:install`
  adds it as a second Lamp app beside the old one, without the old one's
  saved lamps; uninstall the old one once you've moved over.
  `npm run app:bundle` builds the Play upload; see the app README.

## 1.3.10

### Added
- **The wisp runs on a Waveshare ESP32-S3-ETH**, with Ethernet on the board:
  `npm run wisp:build:s3eth` and `npm run wisp:flash:s3eth` (dev builds,
  honouring `PORT`). The XIAO ESP32-C6 wisp is unchanged.
- **Releases ship a signed S3-ETH wisp image**, `wisp-firmware-s3eth-signed.bin`,
  beside the C6's `wisp-firmware-signed.bin`, and CI compiles both wisp boards.
  `BOARD=s3eth npm run wisp:flash:release` flashes it; `BOARD` defaults to
  `c6`, and the script refuses an image built for another chip.
- **The S3-ETH wisp drives the LED ring on GPIO 1**, the C6 wisp's ring pin;
  the board's own WS2812 stays dark.
- **The wisp signs every message it sends** with the command key on release
  builds, both boards, the same tag lamps put on expression messages. A
  release wisp built without the key fails to build. The boot log says
  `[auth] command key: present` or `absent`. Lamps of every version read the
  signed messages as before. With 58 or more lamps fading at once, each
  lamp's fade timing reaches it a little less often (every lamp within about
  68 s at 100 lamps, from 50 s). Needs the wisp reflashed.

### Fixed
- **The wisp's own-address filter for control ops holds across two cores**
  (the S3's ESP-NOW receive runs on the other core from the loop), and its
  WiFi event hand-off orders the connect channel before the connect sequence.
  No change in behaviour on the single-core C6.
- **A lamp never serves a web UI that failed its check.** A mesh web-UI
  update that does not verify, or stops partway, now leaves the lamp with no
  web UI until a good copy arrives from a nearby lamp or over USB, also after
  a reboot. Before, the lamp served whatever was written. An image holding a
  file the check does not cover now fails the check.

### Changed
- **Lamps with the command key act only on a signed wisp.** A release lamp
  paints, dims, takes claims, palettes and status only from a wisp whose
  messages carry a valid tag, so a wisp built without the key can no longer
  drive it; the lamp still passes that wisp's messages on to other lamps and
  logs `[auth] wisp <mac> ignored (no valid tag)`, about once a minute per
  wisp. A signed wisp likewise ignores another wisp's unsigned claims. Dev
  lamps and dev wisps work together as before. Release lamps need a release
  wisp: reflash the wisp with `npm run wisp:flash:release` before updating
  the lamps.
- **Lamps ignore the retired colour override, colour restore and brightness
  restore messages**, as they ignore any message type they don't know, and
  don't pass them on. No firmware sends them: the wisp paints through its
  state broadcast, and a lamp's 60 s watchdog ends a brightness dim.
- **Signed lamp and wisp firmware carries a second signature** over the
  image's kind, channel, version, length and contents, in a 68-byte block
  ahead of the existing signature footer. Wisp images carry the
  lamp-firmware kind. Lamps of every version check, install and pass on
  these images as before.
- **The app adds up to 8 colours to a wisp's Manual palette**, down from 16.
  A wisp already holding more keeps them, and the app shows and saves them
  all; it only stops adding past 8. The wisp still holds 16.

## 1.3.9

### Fixed
- **A lamp offers an update only over a link strong enough to finish it:** its
  direct reading of the neighbour must hold -90 dBm or better for 45 s, and a
  neighbour heard only through other lamps is never offered. The receiving
  floor moves from -92 to -90. No wire change.
- **A lamp swapping an update with another lamp says so and reconnects by
  itself.** The app shows "<Name> is swapping new tricks with a friend 🎓"
  and waits up to 3 minutes before the usual retries (Android only).
- **Lamp Network shows the mesh signal** ("Wi-Fi -58 dBm"), falling back to
  Bluetooth or "no reading" instead of "-127 dBm".

### Added
- **The nearby list carries each lamp's direct Wi-Fi reading** (`mrssi`). The
  Bluetooth layout is unchanged.
- **The debug tap marks each hello `direct` or `relayed`.**

## 1.3.8

### Added
- **The app logs each stage of a lamp connect** as `ble_timing` lines in the
  Android log, with the failure reason on failed lines.
- **The app shows where to send OSC:** the wisp reports its Ethernet or WiFi
  address, shown under "Listening on" with port 9000. The palette source is now
  called OSC. Needs the wisp reflashed.
- **Swatches on the wisp:** a Gradient | Swatches switch under Manual and OSC
  hands each lamp two of the palette's own colours. Needs the wisp reflashed.
- **Mushrooms tint nearby lamps** in the strain's colour for about 20 s after a
  6 s sparkle. Older lamps keep the 2 s sparkle.
- **The wisp follows a Limbic Maestro** palette slot (1 to 10) under the OSC
  source, set from the console or the app. Needs the wisp reflashed.
- **The wisp follows any OSC sender on a typed address** (Custom, up to 15
  characters), set from the console or the app with saved presets. Needs the
  wisp reflashed.
- **The wisp echoes a numbered Gradient/Swatches pick** (`swatchesSeq`), so the
  app confirms its latest pick.

### Fixed
- **A Straylight palette with a NaN or infinite value is ignored.**
- **A lamp updated straight from the original firmware keeps its colours,
  gradient direction, knockout and Home Mode.**
- **A shade or base set to exactly the factory colour survives a reboot.**
- **A lamp that hangs a few minutes into every boot restarts less and less
  often.**
- **Lion heads and snafu pick up a visiting lamp's colours more reliably in a
  crowd.**
- **Web Config comes back after a lamp passes on an update.**
- **The app hears that a lamp left update mode** instead of waiting out 75 s.
- **Update data over Bluetooth must come over the connection that started
  the update.**
- **The wisp and Wi-Fi screens keep updating after a reconnect.**
- **The wisp palette editor shows the wisp's stored palette, empty included,
  and never saves over a palette the app hasn't read.** Needs the wisp
  reflashed.
- **A wisp palette save shows saved only once the wisp echoes it.** Needs the
  wisp reflashed.
- **Saving a wisp palette keeps white on every colour.**
- **A wisp setting that never reached the wisp reverts** after the app reads
  the settings back.
- **The wisp settings screen fills in even when the lamp missed the wisp's
  settings.**
- **Reopening a lamp mid-update freezes editing until it is ready.**
- **Home Mode keeps the right brightness after a reconnect.**
- **More memory free after boot:** the web UI check no longer fragments memory.
- **The app looks up a lamp's services once per connect.**
- **Smaller app and Web Config fixes** around Home Mode, Social, wisp palette
  resends and the web expressions tab.
- **Tooling:** a machine-wide firmware build lock; `lamp:flash:release` always
  downloads a fresh `beta`/`stable`; release tags include the wisp image.

### Changed
- **More refused writes show on the debug serial** as `[drop]` lines.
- **The app is version 1.1.0**, and bench builds show their commit on Info.
- **A wisp's Manual palette holds up to 16 colours.** Needs the wisp reflashed.
- **The wisp palette editor needs a wisp on 1.3.9**; an older wisp shows
  "Reading palette from wisp…" and Save sends nothing.
- **A wrong current wisp password takes up to 10 s to report.**
- **The wisp's status no longer repeats its settings.** Update the app on every
  phone that opens a wisp first.
- **Yawn is built in** and no longer offered as an expression to add.
- **A peer's yawn grows fondness on every lamp.**
- **A one-off Shifty no longer ends in a Glitchy.**
- **A smaller wisp status for the app**, up to 69 bytes less.

## 1.3.7

### Added
- **The boot history (`[boots]`) shows more:** the last startup step of a boot
  that never finished, refused Tests and greetings, phone connects, and the
  lowest largest free block while connected.

### Fixed
- **Lamps hold less memory between home-presence scans and greetings.** The
  Home Mode and wisp network pickers now scan for about 5 s before listing.
- **A local Test plays while the app is connected, even in a crowd:** the lamp
  builds the nearby list only while a screen shows it, and frees large section
  reads as they end.
- **A lamp short on memory skips a step and logs it** instead of restarting,
  outside the Bluetooth stack.
- **A malformed firmware channel from a peer no longer blanks the nearby
  list.**
- **An update that hangs or crashes in its first ~30 s rolls back** to the
  previous firmware, and the lamp passes an update on only once it has proven
  it runs.
- **A lamp that hangs while starting up restarts itself** within 30 s.
- **A lamp in a restart loop keeps watching itself**, waiting 5 minutes between
  tries.

## 1.3.6

### Fixed
- **Lioness is easier on memory and the radio in a crowd**, and greets
  newcomers one at a time.
- **Testing an expression with cascade off no longer makes other lamps play
  it.**
- **A lamp low on memory says it is busy** instead of the app asking for its
  password.
- **The native test suite passes on Linux, and CI runs on every push to dev.**

## 1.3.5

### Fixed
- **My Lamps hides lamps the phone hasn't heard lately.**
- **A lamp mid-update stays hidden from the app until the update ends.**
- **Losing the app mid zone preview no longer risks a crash.**
- **Mesh updates judge a lamp's signal by that lamp's own direct hellos.**
- **A lamp mid-update listens only to the lamp it agreed to.**
- **Other lamps' firmware traffic no longer crowds a lamp's duplicate filter.**
- **Short presence frames no longer inherit the previous lamp's details.**

## 1.3.4

Wisps update over USB only: reflash each wisp so app commands still reach it
after the connected lamp restarts.

### Added
- **Lamps have a social life of their own.** Each lamp remembers up to 100
  lamps and its feelings toward them drift with shared expressions, colours and
  time together; fond friends get longer greetings, colour shimmers and
  catching yawns. Home mode pauses it. Debug builds add `fond.*` commands.
- **Copycat chains:** a copied expression passes on, half as likely each hop,
  up to 3 hops.
- **Yawn expression.**
- **Move a strip to another data pin from the app** (advanced mode).

### Fixed
- **Mesh updates reach lamps after the sending lamp restarts:** message
  numbers start at a random point each boot.
- **Wisp changes from the app land straight after the connected lamp
  restarts;** lamps and wisps forget a seen message after 20 s.
- **The wisp's Lamps tab shows each lamp's new colours right away.**
- **Web Config's on-time picker sticks.**
- **A crash record says where the lamp crashed** (core, address, backtrace,
  uptime).

### Changed
- **Copying is rarer and calmer**, scaled down in a crowd, and never in home
  mode.
- **Settings take far less room**, stored as one compact record and migrated
  on first boot. Flashed back to an older release, a lamp starts with default
  name, colours and password.
- **`npm run wisp:flash:release` takes `IMAGE=`.**

## 1.3.3

### Added
- **A lamp remembers its last 5 boots** and prints them on the USB serial
  console at boot (`npm run lamp:tap`).
- **The app tells you how an update went**, and retries a failed one on the
  next connect.

### Fixed
- **Wisps need a USB reflash** for this release's wisp changes.
- **The wisp's Color drift Fade slider works again:** each step fades over at
  least 20 s.
- **Lamps and wisps keep working past day 25 and day 49 of uptime** (the
  millisecond clock rollover).
- **Breathing, Spotty and Shimmer pick up smoothly after home mode.**
- **With two or more wisps, a lamp follows the wisp that can still reach it.**
- **App commands to a wisp survive a second wisp nearby.** Update lamps older
  than 1.1.5 first.
- **LED setup saves on snafu.**
- **Saves that restart the lamp reconnect once.**
- **The Test button waits out an update.**
- **Lamp names behave:** a refused rename says so, and names stop at 32 bytes.

### Changed
- **Friendlier update wording** in the app.
- **Less Bluetooth chatter while a lamp is open:** a one-byte check every 3 s.
- **Smaller lamp firmware and about 7 KB more free memory.**
- **Lamps take turns passing on the wisp's messages** (up to 0.15 s stagger).
- **The wisp sends less status chatter.**
- **Wisp firmware sheds code that never ran.**

## 1.3.2

### Fixed
- **A frozen lamp restarts itself** after about 5 s (30 s during an update);
  a freeze right after an update rolls back.
- **Dropped writes show on the debug console** as `[drop]` lines.
- **No more edits that go nowhere while the app updates a lamp:** controls
  grey out under "Teaching <name> new tricks 🎓", and the app re-sends what the
  lamp missed afterwards.

## 1.3.1

### Added
- **Rotate colors:** a standard lamp's shade and base can each loop their
  colours, set from the colour sheets.

### Fixed
- **Clearing a wisp's manual palette reaches the wisp.**
- **Wisp palette and source changes show as saved only once the wisp reports
  them.**
- **`lamp:flash:release` caches per variant and tag.**

### Changed
- **The Colors page draws a standard lamp's shade the way the lamp shows
  it.**

## 1.3.0

### Fixed
- **Opening a lamp connects more reliably:** retries, and no scan during a
  connect.
- **The app connects only to the lamp you open.**
- **Re-opening a lamp right after backing out keeps the connection.**
- **A lamp you had open stays on My Lamps after the app is closed.**
- **The wisp paints black and warm white.** Warm white needs the wisp and the
  lamp updated.
- **Wisp-painted lamps hold their colour.**

### Changed
- **My Lamps lists the lamps around you:** an unheard lamp shows offline for
  five minutes, then leaves the list.
- **The app downloads lamp firmware once per launch.**

## 1.2.9

### Added
- **Moments:** Fireflies and Whisper, rare shared effects across a room of
  lamps that like each other. Older lamps ignore them.

### Fixed
- **Breathing fades more smoothly.**

## 1.2.8

### Added
- **The wisp can follow Straylight** (Primary, Secondary, Tertiary or Fill),
  over USB or the network.
- **The wisp can take Straylight over Ethernet** with a W5500 module.
- **Pulse has a Direction** (Up or Down).

### Fixed
- **Home mode with social off ignores other lamps completely.**
- **A staff lamp blooms for every friend in a crowd** past 16 lamps.
- **Crowd dimming follows the crowd right away.**
- **Every lamp type passes updates on in every mode.**
- **Lamps passing an update along stay on the update display.**
- **Shimmer's Candle and Campfire are calmer.**
- **Lamps hold up in big crowds:** failed saves retry, other lamps' effects
  take at most half the slots, cascades go out in waves, and expressions keep
  at most 8 colours.
- **Big setups keep saving**, stored compactly in pieces; unusable storage is
  cleared at startup.
- **Settings the lamp can't keep are refused up front.**
- **Going back to an older firmware** keeps a small setup; a larger one keeps
  name, password, brightness and setup state.
- **A fully set-up wisp no longer blanks the app's wisp screen.**

### Changed
- **Lamps no longer pass settings on to other lamps.**
- **The wisp sends its settings in their own message.**
- **Aurora is gone;** a wisp set to it comes up Off.
- **The wisp stops hunting for missing WiFi.**
- **A Pulse on both base and shade is one pulse rising up the lamp.**
- **A Pulse on just the base rises.**

## 1.2.7

### Changed
- **Your lamp password locks its setup WiFi** (WPA2); a lamp with no password
  or one under 8 characters keeps an open network and a read-only web page.

### Added
- **Forgot your lamp's password?** Hold BOOT for five seconds within a minute
  of power-on to clear it.

### Fixed
- **Lamp names can't hold a space.**
- **Your colours stay where you put them.**
- **Every lamp starts with its own colours.**

## 1.2.6

### Fixed
- **The expression tab works in a crowded room:** the catalogue is served from
  flash.
- **Nearby lamps show up in Social** across a normal room.
- **Lamps don't flash black in Social during an update.**

### Changed
- **My Lamps shows four lamps per row.**
- **The updating indicator shows direction:** blue receiving, purple sending.

## 1.2.5

### Added
- **The app tells you when your router is on the wrong Wi-Fi channel** (the
  lamps use channel 6).

### Fixed
- **Connecting the wisp to Wi-Fi no longer pulls it off the lamps' channel.**
- **The wisp no longer stalls while looking for Aurora.**

## 1.2.4

### Fixed
- **Steadier in a crowded room:** app-facing lists exist only while a phone
  is connected.
- **A bad save can't wipe your config.**

## 1.2.3

### Fixed
- **Updating a lamp no longer resets its Web Config.**

### Changed
- **The Social page lists only lamps that are physically nearby.**

## 1.2.2

### Added
- **Loaf lamp:** two circular gradient rings; nearby loaves spin faster.
- **Lioness lamp:** three lion zones mirror nearby lamps' colours.
- **A "near" marker on the Lamp Network page.**

### Fixed
- **Lamps no longer restart after a while in a crowd** (a scanner leak).
- **Nearby tracking is lighter on memory** and no longer caps at 16 lamps.
- **Continuous Pulse loops right away.**
- **Testing a looping expression shows it loop.**
- **My Lamps keeps a lamp's last known colour.**
- **Shade and Base always keep their labels.**
- **BLE-only lamps reappear on the Social tab.**

### Changed
- **Expression trigger intervals share one 5 minute to 5 hour range.**
- **Pulse's easing shapes only the on-strip sweep.**
- **The web config UI drops the easing control.**

## 1.2.0

### Added
- **A lamp sending firmware to a peer now shows as busy in the app.** It paints
  orange at scan time (no connection needed) with an in-voice note ("Jacko is
  busy teaching lily new tricks"), and a connect that fails against a busy lamp
  says so instead of a generic "out of range".
- **Custom lamps.** An author API for building bespoke lamp behaviours (fleet
  reachability / nearby, peer colour queries, gradients), with the staff lamp as
  a reference build (input layer, per-surface brightness, on-arrival bloom).

### Changed
- **Shimmer now flickers the lamp's own colours** instead of a fixed fire
  palette, so each lamp shimmers in its own identity — a red lamp rides
  maroon → red → yellow, a teal lamp toward bright cyan. Its four styles
  (Twinkle, Coals, Candle, Campfire) each gained their own motion — drift, sway,
  a fast flutter, ember sparks — and a floor that fades cold cells to a
  dark-but-not-off glow. It moved out of advanced mode into the general
  expression list and no longer takes a colour palette (it follows the surface).
- **Lamp names display in consistent casing** regardless of how they were typed.

### Fixed
- **Shifty picks its colour-shift time unpredictably again**, instead of the
  fixed cadence it had regressed to.
- **A lamp named "stray", "snafu", or "staff" keeps its name** instead of being
  reset to unnamed.

## 1.1.8

### Fixed
- **A saved wisp palette or source change reliably reaches the wisp** even when
  a mesh frame drops.

## 1.1.7

### Added
- **Shimmer expression.** A continuous shimmer on one "Style" dial — Twinkle,
  Coals, Candle, Campfire — with cool colors reading as sparkle and warm ones
  as flame. Behind the app's advanced mode.

### Fixed
- **Greetings show on top of a running expression** and ease back out to it,
  instead of being buried by a full-coverage effect.
- **Lamps no longer crash or reboot under heap pressure** — on a phone connect,
  with a busy roster, or during a long app session.
- **Lamps greet the nearest new arrival first.**
- **First-boot color is genuinely distinct per lamp** — same-reel lamps no
  longer collapse to the same color.
- **A transient config parse hiccup no longer factory-resets the lamp**, so a
  one-boot glitch can't lose a name, password, or expressions.
- **The wisp paints a newly-claimed lamp right away**, and take/release survives
  coex without snapping the fleet dark.
- **A quick reboot no longer advertises a stale roster.**

### Changed
- **Wisp status ring crossfades** on Off to painting instead of jumping.

## 1.1.6

### Changed
- **Faster fleet awareness** — lamps notice each other about twice as fast, with
  crowd airtime kept in budget.
- **Spotty motion recentred to Gentle → Dreamy** — the chaotic fast end is gone.
- **Pulse Size is a relative Small–Large scale** (1–10) instead of a pixel count.

### Fixed
- Adopting a lamp no longer silently pre-warms its disposition state.

## 1.1.5

### Added
- **Per-expression opacity + expanded motion.** Every expression gains a
  10–100% opacity control, plus a two-selector motion picker — Direction
  (In / Out / In-Out) and Feel — over eight motion families with live
  sparklines.
- **The wisp paints the whole fleet at once**, so a colour change lands across
  all its lamps together instead of walking them one by one.
- **Firmware auto-installs on connect.** When a lamp connects and a newer cached
  build for its variant+channel is on hand, the app pushes it without a manual
  tap, with a sparkle badge while it runs. Beta lamps can promote to stable.
- **Legacy lamps join the mesh OTA wave** — legacy receivers self-upgrade to a
  signed 1.1.5 over the air, skipping peers too weak to converge.
- **Learning-tricks card** in the Info tab.

### Fixed
- **Manual palette delivery is reliable**, and the editor populates on a fresh
  connect.
- **App→wisp control lands reliably** across a coex blackout; rapid source-pill
  taps no longer flip back.
- **Lamps no longer flap on/off wisp paint under coex loss** — only a genuinely
  vanished wisp releases the hold.
- **Web Config now serves on mesh firmware**, and legacy lamps recover their
  web-UI from a neighbor after a mesh OTA.
- **Deleting an expression with a malformed target now works.**
- **Manual-palette writes go out on Save only**, not on every picker tick.

### Changed
- **Lamp Network collapses Near/Far into one "Mesh" section** — RSSI proximity
  was too noisy for a meaningful split.
- **App is now "Lamp"** on the launcher, with the Lamplet critter icon.
- **Durations display with unit rollover** (`2h 4m`, `1m 30s`) app-wide.
- **Expressions dim under a wisp instead of pausing.**
- **Pulse can sweep as slowly as 20 s** (was 10 s).
- **Removed the wisp claim-range knob** — RSSI at close range wasn't a usable
  distance proxy.

## 1.1.4

### Added
- **Wisp presence, claims, and paint survive a dropped frame**, so a colour or
  claim change isn't lost to a brief radio blackout.

### Fixed
- **A full manual palette reaches the wisp** even as a long write, instead of
  being rejected on the phone.
- **App→wisp control is confirmed and retried** — setting the wisp's palette or
  source waits for its echo and resends on a miss.
- **Firmware version** shows verbatim, a dash when absent, and refreshes on
  connect.

### Changed
- **More reliable mesh broadcasts** across the fleet.

## 1.1.3

### Added
- **Reliable proximity greeting.** A BLE sighting always counts as near, a
  direct ESP-NOW HELLO marks a peer near above an RSSI threshold, and lamps greet
  even while an app holds the BLE connection.
- **Lamp Network screen** — peers split Near / Far, each row showing firmware
  version, channel, identity-color swatch, and an active-wisp glyph.
- **OTA update visibility.** The scanner tags a lamp mid-update "Updating" and
  the Lamp Network screen draws the OTA edge (arrow named with the peer) between
  sender and receiver.
- **Web Config picker** — Disabled / 2 min / 5 min / 15 min / Always on.

### Fixed
- **More reliable mesh delivery under BLE coex.**
- **Wisp paint dropouts** — the wisp keeps each lamp's color alive on a per-lamp
  schedule.
- **Expression color editing** previews just the edited color and pauses the
  running expression on that surface.
- **Wisp ArtNet off-state** — a wisp set Off stops emission instead of driving
  old lamps to the off-color.

### Changed
- **Lamps broadcast their blended identity color** instead of the first gradient
  stop.
- App-adopted lamps default Web Config off; legacy lamps stay on.

## 1.1.2

### Added
- **Firmware update panel** (app). Downloaded-firmware list with per-row delete
  and a newer-than install gate.
- **Nearby lamp surfacing.** Legacy BLE-only lamps that don't gossip now appear
  on the Social tab.
- **Wisp presence live-refresh** — a wisp coming online after the app connects
  appears without an app restart.
- **`wisp:flash:release`** — flash a signed wisp image over USB.

### Fixed
- **Wisp OFF release** frees its lamps promptly instead of stranding one.
- **Wisp source control** no longer flips back to Manual with empty colors.
- **USB re-flash boots the flashed image**, not a previously OTA'd slot.
- **Shifty** directional fills paint edge-to-edge.
- **My Lamps online status** reacts to a connection drop instead of going stale.

### Changed
- **Pulse** enters from off-strip and bunches at each edge.

## 1.1.1

### Added
- **Battery Saver.** A per-lamp brightness ceiling (Saver / Standard / Bright)
  with a battery-life estimate from the lamp's measured draw.
- **Faster OTA over the mesh** — firmware moves in fewer, larger packets with
  less radio contention.
- **OTA channel promotion.** A `-beta` lamp graduates to `-stable` over the air.
- **Only keyed builds can drive another lamp** — cascades and forced greetings
  are rejected from unkeyed firmware.
- **Expression motion modes** — a shared Motion control plus a Continuous mode
  that ping-pongs a wave forever.
- **Per-surface expressions** — target the shade, the base, or both.
- **Gradient shades** — up to six blended color stops along the strip.
- **Social greeting base-gradient.** Lamps exchange colors on greet and render
  the peer's base as a blended gradient; iOS and Android lamps recognize each
  other.
- **Home mode redesign** — network binding is opt-in, with per-expression-type
  and social quiet toggles.
- **Web config UI overhaul** — AP-duration setup, password gate, expressions
  modal, home-mode toggles, adopt-on-save.
- **Gamma-corrected LED output** so colors match the app instead of washing out.
- **Version reporting** shown in the app and web UI.

### Fixed
- **OTA no longer re-offers a declined or cross-variant build on a timer.**
- **A fresh lamp fills into the fleet quickly** so cascades reach it right away.
- **Expression-editor Test preview no longer leaves ghost rows.**
- **No brownout on boot** with the full segment config.

### Changed
- **Quieter idle mesh** — less background chatter, with a boot burst covering
  the initial fill.
- **Per-frame supply-budget power governor** replaces the fixed brightness cap.
- **Expression rework** across Glitchy, Shifty, Breathing, and Spotty, plus a
  universal Whole-strip / Region zone toggle.
- Local flash defaults to unsigned; signing is CI's job.

## 1.1.0

Initial mesh-era release: the ESP-NOW fleet firmware and the Flutter control
app. Everything since builds on this baseline.

### Added
- **ESP-NOW mesh networking.** Lamps discover each other, gossip presence, relay
  across hops, and prune stale peers, with a versioned wire format so
  mixed-version fleets interoperate.
- **Mesh expression cascades.** Triggering an expression on one lamp propagates
  it across the fleet with stagger timing.
- **BLE GATT control service** — real-time brightness/color plus a JSON section
  protocol, app-layer encrypted.
- **Mesh OTA firmware distribution.** Signed binaries move lamp-to-lamp with
  channel / version / variant gating, plus a web and USB installer for first
  flash and recovery.
- **Expressions system.** Per-surface firmware animations the lamp auto-triggers,
  each schema-driven so the app builds its editor from the descriptor.
- **Lamp personality and social greetings.** Each lamp has a SocialMode and
  per-peer disposition; lamps greet with a shade waveform on meeting and dim as
  the room crowds.
- **Wisp infrastructure node** — a Seeed XIAO ESP32-C6 that subscribes to an
  Aurora palette feed, distributes paint over the mesh, and beacons status.
- **Flutter control app** — adoption, color and gradient editing, the
  expressions editor, a firmware panel, and wisp control, all over BLE.
