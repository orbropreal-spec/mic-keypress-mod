# v1.2.0

- Hears more key sounds: lower threshold and minimum level, softer attack check.
- Much fewer presses from voice: every sound is checked by a small built-in neural network trained on keyboard and speech recordings.
- New setting **Voice filter** (0-100). "Decay check" was removed.
- The meter shows "voice (skipped)" when a sound was rejected.
- Some settings were renamed, so the new default values apply automatically.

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
