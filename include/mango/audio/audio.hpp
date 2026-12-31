/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/filesystem/file.hpp>
#include <memory>
#include <span>
#include <vector>

namespace mango::audio
{
    inline constexpr unsigned sampleRate = 48000;

    struct Frame
    {
        float left = 0;
        float right = 0;
    };

    // Immutable stereo PCM. Encoded input is consumed during construction.
    class Sample
    {
        friend class Mixer;
        std::shared_ptr<const std::vector<Frame>> m_frames;

    public:
        explicit Sample(ConstMemory encoded);
        explicit Sample(const std::string& filename);
        Sample(const filesystem::Path& path, const std::string& filename);
        explicit Sample(std::vector<Frame> pcm);
        std::span<const Frame> frames() const { return *m_frames; }
    };

    struct Playback
    {
        float volume = 1;
        float pan = 0;      // -1 left, 0 original stereo, +1 right
        float pitch = 1;    // sample playback rate, 0.125 .. 8
        bool loop = false;
        float fadeIn = 0;   // seconds
    };

    struct Control;

    // Non-owning handle. Discarding it leaves playback running. An old
    // handle can never affect another sound, even when its slot is reused.
    class Voice
    {
        friend class Mixer;
        std::weak_ptr<Control> m_control;

    public:
        bool active() const;
        void pause(bool paused = true);
        void resume() { pause(false); }
        void stop(float fadeOut = 0);
        void setVolume(float volume, float seconds = 0.005f);
        void setPan(float pan);
        void setPitch(float pitch);
    };

    // Fill the entire span. No blocking, allocation or exceptions. The
    // context must remain valid until the voice ends or the device closes.
    using Generator = void (*)(void*, std::span<Frame>) noexcept;

    class Mixer : private NonCopyable
    {
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        friend class Device;
        void clear();
        Voice stream(std::shared_ptr<const u8> data, size_t size, Playback options);

    public:
        explicit Mixer(size_t voices = 64);
        virtual ~Mixer();

        // One control thread. A full mixer returns an inactive handle.
        Voice play(const Sample& sample, Playback options = {});
        Voice play(Generator generate, void* context, Playback options = {});
        // File playback retains its mapping. The memory overload copies encoded bytes.
        Voice playMusic(ConstMemory encoded, Playback options = {});
        Voice playMusic(const std::string& filename, Playback options = {});
        Voice playMusic(const filesystem::Path& path, const std::string& filename, Playback options = {});
        Voice playMusic(std::shared_ptr<const filesystem::File> file, Playback options = {});

        void setVolume(float volume);
        void setEffectsVolume(float volume);
        void setMusicVolume(float volume);
        void stopAll(float fadeOut = 0);
        void collect(); // reclaim finished sounds on the control thread, also called by play

        // Single consumer. Overwrites output. Never call concurrently with Device playback.
        void render(std::span<Frame> output) noexcept;
    };

    class Device : public Mixer
    {
        struct Output;
        std::unique_ptr<Output> m_output;

    public:
        explicit Device(size_t voices = 64);
        ~Device() override;
#if defined(__EMSCRIPTEN__)
        // Call open from a browser user gesture. Worklet setup is asynchronous.
        struct BrowserStats
        {
            enum State { Closed, Starting, Running, Suspended, Failed };
            State state = Closed;
            unsigned frames = 0;
            unsigned underruns = 0; // output quanta missing PCM
            float queueMs = 0;
            float baseLatencyMs = 0;
            float peak = 0;
        };
        BrowserStats browserStats() const;
        // Pause the browser audio clock without releasing voices. Resume with open().
        void suspend();
#endif
        bool open();
        void close(); // stops the audio callback and releases all voices
    };
}
