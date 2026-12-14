# Gugusse EnFlujo

[![Latest release](https://img.shields.io/github/v/release/enflujo/c-gugusse)](https://github.com/enflujo/c-gugusse/releases/latest)
**[Download the latest stable .deb](https://github.com/enflujo/c-gugusse/releases/latest)** · [All releases, including test builds](https://github.com/enflujo/c-gugusse/releases)

EnFlujo's edition of [c-gugusse](https://github.com/meantux/c-gugusse), with its own release numbers and downloads. The software captures film on the Gugusse Compact using a Raspberry Pi and the **Raspberry Pi HQ camera** (Sony IMX477) through libcamera. It runs on Raspberry Pi OS / Debian 13, 64-bit. The STL files and assembly instructions are available at [deniscarl.com](http://www.deniscarl.com).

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

Download `c-gugusse-enflujo_<version>_arm64.deb` from the
[Releases page](https://github.com/enflujo/c-gugusse/releases) under *Assets*.
Open the file with the graphical package installer on Raspberry Pi OS Desktop
(Debian 13 trixie, 64-bit). From a terminal, the equivalent command is:

    sudo apt install ./c-gugusse-enflujo_<version>_arm64.deb

`apt` pulls in all dependencies. The package adds the user who ran `sudo`
(or the first user, uid 1000) to the `gpio` and `video` groups - log out and
back in once. Other users: `sudo adduser <user> gpio && sudo adduser <user> video`.
Start it from the menu (*Graphics > Gugusse EnFlujo*) or run `c-gugusse`.
The menu entry uses [EnFlujo's logo variant 29](https://github.com/enflujo/enflujo-sensual/blob/main/logo-versiones-modulares/SVG/29.svg).
The Debian package keeps the `c-gugusse` identifier and uses an epoch of `1`
so that EnFlujo's own `0.x` releases can upgrade the earlier `1.0.3` test packages
while keeping the user's settings.

To build the package yourself, on the Pi: `./build-deb.sh` (result in `..`).

## Update from the app

The installed **Gugusse EnFlujo** app checks GitHub for stable updates on startup
and while the window stays open. To check manually, use **Help → Check for
Updates…**. When **Update to …** appears in the status bar, stop film transport
and capture, then choose **Download and Install**. The system may request
authorization. Choose **Restart Now** to start the installed version. Your
settings are kept, and builds published as pre-releases are skipped.

## Publish a release

1. Enable workflows if GitHub prompts you on the repository's [Actions tab](https://github.com/enflujo/c-gugusse/actions).
2. Push to `main`. **Paquete Raspberry Pi** builds a `.deb` you can download from **Artifacts** on the run page.
3. Open **Actions → Publicar versión EnFlujo → Run workflow** on `main`. Choose **patch**, **minor** or **major** and pick **prueba** for a pre-release or **normal** for **Latest**. With **auto**, the last commit can specify `[patch]`, `[minor]`, `[major]` or `[skip release]`. Without a marker it uses **patch**.
4. Actions calculates the next EnFlujo version, commits `debian/changelog` and creates an `enflujo-vX.Y.Z` tag on that commit. It builds from that revision and checks the `.deb` downloaded from the draft before publishing it. Both channels use the same version series.
5. Download the `.deb` and `SHA256SUMS.txt` under **Assets** on [Releases](https://github.com/enflujo/c-gugusse/releases). Pull `main` before starting more work so your checkout includes the changelog commit.

Use **Re-run failed jobs** to retry the same version. If the fix requires a code change, push it and start a new publication. The release record and its tag stay tied to the source revision used for the download.

## Build from source (development)

Install the build/runtime dependencies (see `libraries.list`):

    sudo apt update
    sudo apt install -y $(grep -v '^\s*#' libraries.list | grep -v '^\s*$')

    cmake -S app -B app/build -DCMAKE_BUILD_TYPE=Release
    cmake --build app/build -j4
    ./app/build/c-gugusse --local-build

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

## Camera controls

**Exposure** sets the sensor's integration time. Drag the slider for a quick
adjustment or type the requested time in milliseconds. **Actual** shows the
integration time reported by the camera for the live frame. Use the RAW
histogram to check clipping while you adjust exposure.

With the white light on, choose **Set white balance…**. Use **Measure center**
with an empty gate to sample the backlight automatically. With film in the
gate, use **Select reference area** and draw a box over an evenly lit patch
of bare backlight or a neutral transmission target. Use a region with enough
signal and no RAW clipping.

**Apply balance** uses the recommended balance for the preview and JPEG and
records it in DNG metadata. Use **Save Settings** to keep it after restarting.

**Advanced** includes the manual white-balance multipliers. Brightness,
contrast and saturation apply to the normal preview and JPEG.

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

Use **Recommend exposure → From film image** with the film stopped to
estimate a shutter time from the selected film area. For negatives, choose
**From clear negative base** and select a clean stretch of developed film
with no picture on it. Keep perforations and direct light outside the box.
This uses the base to find a capture exposure while leaving negative inversion
and film-base color correction to the RAW developer.

The recommendation uses the brightest sampled RAW channel, with 10% of the
usable range left as headroom. If the area already clips, it offers a shorter
trial exposure and asks you to measure again. Once verified on a representative
frame, keep the exposure fixed for that scan.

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
