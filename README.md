# hid-gamesir-t3lite

Linux kernel driver (DKMS) for the **GameSir Tegenaria Lite** gamepad that makes the
rear paddles (L4/R4) work.

Without it, the pad is handled by `xpad` as a plain Xbox 360 controller, and the
paddles and the Share button are not reported. This driver uses the pad's second
USB interface, which carries all inputs, and exposes a single complete gamepad
named `GameSir Tegenaria Lite`.

This is an unofficial project, not affiliated with GameSir.

## Supported device

| USB ID      | Mode                                              | Supported |
|-------------|-------------------------------------------------  |-----------|
| `3537:1093` | Xbox (XInput)                                     | yes       |
| `3537:1094` | HID gamepad, shows up as "GameSir-Tegenaria Lite" | no        |
| `057e:2009` | Nintendo Switch Pro Controller                    | no        |

Check the current mode with `lsusb`. In the unsupported modes the driver does
nothing and the pad behaves as it would without it.

## Requirements

- Linux 6.17 or newer (the driver uses `BTN_GRIPL`/`BTN_GRIPR`). Only tested on
  Arch Linux with kernel 7.3.
- DKMS, a compiler and the headers for your kernel. On Arch:
  `sudo pacman -S --needed dkms base-devel linux-headers`
- The `xpad` module, which is included in most distribution kernels.
- With Secure Boot enabled, the DKMS signing key has to be enrolled.

## Install

```sh
sudo ./install.sh
```

Then unplug the gamepad and plug it back in. Run the script again after changing
the source: it replaces the installed version. DKMS rebuilds the module on kernel
updates.

The script installs:

- the module source in `/usr/src/hid-gamesir-t3lite-1.0`, registered with DKMS
- a udev rule, `/etc/udev/rules.d/72-gamesir-t3lite.rules`

## Uninstall

```sh
sudo ./uninstall.sh
```

Replug the gamepad and it goes back to `xpad`.

## Button mapping

| Control               | Event code                              |
|-----------------------|-----------------------------------------|
| L4 / R4               | `BTN_GRIPL` / `BTN_GRIPR`               |
| Share                 | `KEY_RECORD`                            |
| A, B, X, Y            | `BTN_A`, `BTN_B`, `BTN_X`, `BTN_Y`      |
| LB / RB               | `BTN_TL` / `BTN_TR`                     |
| LT / RT               | `ABS_Z` / `ABS_RZ` (0..255)             |
| Back, Start, Home     | `BTN_SELECT`, `BTN_START`, `BTN_MODE`   |
| Stick clicks          | `BTN_THUMBL`, `BTN_THUMBR`              |
| Left / right stick    | `ABS_X`, `ABS_Y` / `ABS_RX`, `ABS_RY`   |
| D-pad                 | `ABS_HAT0X`, `ABS_HAT0Y`                |

SDL 3.4 recognises L4 as `paddle2`, R4 as `paddle1` and Share as `misc1`.

A/B and X/Y follow the **labels printed on the buttons**. The pad itself reports
these pairs swapped, and the driver swaps them back. If they are still swapped in
a game, check for a leftover remap in Steam or in the game.

## Testing

```sh
evtest    # choose "GameSir Tegenaria Lite"
```

## Troubleshooting

**The pad reconnects every 2-3 seconds.** The firmware resets the pad when the
host does not read its first interface. The driver prevents this by keeping the
`xpad` device open. Check that both modules are loaded with
`lsmod | grep -E 'xpad|gamesir'`, and look for errors in `sudo dmesg`.

**L4/R4 are missing in games.** Check `lsusb` for `3537:1093`, and make sure that
only one controller is visible. If the `xpad` duplicate ("Generic X-Box pad")
is visible too, the udev rule is not applied, so replug the pad. Games also need
to support paddles, or you can bind them in Steam Input if it offers them.

**Share also takes a screenshot.** The pad sends Win+PrtSc by itself on its
keyboard interface. The driver leaves that untouched.

## Known limitations

- Rumble is implemented but has not been confirmed on hardware yet.
- There is no debouncing. Short contact bounces of a few milliseconds were seen
  on R4 of the test unit and may register as double presses.

## How it works

The pad has two USB interfaces:

- **Interface 0** is Xbox 360 compatible and is driven by `xpad`. It does not
  report the paddles.
- **Interface 1** is a HID device with a keyboard, a mouse and a vendor-specific
  collection. It streams input report `0x10` about 1000 times per second, without
  any initialisation.

Layout of report `0x10`:

| Byte  | Content                                                                              |
|-------|--------------------------------------------------------------------------------------|
| 0     | Report ID, `0x10`                                                                    |
| 1     | `0x14`                                                                               |
| 2     | D-pad up `01`, down `02`, left `04`, right `08`, Start `10`, Back `20`, L3 `40`, R3 `80` |
| 3     | LB `01`, RB `02`, Home `04`, B `10`, A `20`, Y `40`, X `80`                          |
| 4, 5  | LT, RT (0..255)                                                                      |
| 6..13 | LX, LY, RX, RY: signed 16-bit little endian, Y grows upwards                         |
| 14    | Share `02`, L4 `04`, R4 `08`                                                         |

Bit values are hexadecimal, and button names are the printed labels. The
remaining bytes are not used by the driver.

The driver binds to interface 1 and builds the gamepad from this report. Two
things still involve interface 0:

- **Keepalive.** An input handler keeps the `xpad` device open so that interface 0
  is always read and the firmware does not reset the pad.
- **Rumble** is sent to the OUT endpoint of interface 0 as an Xbox 360 rumble
  packet.

The udev rule hides the `xpad` device from applications. Otherwise the pad would
show up twice, and SDL would drop the paddles, because it reuses the mapping of
the first pad it sees for every pad with the same USB ID. The rule only applies
if the module is available for the running kernel, so if a build fails, the pad
still works through `xpad`.

## License

GPL-2.0-or-later
