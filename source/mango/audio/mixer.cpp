/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "decoder.hpp"
#include <mango/core/exception.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

namespace mango::audio
{
    namespace
    {
        float limit(float x, float lo, float hi)
        {
            return std::isfinite(x) ? std::clamp(x, lo, hi) : 0.f;
        }

        unsigned duration(float seconds)
        {
            return unsigned(limit(seconds, 0, 3600) * sampleRate);
        }

        constexpr size_t mixFrames = 256;

        struct Ramp
        {
            float value = 1, target = 1, step = 0;
            unsigned left = 0;

            void set(float gain, unsigned frames)
            {
                if (frames && gain == target)
                    return;
                target = gain;
                left = frames;
                if (frames)
                    step = (gain - value) / frames;
                else
                    value = gain;
            }

            float next()
            {
                if (left)
                    value = --left ? value + step : target;
                return value;
            }
        };

        // Single producer, single consumer. Unsigned subtraction also works
        // across counter wrap because the ring size divides 2^32.
        struct Stream
        {
            static constexpr u32 capacity = 32768;
            std::array<Frame, capacity> pcm;
            std::atomic<u32> head {0}, tail {0};
            std::atomic<bool> finished {false}, cancelled {false};
            std::shared_ptr<const u8> data;
            size_t size;
            bool loop, any = false;
            std::unique_ptr<Decoder> decoder;
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
            std::jthread worker; // joins before the decoder and ring are destroyed
#endif

            Stream(std::shared_ptr<const u8> bytes, size_t length, bool repeat)
                : data(std::move(bytes)), size(length), loop(repeat)
                , decoder(std::make_unique<Decoder>(ConstMemory(data.get(), size)))
            {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
                worker = std::jthread([this](std::stop_token stop)
                {
                    while (!stop.stop_requested() && !cancelled.load(std::memory_order_relaxed) && !finished)
                    {
                        if (!refill())
                            std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    }
                });
#endif
            }

            bool refill() noexcept
            {
                const u32 write = head.load(std::memory_order_relaxed);
                const u32 free = capacity - (write - tail.load(std::memory_order_acquire));
                if (!free)
                    return false;
                const u32 pos = write % capacity;
                try
                {
                    for (;;)
                    {
                        const size_t n = decoder->read({pcm.data() + pos, std::min({free, capacity - pos, 2048u})});
                        if (n)
                        {
                            any = true;
                            head.store(write + u32(n), std::memory_order_release);
                            return true;
                        }
                        if (!loop || !any)
                            break;
                        decoder = std::make_unique<Decoder>(ConstMemory(data.get(), size));
                        any = false;
                    }
                }
                catch (const std::exception&)
                {
                    // Drain already decoded frames on a failed loop restart.
                }
                finished.store(true, std::memory_order_release);
                return true;
            }
        };
    }

    struct Control
    {
        std::atomic<bool> active {true}, paused {false};
        std::atomic<float> volume {1}, pan {0}, pitch {1};
        std::atomic<unsigned> ramp {240};
        std::atomic<int> stop {-1};
    };

    bool Voice::active() const
    {
        auto c = m_control.lock();
        return c && c->active.load();
    }

    void Voice::pause(bool paused)
    {
        if (auto c = m_control.lock())
            c->paused = paused;
    }

    void Voice::stop(float fadeOut)
    {
        if (auto c = m_control.lock())
            c->stop = int(duration(fadeOut));
    }

    void Voice::setVolume(float volume, float seconds)
    {
        if (auto c = m_control.lock())
        {
            c->ramp = duration(seconds);
            c->volume = limit(volume, 0, 4);
        }
    }

    void Voice::setPan(float pan)
    {
        if (auto c = m_control.lock())
            c->pan = limit(pan, -1, 1);
    }

    void Voice::setPitch(float pitch)
    {
        if (auto c = m_control.lock())
            c->pitch = std::clamp(std::isfinite(pitch) ? pitch : 1.f, .125f, 8.f);
    }

    struct Track
    {
        std::shared_ptr<Control> control = std::make_shared<Control>();
        std::shared_ptr<const std::vector<Frame>> sample;
        std::unique_ptr<Stream> stream;
        Generator generate = nullptr;
        void* context = nullptr;
        bool loop = false;
        double position = 0;
        Ramp gain, balance, envelope;

