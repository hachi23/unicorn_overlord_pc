# Fast-forward music investigation (#133)

Set `VW_MUSIC_TRACE=1` before starting the native port. The runtime logs
half-second summaries for main ports and BGM (port 8). No audio files are
written by this setting. Leave the game's volume sliders alone.

1. Play a repeatable music passage with minimal dialogue or effects. Record
   ten seconds at normal speed, ten in fast-forward, then ten at normal speed.
2. Repeat from the same point without fast-forward. Compare the same musical
   phrases. Keep the lines beginning with "Music t=" and the port-open lines.
3. Find the active port by input power. Port 8 may be silent. Gain values
   are per channel, with 32768 at unity. Only consider active channels.
4. If gain falls while input power stays steady, trace sceAudioOutSetVolume.
   If input power falls with stable gain, attenuation happens upstream.
   A lower difference_ratio on the same passage suggests lost treble.
   Silence or a different arrangement makes that comparison unreliable.

These measurements cannot identify a specific FMOD effect or prove a tempo
change. Confirm the fast-forward transition in the game before patching it.
Keep normal volume sliders, fades, and cutscene audio working. To check
tempo separately, use VW_AUDIO_DUMP with a local prefix and compare beat
intervals in the resulting 48 kHz PCM. Do not commit game audio.

### Android

For a local diagnostic run, create an empty `music-trace.enabled` file in the app's external `files/user` directory before launching. Read the `Music t=` lines through `adb logcat -s UnicornOverlord`. Remove the marker and restart the app to turn the meter off. It is off by default. The meter reports aggregate levels and channel gains only.

### Android slot 04 observation

During the pre23 command-post and encounter run, the runtime opened one eight-channel floating-point main output at port 0. The 149 half-second encounter readings had unity gain on every channel. A separate BGM port did not appear. This run did not establish a matched fast-forward interval, so it cannot explain the reported difference. Changing the gain on this port would also change dialogue and sound effects.
