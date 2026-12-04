# Wisp

A small magical light that signals to others. Wisp is dedicated infrastructure (Seeed Xiao ESP32-C6 with a remote antenna, or a Waveshare ESP32-S3-ETH with Ethernet on the board, see below) — the rebuilt identity of the old `software/artnet-repeater/` board. It is not a lamp; it is a non-participating helper that sits at the edge of the mesh.

## Two jobs

1. **Palette bridge.** Follows a palette from Straylight over OSC 1.0 (SLIP frames on the USB serial console, or UDP port 9000 on the softAP, its STA LAN join or wired Ethernet) and fans out per-lamp paired colors to the mesh over ESP-NOW. The app picks which Straylight palette role it follows (primary, secondary, tertiary or fill); the address is `/straylight/palette/<role>/colours`, flat RGB floats 0..1. Or the wisp follows a Limbic Maestro's live palette slot instead: the app's Maestro choice and slot picker under the OSC source, or `osc:mode maestro` and `osc:slot <1-10>` on the console (the `setOsc` wispOp), make it read `/palette/live/<slot>`, in either format a Maestro sends, hex ints or a Limbic float layout (white on the lamps' white LEDs, amber mixed in as orange, UV dropped); point the Maestro at the wisp's address, port 9000. Or the wisp follows any other OSC sender on a typed address: Custom on the app's Straylight | Maestro | Custom switch, with an address typed or picked from presets saved on the phone, or `osc:addr </path>` then `osc:mode custom` on the console (the `setOsc` wispOp with `"mode":"custom","address":...`), make it read that one address, matched exactly, in any of the same formats (or RGB floats in threes), told apart by the type tags. A Custom address is up to 15 printable ASCII bytes starting with `/`, with none of `"` `\` `#` `*` `,` `?` `[` `]` `{` `}`. The wisp reports where a sender should send in its settings (`ip` in `wispConfig`): the Ethernet address while the cable is up, else its STA address on the venue LAN, never the softAP's. A DHCP reservation on the venue router keeps that address from moving under a sender. Lamps take the palette as a gradient (each lamp a blend from along it) or as swatches (each lamp two of the palette's own colours, a repeated colour on more lamps' base); `paint:swatches on|off` on the console or the `setSwatches` op picks it, and it is stored.
2. **ArtNet bridge.** Paints pre-mesh lamps, which have no mesh stack and take color only as ArtNet DMX over WiFi. This is the reason wisp runs a softAP and a BLE stage beacon at all — see below.

## Painting pre-mesh lamps

Pre-mesh lamp firmware joins a WiFi network whose credentials it finds in a non-connectable BLE advert (magic `42007`, payload `<ssid\0><password\0>`), then listens for ArtNet DMX on UDP/6454. So wisp brings up a softAP on the mesh channel in `WIFI_AP_STA` (`main.cpp`), advertises those credentials via `StageBeacon`, and emits universe-1 frames from `src/artnet/`.

One frame carries 8 fixtures of 10 channels (shade RGBW, base RGBW, mode, parameter). A pre-mesh lamp picks its fixture slot at random on boot, so assignment is neither stable nor unique — unlike the mesh path, which keys each lamp's colors on its real MAC. Wisp fills the 8 slots by running synthetic MACs through the same `TupleSampler` the mesh path uses, so both fleets sample one palette. Base and shade are swapped into the frame to match `PaintDistributor`'s surface mapping; without that a mixed room renders the two fleets inverted.

Emission is ~1 Hz (a faster stream would steal TX airtime from ESP-NOW RX on the shared radio) and unicasts to each joined station in AP mode, because WiFi broadcast has no MAC-layer ack. Turning paint off just stops the frames: pre-mesh lamps hit their 30 s ArtNet timeout and fade back to their own scene.

## Off-by-default paint

Status reporting and mesh-inventory tracking run unconditionally at boot. The OSC UDP listener is bound, and the WiFi STA join to a stored network runs, only while the source mode is Osc (the STA join also only while Ethernet is not up); each attempt scans the mesh channel only, joins only if the network is there, and backs off (10 s doubling to 5 min) when it isn't, so the radio stays on the mesh. **Choosing Manual or OSC in the app is the opt-in to paint, and the choice is stored.** A fresh wisp starts Off and paints nothing until someone picks a source. After a reboot or power blip the stored source comes back and painting resumes: Manual repaints its stored palette, Straylight resumes as soon as a palette arrives. Off comes back as Off.

In Osc mode a stream gap is not an opt-out: after 30 s with nothing from Straylight (or as soon as Straylight sends a blank one for an unbound role) the wisp lets lamps ease home and shows its off color, but stays in Osc mode, and the next palette resumes painting with no app action. A Maestro or Custom palette never goes stale: lamps keep it until the slot, address, sub-mode or source changes (a blank one still sends them home). Changing the sub-mode, slot or Custom address sends lamps home until the new address's first palette.

Prefer USB serial or Ethernet for the OSC feed. Over WiFi UDP the wisp hears Straylight's whole feed, not just its palette, on the radio it shares with the mesh, and a restate burst can overflow lwIP's 6-datagram socket queue and drop the palette, possibly on every restate, so a change lost that way waits for the next change.

Lamp overrides are transient (RAM-only on the lamp side). When wisp drops or paint mode goes off, lamps re-render their saved base config. The user's stored config is never touched.

## Wired Ethernet

A WIZnet W5500 SPI module gives the XIAO wisp a cable to the venue network, so the OSC feed arrives without the radio: the one radio stays on channel 6 doing ESP-NOW and the softAP for pre-mesh lamps, and the STA never joins. On the XIAO the module is optional and every XIAO wisp runs the same firmware; there is no setting. The S3-ETH has the W5500 on the board and its own build (below).

| W5500 | XIAO pin | GPIO |
|---|---|---|
| SCLK | D8 | 19 |
| MISO | D9 | 20 |
| MOSI | D10 | 18 |
| SCS (CS) | D3 | 21 |
| INT | D2 | 2 |
| RST | not wired; the module's own pull-up holds it, and the driver resets the chip over SPI | |
| 3V3 / GND | 3V3 / GND | |

The pins are the `WISP_ETH_*` build flags in `platformio.ini`. They avoid everything the wisp and the board already use: D1 (GPIO 1) drives the LED ring, D0 (GPIO 0) is kept free, D6/D7 (GPIO 16/17) are UART0 where the ROM prints its boot log, GPIO 3 and 14 are the RF switch and antenna select, GPIO 12/13 are USB, and none of the C6 strapping pins (GPIO 4, 5, 8, 9, 15) is used. D4/D5 (GPIO 22/23, the board's I2C pair) stay free. Use a 3.3 V module.

At boot the wisp probes for the W5500 once (`ETH.begin`, DHCP). With no module fitted the probe fails within about 200 ms, the SPI bus is freed and the five pins are reset (`gpio_reset_pin`: GPIO function, output and input off, weak pull-up on), the console prints `[eth] no W5500 (cs=21); Ethernet off`, and nothing retries; the wisp behaves as one without the code. The GPIO ISR service the probe installed stays installed, which costs nothing while no pin uses it. The probe does drive SCLK, MOSI and CS for that moment, which is why those header pins are reserved for the module.

A module-less boot also prints the framework's own error lines just before `[eth] no W5500`, and they are expected:

- `E (..) w5500.mac: w5500_reset(..): reset timeout` then `E (..) w5500.mac: emac_w5500_init(..): reset w5500 failed`, or, when the floating MISO line reads as a cleared reset bit, `E (..) w5500.mac: W5500 version mismatched, expected 0x04, got 0x..` then `E (..) w5500.mac: emac_w5500_init(..): verify chip ID failed`
- `E (..) esp_eth: esp_eth_driver_install(..): init mac failed`
- `[..][E][ETH.cpp:..] beginSPI(): SPI Ethernet driver install failed: ..`

With a module fitted, Ethernet counts as up when it has a link and a DHCP lease. While it is up the STA join is not wanted even in Osc, and an association already held drops; when the cable or lease goes, a wisp in Osc with stored credentials starts the channel-6 join again at once. The OSC socket listens on every interface, so Straylight (or anything else sending OSC) points at the Ethernet address on UDP 9000. The address shows in the app's WiFi row (`ethIp` in `wispStatus`), in the wisp's settings as the OSC send-to address (`ip` in `wispConfig`) and on the console with `eth:show`. The DHCP hostname is the softAP SSID made hostname-safe (`wisp-<name>`, lowercase, invalid characters as hyphens), set at boot, so a rename shows in the router's lease table after the next reboot.

IPv4 multicast is blocked at the chip, so multicast sACN on a lighting LAN costs the wisp nothing. Broadcast is not filtered: every broadcast frame (ARP, Art-Net broadcast and ArtPoll, DHCP, discovery chatter) costs an SPI read and a heap buffer of a full frame in the W5500 receive task, which on the C6 runs above the wisp's loop on its one core. Put the wisp on a segment that does not carry broadcast Art-Net.

The softAP for pre-mesh lamps is 192.168.4.0/24 (the core's default). A venue LAN on that same subnet collides with it. Art-Net to softAP lamps is pinned to the softAP netif, so painting pre-mesh lamps is unaffected; the risk is IP traffic toward the venue side, such as replies to the OSC sender, which the wisp may route out the softAP instead of the cable. Give the venue network any other range.

IP forwarding is on in the prebuilt framework (`CONFIG_LWIP_IP_FORWARD=y`), so the wisp plainly routes between the softAP and Ethernet, with no NAT. A softAP lamp's packet addressed off its subnet goes out the cable, and replies cannot find their way back unless the venue router has a route to 192.168.4.0/24. This is the same exposure the STA join already had. Turning it off takes a `custom_sdkconfig` entry, at the cost of a full IDF rebuild; the wisp does not do that.

## Waveshare ESP32-S3-ETH

The same firmware also builds for the Waveshare ESP32-S3-ETH, a board with an ESP32-S3R8 (dual core, 8 MB octal PSRAM), 16 MB of flash and a W5500 on the board, so Ethernet needs no wiring. Build and flash it with `npm run wisp:build:s3eth` and `PORT=/dev/cu.usbmodem… npm run wisp:flash:s3eth` (env `waveshare_esp32_s3_eth` in `platformio.ini`); without `PORT`, PlatformIO picks the port. Both are dev builds. Its console is the S3's own USB port (USB-Serial/JTAG, a `usbmodem` device), the same Serial the C6 uses, so the console commands and OSC over serial work unchanged.

| W5500 | GPIO |
|---|---|
| SCLK | 13 |
| MISO | 12 |
| MOSI | 11 |
| CS | 14 |
| INT | 10 |
| RST | 9, pulsed by the driver at start |

The pins are Waveshare's "Network port control pin description" table on the [ESP32-S3-ETH wiki](https://www.waveshare.com/wiki/ESP32-S3-ETH). The LED ring's data line goes on GPIO 1, the same GPIO as the C6 wisp's D1. On this board GPIO 1 is otherwise only the camera connector's VSYNC, so fit no camera module; it is no strapping pin (those are GPIO 0, 3, 45 and 46), nor USB (19, 20), flash or PSRAM (26 to 37, with 33 to 37 the octal PSRAM), nor a W5500 pin. The board's own WS2812 on GPIO 21 is not driven and stays dark; the ring is the status light.

Pins against the C6 wisp: the LED ring is the same (GPIO 1). Every W5500 pin differs, since the S3's W5500 is wired on the board (SCLK 13, MISO 12, MOSI 11, CS 14, INT 10 here, against 19, 20, 18, 21 and 2 on the XIAO), and the S3 drives the W5500's RST on GPIO 9 where the XIAO leaves it unwired.

What differs from the C6 wisp:

- No external antenna. The XIAO's RF switch and antenna select (GPIO 3 and 14) are the XIAO's alone: the antenna select runs only under the XIAO board macro, and GPIO 14 is the W5500's CS here.
- Two cores. The Arduino loop runs on core 1 and the WiFi task, where the ESP-NOW receive callback runs, on core 0, so they run at once. Everything the receive callback, the FreeRTOS timer callbacks and the WiFi event callback share with the loop sits behind a FreeRTOS mutex, a `portMUX` spinlock or a `std::atomic`, each of which holds across cores.
- PSRAM is on (the N16R8 board definition), so the heap is larger than the C6's.
- Its own signed release image. Each release publishes `wisp-firmware-s3eth-signed.bin` beside the C6's `wisp-firmware-signed.bin`, signed the same way. `BOARD=s3eth PORT=/dev/cu.usbmodem… npm run wisp:flash:release` flashes it (`BOARD` defaults to `c6`). The script refuses an image whose header names another chip than `BOARD`'s, and it passes esptool `--chip` for `BOARD`, so esptool refuses a connected board of the other chip. The second-stage bootloader checks the chip id in an app image too, so a C6 image never runs on an S3 or the reverse. No path delivers firmware to a wisp over the air; lamps take only images whose LSIG channel carries their own `{type}-` prefix, and a wisp image's channel has none.

## Command key

A signed wisp tags every message it sends with the fleet's command key, the 8-byte tag lamps already put on `MSG_EVENT` and `MSG_COMMAND` (see `command_auth` in [`docs/dev/networking.md`](../../docs/dev/networking.md)). The release images (`npm run wisp:flash:release`, both boards) are built keyed in CI. A beta or stable build, local or CI, takes the key from `LAMP_COMMAND_KEY_HEX` or `~/.lamp-os-command-key.hex` and fails without one. A dev build (`wisp:build`, `wisp:flash`, the `:s3eth` pair) runs keyless and writes a zero tag. The boot log says which: `[auth] command key: present` or `absent`.

A lamp with the key acts only on a wisp whose tag verifies, so a dev wisp cannot paint, dim or claim a lamp running a release build: the lamp relays the dev wisp's messages for other lamps and prints `[auth] wisp <mac> ignored (no valid tag)` about once a minute. Dev lamps still follow a dev wisp. To drive release lamps, flash the wisp with a release image. A keyed wisp likewise ignores a peer wisp's claims unless they carry a valid tag, so it never yields a lamp to a dev wisp.

## How the user talks to it

Wisp takes no BLE connections: its only BLE is the non-connectable stage beacon that hands pre-mesh lamps the softAP credentials. The app talks to wisp via any nearby lamp acting as a proxy: the lamp surfaces wisp's last-overheard `MSG_WISP_HELLO` on a BLE characteristic, and forwards ops back to wisp over the mesh. WiFi credentials are configured the same way — out of the box, flash wisp once over USB and configure it from the app.

## Wire format

The messages the wisp sends (`MSG_WISP_HELLO`, `MSG_WISP_CLAIM`, `MSG_WISP_STATE`, `MSG_WISP_PALETTE`, `MSG_OVERRIDE_BRIGHTNESS`, `MSG_CONTROL_OP` wisp envelopes) are documented in [`docs/dev/networking.md`](../../docs/dev/networking.md). The wisp takes no part in the lamps' firmware OTA; it is flashed over USB only, and has no firmware intake of its own. LSIG signed-firmware footer format lives alongside the build scripts at [`scripts/README.md`](../../scripts/README.md).
