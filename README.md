# Film capture software for the Gugusse Compact with the Raspberry Pi HQ camera

[![Latest release](https://img.shields.io/github/v/release/meantux/c-gugusse)](https://github.com/meantux/c-gugusse/releases/latest)
**[Download the latest .deb](https://github.com/meantux/c-gugusse/releases/latest)** - all versions on the [Releases page](https://github.com/meantux/c-gugusse/releases).

Capture software for the Gugusse Compact, a film scanner built around a Raspberry Pi and the **Raspberry Pi HQ camera** (Sony IMX477), driven through libcamera. Runs on a Raspberry Pi 4B (Raspberry Pi OS / Debian 13, 64-bit); the film is lit with white LEDs. Find the STL files and the instructions to build your own Gugusse Compact at [deniscarl.com](http://www.deniscarl.com) for free and without any subscriptions.

## Features

- Live colour preview, with a click-to-zoom 1:1 raw view for checking focus
- RGB histogram of the sensor's **raw 12-bit values**, with area selection and highlight clipping per channel
- Single exposure setting, red/blue white-balance gains (no auto-exposure,
  no auto-white-balance), brightness / contrast / saturation
- Save as **DNG** (12-bit raw) or **JPG** (ISP-processed) - dropdown
- Motor-driven film transport sequence; finished frames leave by **FTP upload**
  or **local copy** (e.g. a USB drive), chosen in *Other settings...*

## Setup

The HQ camera is auto-detected by Raspberry Pi OS (`camera_auto_detect=1`,
the default in `/boot/firmware/config.txt`) - no extra configuration is
normally needed. Check with `rpicam-hello --list-cameras` (`libcamera-hello`
was renamed to `rpicam-hello` on recent Raspberry Pi OS releases). If it says
`No cameras available!`, check that the camera ribbon cable is fully seated
and correctly oriented at both ends, with the Pi powered off. If the camera
still is not detected, set `camera_auto_detect=0` and add `dtoverlay=imx477`
under `[all]` in `/boot/firmware/config.txt`, then reboot and run the check
again.

## Install (Debian package)

Download `c-gugusse_<version>_arm64.deb` from the
[Releases page](https://github.com/meantux/c-gugusse/releases) (the newest is at
the top, under *Assets*), then on the Raspberry Pi (Raspberry Pi OS, Debian 13 trixie, 64-bit):

    sudo apt install ./c-gugusse_<version>_arm64.deb

`apt` pulls in all dependencies. The package adds the user who ran `sudo`
(or the first user, uid 1000) to the `gpio` and `video` groups - log out and
back in once. Other users: `sudo adduser <user> gpio && sudo adduser <user> video`.
Start it from the menu (*Graphics > Gugusse film scanner*) or run `c-gugusse`.

To build the package yourself, on the Pi: `./build-deb.sh` (result in `..`).
Publishing a release: `git tag v0.1.0 && git push --tags` - GitHub Actions
(`.github/workflows/deb.yml`) builds the `.deb` and attaches it to a Release.
Bump `debian/changelog` (and `VERSION` in `app/CMakeLists.txt`) first.

## Build from source (development)

Install the build/runtime dependencies (see `libraries.list`):

    sudo apt update
    sudo apt install -y $(grep -v '^\s*#' libraries.list | grep -v '^\s*$')

    cmake -S app -B app/build -DCMAKE_BUILD_TYPE=Release
    cmake --build app/build -j4
    ./app/build/c-gugusse

Run from the build tree, the app uses the repo's `assets/` and `defaults/`;
installed, it uses `/usr/share/c-gugusse/` (override with `C_GUGUSSE_DATA_DIR`).

## Configuration files

They live in `~/.config/c-gugusse/` (or `$XDG_CONFIG_HOME/c-gugusse/`). Any
file that is missing at startup is created from `defaults/` (installed as
`/usr/share/c-gugusse/defaults/`); existing files are never overwritten, and
they are kept when the package is upgraded or removed.

| File | Contents |
|---|---|
| `hq-camera-settings.json` | exposure, red/blue gain, brightness, contrast, saturation (written by *Save Settings*) |
| `preferences.json` | selected film format and DNG/JPG choice (written by *Save Settings*) |
| `hardwarecfg.json` | GPIO wiring, motor limits, film formats; also `saveMode` (`ftp`/`local`) and `localFilePath` (written by *Other settings...*, as are the motors' `invert` flags) |
| `ftp.json` | FTP server for uploads (written by *Other settings...*) |

Captured frames are written to `/dev/shm/<NNNNN>.dng|jpg`, then moved to
`/dev/shm/complete/`, from where they are either uploaded over FTP to
`<ftp path>/<project>/` or moved to `<localFilePath>/<project>/`, and removed
from `/dev/shm/complete/` once safely there.

## RAW histogram

Open **Histogram** to see the red, green and blue distributions, with shadows
on the left and highlights on the right. The dashed line marks the sensor's
black level. The **Clipped** column shows the percentage of sampled values
that reached the sensor's white level in each channel.

Choose **Select area** and drag a box over the film in the preview. The blue
outline marks the area measured by the RGB graphs and percentages. The header
also names any clipped channels in the full frame. Use **Full frame** to
measure the entire image again. The selection stays in sensor coordinates
when you flip or zoom the preview.

## Focus peaking

Select **Peaking** to highlight sharp edges in green and compare focus inside
the dashed box. Click fine detail on the film to center the zoom there.
With the film stopped and the lighting fixed, turn the focus ring slowly
through the point where the reading peaks and starts falling. Turn it back
until the live reading is as close as possible to **Best**.

The bar shows the current reading as a percentage of the best seen for the
same area. It can reach 100% while the reading is still rising. **Reset best**
starts a new comparison. The reference also resets when the film moves, the
zoom changes, or camera or lighting controls change. The indicators are only
shown in the preview.

## Microstepping check

Open **Other settings** and select **Calibrate** next to the motor. Mark the
shaft of the 1.8° motor, select **Start test**, then choose how far the mark
turned. With the TMC2208 in STEP/DIR mode, one full turn indicates 1/8 and
half a turn indicates 1/16. Two and four turns indicate 1/4 and 1/2. A quarter
turn is outside the supported hardware settings for this test.

Select **Use result**, then **Save**. If no calibration reference was already
saved, the first measurement becomes the reference for the stored profile.
Later measurements scale the profile's step counts, rates and speed limits
relative to that reference.

### Optional command-line check

On the Pi, close both capture applications and remove film and reel load. Mark
the motor shaft before starting. With the Python bindings for libgpiod 2.x
installed, send 800 rising STEP edges to one motor:

```bash
/usr/bin/python3 tools/calibrar_microstepping.py mover \
    --config ~/.config/c-gugusse/hardwarecfg.json --motor pickup
```

For Gugusse Roller, use its `hardwarecfg.json` as `--config`. Measure the total
angle, including any full turns. For example, 90 degrees with an 800-pulse
test on a 1.8-degree motor gives 1/16 microstepping:

```bash
/usr/bin/python3 tools/calibrar_microstepping.py calcular \
    --pulsos 800 --angulo 90 --referencia 8
```

Use `--paso-motor` for a different full-step angle and `--relacion` for the
number of motor revolutions per revolution of the observed shaft. Set
`--referencia` to the microstepping used to tune the existing profile. The
factor applies to step distances and rates in that profile. Keep timing values
and validate one frame advance on a test strip before saving any changes.

## Other settings

The *Other settings...* button (bottom of the window, disabled while a sequence
runs) opens a window that replaces `../GugusseRoller`'s
`MotorsAndFtpSetup.py`:

- **Export mode** - *FTP upload* (server, user, password, path, and a *Test FTP
  settings* button that creates, uploads to and removes a scratch directory) or
  *Local copy* (a save path, typically the mount point of a USB drive; it must
  already exist - only the project sub-directory is created).
- **Motor direction** - a *Test motor* button per motor (turns it a short way
  "clockwise") and an *invert* checkbox to correct the direction.

*Save* writes `ftp.json` / `hardwarecfg.json` immediately and applies the
change without restarting.

## Frame numbering

Whenever the project name changes (and at startup, and when the export mode
changes) the destination `<project>/` directory - on the FTP server or the local
path - is listed, and numbering continues one past the highest frame number
found there (`00041.dng` -> next frame is 42). A new or empty project starts at
0. Frames still waiting in `/dev/shm/complete/` count too. Capturing is held
off for the moment the listing takes; if the destination can't be checked
(server unreachable, drive not mounted) a warning says so and numbering simply
continues from its current value.

The number the next frame will get is always shown next to the project name
(*Next frame: 00042*). While the check is running - up to 90 s for an FTP
server that is asleep, with a countdown - pressing *Start Sequence* is not
lost: the button turns into *Cancel start* and the sequence begins by itself
as soon as the numbering is known (press it again to cancel). If the check
fails, nothing starts automatically; the number is then marked *unverified*.
