# Mic Keypress

Listens to your **microphone** and catches the **click of a key**. No keyboard needs to be plugged in: tap an unplugged keyboard next to the microphone and the mod presses the jump button for a short moment (100 ms by default).

## How to use

1. Allow desktop apps to use the microphone: *Windows Settings -> Privacy -> Microphone*.
2. Enter a level. A `MIC ...` line appears in the top left corner: the loudest recent sound, the noise level and the threshold (all in dB).
3. Press a key on the unplugged keyboard. `CLICK!` should flash on that line and the player jumps.
4. If clicks are missed, lower **Threshold** or **Minimum level**. If it reacts to other sounds, raise them, or raise **Sharpness**.

## How clicks are found

- A high-pass filter removes desk thumps and rumble.
- Sound is measured every millisecond and compared with the background noise of the last 60 ms, so a rising noise level does not cause false clicks.
- A click must appear suddenly and then fade fast. Voice and music usually do not, and are ignored (**Sharpness**, **Decay check**).
- Headphones help a lot: GD music coming out of speakers can be heard by the microphone.

## Modes

- **Game click**: presses jump directly in the game, works inside levels.
- **Windows key**: sends a real keyboard key (Space by default), works in menus too, but only while the GD window is focused.

A key clicks both when pressed and when released. **Pause after click** (130 ms by default) stops the release from counting as a second press.
