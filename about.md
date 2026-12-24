# Mic Keypress

Listens to your **microphone** and catches the **click of a key**. No keyboard needs to be plugged in: tap an unplugged keyboard next to the microphone and the mod presses the jump button for a short moment (100 ms by default).

## How to use

1. Allow desktop apps to use the microphone: *Windows Settings -> Privacy -> Microphone*.
2. Enter a level. A `MIC ...` line appears in the top left corner: the loudest recent sound, the noise level and the threshold (all in dB).
3. Press a key on the unplugged keyboard. `CLICK!` should flash on that line and the player jumps.
4. If clicks are missed, lower **Voice filter**, **Threshold** or **Minimum level**. If voice still presses, raise **Voice filter**.
5. In Windows turn **off** noise suppression / audio enhancements for your microphone. These filters keep voice and remove key clicks.

## How clicks are found

- A high-pass filter removes desk thumps and rumble, then every sudden sound is noticed.
- A small neural network listens for 10 ms and decides: key or voice. It is not perfect: some consonants sound like a click.
- Headphones help a lot: GD music coming out of speakers can be heard by the microphone.

## Modes

- **Game click**: presses jump directly in the game, works inside levels.
- **Windows key**: sends a real keyboard key (Space by default), works in menus too, but only while the GD window is focused.

A key clicks both when pressed and when released. **Pause after click** (130 ms by default) stops the release from counting as a second press.
