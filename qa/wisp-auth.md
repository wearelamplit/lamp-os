# Pass: wisp command key

Verifies a keyed wisp's tagged messages work with every lamp: keyed and dev
lamps on this firmware, and lamps on older releases. Then verifies a keyed
lamp acts on no wisp without the key while still relaying it, and measures
what the check costs the receive task. Run after changes to
`lampos-command-auth`, any wisp frame builder or emitter (`presence_beacon`,
`status_emitter`, `state_frame`, `paint_distributor`), the STATE drift fade
trailer, `WispGate`, `MeshLink::handleRecv`, `WispRoster::recordPeerClaimFrame`
or `inject_command_key.py`.

## Hardware

- **Keyed wisp**: a beta build of this tree with the key
  (`LAMP_FIRMWARE_CHANNEL=beta`, key in `LAMP_COMMAND_KEY_HEX` or
  `~/.lamp-os-command-key.hex`), or a release image
  (`npm run wisp:flash:release`, `BOARD=s3eth` for the S3-ETH).
- **Dev wisp**: `npm run wisp:flash` (or `wisp:flash:s3eth`), keyless.
- **Keyed lamps**: two (`npm run lamp:flash:release`); the second is row 11's relay.
- **Dev lamps**: two (`npm run lamp:flash`); the second is row 8's far lamp.
- **Old lamps**: one on the current beta release, one on v1.3.9.
- Phone with the app. Tap every board on serial:
  `npm run lamp:tap -- <port>:wisp <port>:lampA … -o /tmp/wisp-auth.log`.

## Steps

| # | Check | Do | Pass |
|---|---|---|---|
| 1 | Boot lines | Boot each wisp and lamp on the tap. | The keyed wisp and keyed lamp print `[auth] command key: present`; the dev wisp and dev lamp print `absent`. |
| 2 | Keyed wisp + keyed lamp | Keyed wisp in Manual with a palette, drift How often 30 s, Fade 100%. Dim the space from the app. Open the wisp screen. | The lamp paints, drift steps fade smoothly, the space dim lands, and the app shows the wisp and its status. |
| 3 | Keyed wisp + dev lamp; dev wisp + dev lamp | Repeat row 2 with the dev lamp, once per wisp. | The dev lamp paints, fades and dims under both wisps. |
| 4 | Keyed wisp + older lamps | Repeat row 2 with the beta lamp and the v1.3.9 lamp. | Both paint, drift fades stay smooth, and the dim lands: the tag is invisible to them. |
| 5 | A full palette through a relay | Save an 8-colour manual palette, each colour with white, on the keyed wisp. Pair the phone with a lamp that hears the wisp only through another lamp. | The app shows all 8 colours within about 30 s. |
| 6 | Loop stack headroom with the HMAC | On a dev build of each board, temporarily log `uxTaskGetStackHighWaterMark(nullptr)` after `PresenceBeacon::emitState` in `loop()` (not committed). Run 10 minutes keyed (`LAMP_COMMAND_KEY_HEX` set on a `LAMP_FIRMWARE_CHANNEL=beta` build) with 4+ claimed lamps fading, then the same on the base commit. | Record the lowest mark, keyed and base, per board. Pass: at least 1 KB free keyed on both boards. |
| 7 | Keyed lamp ignores a dev wisp | Power off the keyed wisp. Dev wisp in Manual with a palette. Keyed lamp and dev lamp both in its range. Dim the space from the app paired with the dev lamp. | The keyed lamp keeps its own colours and brightness and never shows the dev wisp's paint; its tap prints `[auth] wisp <dev wisp MAC> ignored (no valid tag)` about once a minute, never more than once a second. The dev lamp paints and dims. An app paired with the keyed lamp shows no wisp. |
| 8 | Keyed lamp still relays a dev wisp | Row 7's setup, with a second dev lamp that hears the dev wisp only through the keyed lamp. Open the wisp screen from an app paired with that second lamp. | The app shows the dev wisp, its palette and its status: the keyed lamp relayed HELLO, PALETTE and status it did not act on. |
| 9 | Keyed wisp ignores a dev wisp's claims | Keyed wisp and dev wisp both on, the dev wisp closer to the keyed lamp. Watch the keyed lamp for a minute. | The keyed lamp keeps painting from the keyed wisp: the keyed wisp ignores the dev wisp's closer CLAIM, so it never yields the lamp to a wisp the lamp ignores. |
| 10 | Receive-task verify time | On a keyed `LAMP_FORCE_DEBUG=1` lamp build, make a temporary patch (not committed). (a) In `MeshLink::handleRecv`, wrap the `wispGate_.admit` call with `esp_timer_get_time()` and log the microseconds with the type and length. (b) Once at boot, after `command_auth::initFromBuild()`, time `command_auth::checkTaggedFrame` 100 times each on a 1470-byte and a 721-byte buffer tagged with `command_auth::appendTag` (the largest STATE and CLAIM) and log the median and max. Run the keyed wisp with every bench lamp claimed and fading for at least 100 STATE frames, 100 CLAIMs and 100 CONTROL_OP copies (open the wisp screen a few times), and read the `[meshmix]` line's `control=` count (per 30 s) for the CONTROL_OP copies a lamp hears. | Record (a)'s median and max per type and (b)'s figures. Pass: every max under 1 ms, including (b)'s 1470-byte frame, and the CONTROL_OP copies per second times their max stays under 10 ms a second. Over that, hold the landing and report the numbers. |
| 11 | A keyed relay passes the tag on | Keyed wisp in Manual with a palette. A keyed lamp in its range, and a second keyed lamp that hears the wisp only through the first. Pair the phone with the far lamp and open the wisp screen. | The app shows the wisp, its palette and its status, and the far lamp's tap prints no `[auth] ... ignored` line: the relay sent the frames with their tags intact. |
