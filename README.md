# DisplayMOD

[![Build](https://github.com/H4W9/CardputerZero_DisplayMOD/actions/workflows/build.yml/badge.svg)](https://github.com/H4W9/CardputerZero_DisplayMOD/actions/workflows/build.yml)

Second screen for the M5Stack CardputerZero. DisplayMOD drives a 2.8" ILI9341 SPI display (the EXT display) from the EXT header and mirrors the built-in screen onto it. It also includes BigTermCLI, a full-size terminal that runs on the EXT display.

![Built-in screen](screenshots/app_home.png) ![Settings app on the EXT display](screenshots/app_home_ext.png)

## Features

- 1:1 mirror of the built-in screen, with a status bar (clock, battery, IP, RAM, CPU) in the spare rows
- 12- or 24-hour clock in the status bar and on BigTermCLI's built-in screen page
- Layouts: status bar, stretch, or no bar with top/center/bottom position and a border color
- BigTermCLI: terminal on the EXT display, laid out like the Gh0st OS terminal: an Esc menu, scroll, select and find modes, copy and paste, tabs, a top bar, and the CLI app's keys and colors. It starts in your home folder
- BigTermCLI settings: text size, fit or magnify grid (80x24 to 132x43), top bar, scrollback, cursor, Alt sends Esc, text wrap
- Fonts: Terminus 12–20 (the CardputerZero OS terminal font), the CardTerm app's 4x7, 6x10 and 8x14, and the console's VGA 8x8 and 8x16
- Command history in BigTermCLI, saved after every command and kept across reboots. View the saved commands, delete single ones, or clear them all (asks first)
- Brightness follows the built-in screen, or set it yourself (10–100%)
- Option to keep the built-in screen off while mirroring, with an idle sleep timer (BigTermCLI has its own setting for the built-in screen)
- EXT display detection at boot; if nothing is connected, the 5V output and driver stay off
- Settings in the DisplayMOD launcher app, or with the `displaymod` command over SSH. While the app is open it also fills the whole EXT display

## Hardware

Tested with the common red "2.8 TFT SPI 240x320 V1.2" board (ILI9341, XPT2046 touch, SD slot). Leave the J1 jumper open so the board runs from 5V through its regulator.

| Display pin | EXT header pin | Signal |
|---|---|---|
| VCC | 6 | 5V out |
| GND | 4 | GND |
| CS | 13 | G7 (SPI0 CE1) |
| RESET | 5 | G22 |
| DC | 3 | G23 |
| SDI (MOSI) | 9 | G10 |
| SCK | 7 | G11 |
| LED | 1 | G26 |
| SDO (MISO) | 11 | G9 (detection) |

Leave the touch (T_*) and SD pins unconnected and don't use pin 2 (5V in). Power the CardputerZero off before wiring.

## Install

Copy the `.deb` to the CardputerZero, then:

```
sudo apt install ./displaymod_3.3.19_arm64.deb
sudo reboot
```

DisplayMOD and BigTermCLI appear in the launcher.

The `.deb` is on the [Releases](https://github.com/H4W9/CardputerZero_DisplayMOD/releases) page. Each release also has the original edition's `.deb` (2.x, see below).

### Releases

GitHub Actions builds both `.deb`s on every push and pull request, with the same clean zig build as `tools/build_win.py`, and keeps them as workflow artifacts. Pushing a tag `v<version>` (it must match `pkg/DEBIAN/control`) makes a draft release with both `.deb`s and their SHA-256 sums attached. A draft can also be made by running the workflow by hand with "Draft a release" ticked. Drafts stay private until they are published, and a published release is never changed: bump the version for a new one.

### Upgrading from 2.x

3.0 doesn't use a sudo rule any more. The 2.x rule stays behind after the upgrade (the store doesn't allow package scripts to remove it), so delete it once:

```
sudo rm /etc/sudoers.d/displaymod
```

Your 2.x settings are copied to `/etc/displaymod/displaymod.conf` on first start. The old `/etc/displaymod.conf` can be deleted afterwards.

## Use

**DisplayMOD**: F/X move, Z/C change a value, Enter selects, Esc goes back.

Quick settings (brightness, border color, sleep, built-in screen, history) apply at once. Settings that restart the EXT display (mirroring, layout, position, rotation, font, SPI speed, color swap, detection) are queued and shown in amber; press **A** or choose **Apply changes** to apply them together. The `displaymod` command works the same way, with **p** to apply.

![Queued change](screenshots/app_queued.png)

**BigTermCLI history** lists the saved commands, newest first. Press Enter on one to delete it. **Clear history...** asks before it deletes them all. A BigTermCLI shell that is already open picks up the change at its next prompt. In the `displaymod` command, it's History → [4] (view, press a number to delete) and [5] (clear).

![Saved commands](screenshots/app_history_list.png) ![Delete one command](screenshots/app_history_delete.png)

**BigTermCLI**: type on the CardputerZero, read on the EXT display. It works like the Gh0st OS terminal.

| Keys | Action |
|---|---|
| Esc (tap) | menu: Send Esc, scroll and select mode, text size, grid, find, paste, tabs, top bar, more settings, help, close |
| fn+Esc | Esc to the program |
| hold Esc | quit: the launcher closes BigTermCLI after 3 s, as it does every app |
| fn+F / X, fn+Z / C | up / down (history), left / right |
| fn+K / N, fn+L / M | line start / end, page up / down |
| fn+1 … 0 | F1 … F10 |
| fn+R / T, F6 | smaller / larger text, next font |
| fn+Space | scroll mode: f/x scroll a row, z/c pan the view a column (the cursor stays), g/G oldest line/back to the cursor, u/i prompts, n find (as you type), v select, p paste, o/w tabs, s settings, h keys. The top bar shows the main keys |
| fn+V | select mode: f/x/z/c move, Space start, l lines, Enter copy |
| shift+fn+L / M | scroll mode a page back / forward |
| shift+fn+F / X / Z / C | scroll mode: a row up / down, a column left / right |
| fn+H | every key on one screen |
| fn+J | screenshot of the EXT display, saved in ~/Pictures/Screenshots |

In the menu, f/x move, z/c change a value, Enter picks and a row's letter picks that row. Close tab and Close app need Enter twice. The top bar shows the tabs, battery and clock.

**Grid:** *Fit* gives programs what fits on the screen. *Magnify* gives them a fixed grid (80x24 by default) and the screen follows the cursor; z/c in scroll mode pans. With **Text wrap** off the grid is 256 columns wide, so long lines stay on one line: the screen follows the cursor, and z/c in scroll mode pan across to the rest. `ls` still lays out its columns for the screen's width.

**Fonts:** BigTermCLI uses Terminus 12 by default, the CardputerZero OS terminal font. It's a bitmap face, so text stays sharp. Also included: Terminus 14–20, the CardTerm app's fonts (4x7 for 80x34, 6x10, 8x14), and the console's VGA 8x8 and 8x16. Choose one in the app under BigTermCLI terminal, in BigTermCLI's menu, or with fn+R / T or F6.

![BigTermCLI terminal settings](screenshots/app_term_settings.png)

`exit` ends the session; ctrl+B then D leaves it running for next time.

## Original edition

`legacy/` holds the original DisplayMOD (2.x). It uses a sudo rule and a root helper instead of the service described below. That design works, but the app store doesn't accept it. It has the same features and settings, built the same way (`python legacy/tools/build_win.py`). Use one edition or the other, not both.

## Remove

Over SSH or in the CLI app (the DisplayMOD app shows the same command under Status & uninstall):

```
sudo apt remove displaymod
```

## Build

Needs an arm64 cross compiler (`aarch64-linux-gnu-gcc`), `make`, `git` and `dpkg-deb`:

```
./build.sh
```

LVGL 9.2.2 is fetched into `src/ui/lvgl` on the first build.

On Windows (or without gcc and dpkg-deb), build with zig instead. Every run is a clean build:

```
pip install --user ziglang
python tools/build_win.py
```

The .deb goes into `dist/`. `tools\deploy.cmd IP` copies it to the CardputerZero and installs it.

## How it works

- `displaymod.service` runs `displaymod-daemon` as a systemd dynamic user (`displaymod`) with a few added capabilities, not as root. The apps talk to it with `displaymod-send` over `/run/displaymod/ctl.sock`.
- `displaymod-ctl` (run by the daemon) builds the display and `pwm-gpio` brightness overlays with `dtc` and loads them through configfs, and moves the EXT display's console (tty8) onto the panel.
- The daemon starts `displaymod-mirror` on that console. BigTermCLI borrows the console while it's open.
- `displaymod-mirror` copies changed rows from the built-in framebuffer to the EXT display and draws the status bar.
- `displaymod-term` (BigTermCLI) sends keys to a tmux session that the EXT display shows.
- `displaymod-ui` is the settings app (LVGL).

## License

MIT. See [LICENSE](LICENSE).
