# Stereo audio

Enable `MANGO_BUILD_AUDIO` and link `mango::audio` or `mango::mango`.
The module defaults on in a standalone build and off in minimal and embedded builds.
Output uses AudioToolbox on macOS, WinMM on Windows and ALSA on Linux.
Install the ALSA development headers before configuring Mango on Linux.
Without ALSA you can still render offline.

## Play a sample and a track

```cpp
#include <mango/audio/audio.hpp>
using namespace mango::audio;

Device device(64);
Sample click("click.wav");

void start()
{
    if (!device.open())
        return;

    device.setMusicVolume(.45f);
    device.playMusic("background.ogg", { .loop = true, .fadeIn = 1 });
}

void onClick(float pan)
{
    device.play(click, { .volume = .8f, .pan = pan });
}
```

See [audio_play.cpp](../../examples/misc/audio_play.cpp) for a complete player.
Keep the device alive during playback. Closing it stops all voices.
A full mixer returns an inactive `Voice`. Discarding a handle leaves the sound playing.
Keep the handle to pause, resume, adjust the pitch or call `stop(.25f)` for a quarter-second fade.
Pan ranges from −1 (left) to +1 (right). Center preserves the stereo signal.
Pitch changes playback speed and ranges from 0.125 to 8. Mix levels are linear.
The final stereo output is clipped to ±1.

## Choose a source

- `Sample` decodes mono or stereo WAV, MP3 or Ogg Vorbis into reusable 48 kHz stereo float frames. Multiple voices share the PCM.
- `playMusic` validates the source and starts a decoder thread per track. File playback retains the mapping. The memory overload copies the encoded bytes. Both samples and music accept a Mango filesystem path plus a relative filename for packed assets.
- `play(generator, context)` calls a procedural source on the rendering thread. Fill the entire span of stereo frames without allocating, blocking or throwing. The generator controls its own pitch and looping. Keep the context alive until the voice is inactive or the device has closed.

Handle file and decoder exceptions on the control thread. Use one control thread for playback commands and call `collect()` periodically to release completed tracks. Starting a sound also collects finished voices.

For offline rendering use `Mixer` and pass a span of frames to `render()`. It overwrites the buffer. Use decoded samples for deterministic rendering because streaming inserts silence if the decoder falls behind. Never render manually while a device is playing.
