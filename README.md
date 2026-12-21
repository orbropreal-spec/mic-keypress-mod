# Mic Keypress (Geode mod for Geometry Dash)

Listens to the microphone and detects a physical key click. It can press the in-game jump button or send a Windows key. Windows only.

## Build

The GitHub Actions workflow builds the Windows Geode mod for Geometry Dash 2.2091 with Geode 6.1.0. Open **Actions**, select **Build Geode Mod**, and download the `mic-keypress-gd-2.2091` artifact after the workflow succeeds. The artifact contains `orbrop.mic-keypress.geode`.

For a local build, install Geode CLI and Geode SDK, then run `geode build` from the project directory.

## Settings

All settings are available in Geode:
- **Output**: Game click (inside levels) or Windows key (also works in menus while Geometry Dash is focused).
- **Player**: Player 1, Player 2, or Both for Game click mode.
- **Key** and **Hold time**: configure the Windows key and its hold duration.
- **Threshold**, **Minimum level**, **Sharpness**, **Decay check**, and **Filter** tune click detection.
- **Pause after click** helps prevent the press and release of one key from triggering twice.
- **Microphone** selects a device by part of its name; empty uses the default device.
- **Show meter in level** displays loudness, noise, threshold, and click feedback.

## Compatibility

- Windows
- Geometry Dash 2.2091
- Geode 6.1.0

See [about.md](about.md) and [changelog.md](changelog.md) for additional information.