        explicit Track(Playback options)
        {
            loop = options.loop;
            gain.value = gain.target = control->volume = limit(options.volume, 0, 4);
            balance.value = balance.target = control->pan = limit(options.pan, -1, 1);
            control->pitch = std::isfinite(options.pitch) ? std::clamp(options.pitch, .125f, 8.f) : 1.f;
            envelope.value = envelope.target = 0;
            envelope.set(1, duration(options.fadeIn));
        }

        bool mix(std::span<Frame> out, const float* bus)
        {
            const int stop = control->stop.load();
            if (control->paused.load())
                return stop < 0;
            if (stop == 0)
                return false;
            if (stop > 0)
                envelope.set(0, unsigned(stop));
            gain.set(control->volume.load(), control->ramp.load());
            balance.set(control->pan.load(), 240);
            const float pitch = control->pitch.load();

            Frame generated[mixFrames];
            if (generate)
                generate(context, {generated, out.size()});

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
            // The browser main thread supplies the worklet. Decode only enough
            // for this mix span, including the interpolation lookahead.
            if (stream)
            {
                const u32 need = u32(position + out.size() * pitch) + 2;
                while (!stream->finished && stream->head - stream->tail < need && stream->refill())
                {
                }
            }
#endif
            const bool final = stream && stream->finished.load(std::memory_order_acquire);
            const u32 read = stream ? stream->tail.load(std::memory_order_relaxed) : 0;
            const size_t count = stream ? stream->head.load(std::memory_order_acquire) - read :
                                 sample ? sample->size() : out.size();
            auto at = [&](size_t i)
            {
                return stream ? stream->pcm[(read + i) % Stream::capacity] : (*sample)[i];
            };
            for (size_t i = 0; i < out.size(); ++i)
            {
                Frame f;
                if (generate)
                    f = generated[i];
                else
                {
                    const size_t index = size_t(position);
                    if (index >= count || (stream && !final && index + 1 == count))
                    {
                        // Underrun: preserve the fractional cursor, never wait for I/O.
                        if (stream && !final && stop < 0)
                            break;
                        return false;
                    }
                    const auto a = at(index);
                    const auto b = index + 1 < count ? at(index + 1) : sample && loop ? at(0) : a;
                    f = {std::lerp(a.left, b.left, float(position - index)),
                         std::lerp(a.right, b.right, float(position - index))};
                    position += pitch;
                    if (sample && loop && position >= count)
                        position = std::fmod(position, double(count));
                }

                const float amplitude = gain.next() * envelope.next() * bus[i];
                const float pan = balance.next();
                out[i].left += f.left * amplitude * std::min(1.f, 1 - pan);
                out[i].right += f.right * amplitude * std::min(1.f, 1 + pan);
                if (stop >= 0 && !envelope.left)
                    return false;
            }
            if (stream)
            {
                if (final && position >= count)
                    return false;
                const u32 consumed = u32(std::min(position, double(count)));
                position -= consumed;
                stream->tail.store(read + consumed, std::memory_order_release);
            }
            return !sample || loop || position < count;
        }
    };

    struct Mixer::Impl
    {
        // Only the control thread owns/destroys tracks. The renderer returns
        // a slot with a release store after its very last use of the pointer.
        struct Slot
        {
            std::unique_ptr<Track> owner;
            std::atomic<Track*> published {nullptr};
        };
        std::vector<Slot> slots;
        std::atomic<float> master {1}, effects {1}, music {1};
        bool started = false;
        Ramp masterGain, effectsGain, musicGain;

        explicit Impl(size_t count) : slots(count) {}

        std::weak_ptr<Control> publish(std::unique_ptr<Track> track)
        {
            for (auto& slot : slots)
            {
                if (!slot.owner)
                {
                    slot.owner = std::move(track);
                    slot.published.store(slot.owner.get(), std::memory_order_release);
                    return slot.owner->control;
                }
            }
            return {};
        }
    };

    Mixer::Mixer(size_t voices) : m_impl(std::make_unique<Impl>(voices)) {}
    Mixer::~Mixer() = default;

