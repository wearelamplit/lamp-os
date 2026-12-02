# Pass: wisp command key

Verifies a keyed wisp's tagged messages work with every lamp: keyed and dev
lamps on this firmware, and lamps on older releases. Run after changes to
`lampos-command-auth`, any wisp frame builder or emitter (`presence_beacon`,
`status_emitter`, `state_frame`, `paint_distributor`), the STATE drift fade
trailer, or `inject_command_key.py`.

## Hardware

- **Keyed wisp**: a beta build of this tree with the key
  (`LAMP_FIRMWARE_CHANNEL=beta`, key in `LAMP_COMMAND_KEY_HEX` or
  `~/.lamp-os-command-key.hex`), or a release image
  (`npm run wisp:flash:release`, `BOARD=s3eth` for the S3-ETH).
- **Dev wisp**: `npm run wisp:flash` (or `wisp:flash:s3eth`), keyless.
- **Keyed lamp**: `npm run lamp:flash:release`.
- **Dev lamp**: `npm run lamp:flash`.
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
| 5 | A full palette through a relay | Set a 50-colour manual palette on the keyed wisp. Pair the phone with a lamp that hears the wisp only through another lamp. | The app shows all 50 colours within about 30 s. |
| 6 | Loop stack headroom with the HMAC | On a dev build of each board, temporarily log `uxTaskGetStackHighWaterMark(nullptr)` after `PresenceBeacon::emitState` in `loop()` (not committed). Run 10 minutes keyed (`LAMP_COMMAND_KEY_HEX` set on a `LAMP_FIRMWARE_CHANNEL=beta` build) with 4+ claimed lamps fading, then the same on the base commit. | The keyed high-water mark leaves at least 1 KB free on both boards, and differs from the base by no more than the HMAC's frame (about 400 B). |
