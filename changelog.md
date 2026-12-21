# v1.1.0

- Settings and descriptions are now in English (GD fonts have no Cyrillic, so Russian text did not show up).
- New click detector: 1 ms measurement instead of 20 ms, high-pass filter, background noise that follows the room both up and down.
- Rejects voice and music: clicks must start suddenly and fade fast (new settings Sharpness and Decay check).
- New settings: Sharpness, Decay check, Filter.
- Fixed microphone buffers not being returned to Windows correctly.
- Records at 48 kHz when the microphone supports it; the holding of a Windows key no longer pauses the recording.
- If the microphone cannot be opened, the mod retries every few seconds.

# v1.0.0

- First version: a key click picked up by the microphone presses the button for 100 ms.