    Voice Mixer::play(const Sample& sample, Playback options)
    {
        collect();
        Voice voice;
        if (!sample.frames().empty())
        {
            auto track = std::make_unique<Track>(options);
            track->sample = sample.m_frames;
            voice.m_control = m_impl->publish(std::move(track));
        }
        return voice;
    }

    Voice Mixer::play(Generator generate, void* context, Playback options)
    {
        collect();
        Voice voice;
        if (generate)
        {
            auto track = std::make_unique<Track>(options);
            track->generate = generate;
            track->context = context;
            voice.m_control = m_impl->publish(std::move(track));
        }
        return voice;
    }

    Voice Mixer::playMusic(ConstMemory encoded, Playback options)
    {
        if (!encoded.size || !encoded.address)
            MANGO_EXCEPTION("[audio] Empty music stream.");
        auto bytes = std::make_shared<std::vector<u8>>(encoded.address, encoded.address + encoded.size);
        return stream({bytes, bytes->data()}, bytes->size(), options);
    }

    Voice Mixer::playMusic(const std::string& filename, Playback options)
    {
        return playMusic(std::make_shared<filesystem::File>(filename), options);
    }

    Voice Mixer::playMusic(const filesystem::Path& path, const std::string& filename, Playback options)
    {
        return playMusic(std::make_shared<filesystem::File>(path, filename), options);
    }

    Voice Mixer::playMusic(std::shared_ptr<const filesystem::File> file, Playback options)
    {
        if (!file || file->size() > SIZE_MAX)
            MANGO_EXCEPTION("[audio] Invalid music file.");
        return stream({file, file->data()}, size_t(file->size()), options);
    }

    Voice Mixer::stream(std::shared_ptr<const u8> data, size_t size, Playback options)
    {
        collect();
        Voice voice;
        if (std::all_of(m_impl->slots.begin(), m_impl->slots.end(), [](const auto& slot) { return bool(slot.owner); }))
            return voice;
        auto track = std::make_unique<Track>(options);
        track->stream = std::make_unique<Stream>(std::move(data), size, options.loop);
        voice.m_control = m_impl->publish(std::move(track));
        return voice;
    }

    void Mixer::setVolume(float volume) { m_impl->master = limit(volume, 0, 4); }
    void Mixer::setEffectsVolume(float volume) { m_impl->effects = limit(volume, 0, 4); }
    void Mixer::setMusicVolume(float volume) { m_impl->music = limit(volume, 0, 4); }

    void Mixer::stopAll(float seconds)
    {
        for (auto& slot : m_impl->slots)
            if (slot.owner)
                slot.owner->control->stop = int(duration(seconds));
    }

    void Mixer::collect()
    {
        for (auto& slot : m_impl->slots)
            if (slot.owner && !slot.published.load(std::memory_order_acquire))
                slot.owner.reset();
    }

    void Mixer::clear()
    {
        m_impl->started = false;
        for (auto& slot : m_impl->slots)
        {
            slot.published = nullptr;
            slot.owner.reset();
        }
    }

    void Mixer::render(std::span<Frame> output) noexcept
    {
        auto& m = *m_impl;
        while (!output.empty())
        {
            float effects[mixFrames], music[mixFrames];
            auto block = output.first(std::min(output.size(), std::size(effects)));
            std::fill(block.begin(), block.end(), Frame {});
            const unsigned ramp = m.started ? 240 : 0;
            m.started = true;
            m.masterGain.set(m.master.load(), ramp);
            m.effectsGain.set(m.effects.load(), ramp);
            m.musicGain.set(m.music.load(), ramp);
            for (size_t i = 0; i < block.size(); ++i)
            {
                const float master = m.masterGain.next();
                music[i] = m.musicGain.next() * master;
                effects[i] = m.effectsGain.next() * master;
            }
            for (auto& slot : m.slots)
            {
                auto* t = slot.published.load(std::memory_order_acquire);
                if (t && !t->mix(block, t->stream ? music : effects))
                {
                    if (t->stream)
                        t->stream->cancelled = true;
                    t->control->active = false;
                    slot.published.store(nullptr, std::memory_order_release);
                }
            }
            for (auto& f : block)
            {
                f.left = limit(f.left, -1, 1);
                f.right = limit(f.right, -1, 1);
            }
            output = output.subspan(block.size());
        }
    }
}
