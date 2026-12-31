#include <mango/audio/audio.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <chrono>

#if defined(__EMSCRIPTEN__)
#include "web_output.hpp"
#elif defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#elif defined(MANGO_AUDIO_ALSA)
#include <alsa/asoundlib.h>
#endif

namespace mango::audio
{
    struct Device::Output
    {
        static constexpr size_t frames = 480;
        using Buffer = std::array<int16_t, frames * 2>;
        Mixer& mixer;
        explicit Output(Mixer& mixer) : mixer(mixer) {}

        void fillPCM(std::span<int16_t> pcm)
        {
            Frame buffer[frames];
            while (!pcm.empty())
            {
                const size_t count = std::min(frames, pcm.size() / 2);
                mixer.render({buffer, count});
                for (size_t i = 0; i < count; ++i)
                {
                    pcm[2*i] = int16_t(buffer[i].left * 32767);
                    pcm[2*i+1] = int16_t(buffer[i].right * 32767);
                }
                pcm = pcm.subspan(2 * count);
            }
        }

#if defined(__EMSCRIPTEN__)
        std::array<Frame, 512> pcm;
        static_assert(sizeof(Frame) == 2 * sizeof(float));

        bool start(int rate)
        {
            return mango_audio_open(this, &mixer, pcm.data(), pcm.size(), rate);
        }

        ~Output() { mango_audio_close(this); }
#elif defined(__APPLE__)
        AudioQueueRef queue = nullptr;
        std::atomic<bool> closing {false};

        bool enqueue(AudioQueueBufferRef buffer)
        {
            fillPCM({static_cast<int16_t*>(buffer->mAudioData), frames * 2});
            buffer->mAudioDataByteSize = sizeof(Buffer);
            return AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr) == noErr;
        }

        static void fill(void* user, AudioQueueRef, AudioQueueBufferRef buffer)
        {
            auto& self = *static_cast<Output*>(user);
            if (!self.closing.load())
                self.enqueue(buffer);
        }

        bool start(int rate)
        {
            AudioStreamBasicDescription fmt {};
            fmt.mSampleRate = rate;
            fmt.mFormatID = kAudioFormatLinearPCM;
            fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
            fmt.mBytesPerPacket = fmt.mBytesPerFrame = 4;
            fmt.mFramesPerPacket = 1;
            fmt.mChannelsPerFrame = 2;
            fmt.mBitsPerChannel = 16;
            if (AudioQueueNewOutput(&fmt, fill, this, nullptr, nullptr, 0, &queue) != noErr)
                return false;
            for (int i = 0; i < 3; ++i)
            {
                AudioQueueBufferRef buffer = nullptr;
                if (AudioQueueAllocateBuffer(queue, sizeof(Buffer), &buffer) != noErr)
                    return false;
                if (!enqueue(buffer))
                    return false;
            }
            return AudioQueueStart(queue, nullptr) == noErr;
        }

        ~Output()
        {
            closing = true;
            if (queue)
                AudioQueueDispose(queue, true);
        }
#elif defined(_WIN32)
        HWAVEOUT wave = nullptr;
        HANDLE ready = nullptr;
        // 20 ms slices keep WinMM ahead of the WASAPI engine period.
        static constexpr size_t block = 960;
        static constexpr int queued = 4;
        std::array<int16_t, block * 2> buffers[queued] {};
        WAVEHDR headers[queued] {};
        std::jthread worker;

        bool start(int rate)
        {
            WAVEFORMATEX fmt {WAVE_FORMAT_PCM, 2, DWORD(rate), DWORD(rate*4), 4, 16, 0};
            // CALLBACK_EVENT requires a manual-reset event.
            ready = CreateEvent(nullptr, TRUE, FALSE, nullptr);
            if (!ready || waveOutOpen(&wave, WAVE_MAPPER, &fmt, DWORD_PTR(ready), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
                return false;
            for (int i = 0; i < queued; ++i)
            {
                auto& h = headers[i];
                h.lpData = reinterpret_cast<char*>(buffers[i].data());
                h.dwBufferLength = DWORD(sizeof(buffers[i]));
                if (waveOutPrepareHeader(wave, &h, sizeof(h)) != MMSYSERR_NOERROR)
                    return false;
            }
            ResetEvent(ready);
            worker = std::jthread([this](std::stop_token stop)
            {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
                auto submit = [this](int i)
                {
                    fillPCM(buffers[i]);
                    return waveOutWrite(wave, &headers[i], sizeof(WAVEHDR)) == MMSYSERR_NOERROR;
                };
                for (int i = 0; i < queued; ++i)
                    if (!submit(i))
                        return;
                int next = 0;
                while (!stop.stop_requested())
                {
                    WaitForSingleObject(ready, 50);
                    ResetEvent(ready);
                    if (stop.stop_requested())
                        break;
                    // Coalesced completions can wrap from the last buffer to zero.
                    while (!stop.stop_requested() && (headers[next].dwFlags & WHDR_DONE))
                    {
                        if (!submit(next))
                            return;
                        next = (next + 1) % queued;
                    }
                }
            });
            return true;
        }

        ~Output()
        {
            if (worker.joinable())
            {
                worker.request_stop();
                SetEvent(ready);
                worker.join();
            }
            if (wave)
            {
                waveOutReset(wave);
                for (auto& h : headers)
                    if (h.dwFlags & WHDR_PREPARED)
                        waveOutUnprepareHeader(wave, &h, sizeof(h));
                waveOutClose(wave);
            }
            if (ready)
                CloseHandle(ready);
        }
#elif defined(MANGO_AUDIO_ALSA)
        snd_pcm_t* pcm = nullptr;
        std::jthread worker;

        bool start(int rate)
        {
            if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0 ||
                snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, 2, rate, 1, 40000) < 0)
                return false;
            worker = std::jthread([this](std::stop_token stop)
            {
                Buffer buffer;
                size_t offset = frames;
                while (!stop.stop_requested())
                {
                    if (offset == frames)
                    {
                        fillPCM(buffer);
                        offset = 0;
                    }
                    auto n = snd_pcm_writei(pcm, buffer.data()+2*offset, frames-offset);
                    if (n > 0)
                        offset += size_t(n);
                    else if (n == -EAGAIN || n == 0)
                        snd_pcm_wait(pcm, 20);
                    else if (snd_pcm_recover(pcm, int(n), 1) < 0)
                        break;
                }
            });
            return true;
        }

        ~Output()
        {
            if (worker.joinable())
            {
                worker.request_stop();
                worker.join();
            }
            if (pcm)
            {
                snd_pcm_drop(pcm);
                snd_pcm_close(pcm);
            }
        }
#else
        bool start(int) { return false; }
#endif
    };

    Device::Device(size_t voices) : Mixer(voices) {}
    Device::~Device() = default;

    bool Device::open()
    {
        if (m_output)
#if defined(__EMSCRIPTEN__)
            return m_output->start(sampleRate);
#else
            return true;
#endif
        auto output = std::make_unique<Output>(*this);
        if (!output->start(sampleRate))
            return false;
        m_output = std::move(output);
        return true;
    }

#if defined(__EMSCRIPTEN__)
    void Device::suspend()
    {
        if (m_output)
            mango_audio_suspend(m_output.get());
    }

    Device::BrowserStats Device::browserStats() const
    {
        if (!m_output)
            return {};
        unsigned counts[3];
        float values[3];
        mango_audio_stats(m_output.get(), counts, values);
        return { BrowserStats::State(counts[0]), counts[1], counts[2], values[0], values[1], values[2] };
    }
#endif

    void Device::close()
    {
        m_output.reset();
        clear();
    }
}
