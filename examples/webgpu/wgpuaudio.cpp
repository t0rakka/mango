/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/audio/audio.hpp>
#include <emscripten/emscripten.h>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mango;
using namespace mango::audio;

namespace
{
    Device device;
    Voice stream;

    // Two seconds of gently pulsing mono test tone, streamed as PCM WAV.
    Voice testSignal()
    {
        constexpr unsigned count = 2 * sampleRate;
        std::vector<u8> wav(44 + 2 * count);
        auto p = wav.data();
        std::memcpy(p, "RIFF....WAVEfmt ", 16);
        littleEndian::ustore32(p + 4, wav.size() - 8);
        littleEndian::ustore32(p + 16, 16);
        littleEndian::ustore16(p + 20, 1);
        littleEndian::ustore16(p + 22, 1);
        littleEndian::ustore32(p + 24, sampleRate);
        littleEndian::ustore32(p + 28, sampleRate * 2);
        littleEndian::ustore16(p + 32, 2);
        littleEndian::ustore16(p + 34, 16);
        std::memcpy(p + 36, "data", 4);
        littleEndian::ustore32(p + 40, count * 2);
        for (unsigned i = 0; i < count; ++i)
        {
            double phase = i * 6.283185307179586 / sampleRate;
            double amplitude = 1600 - 1200 * std::cos(phase);
            littleEndian::ustore16(p + 44 + 2*i, s16(amplitude * std::sin(330 * phase)));
        }
        return device.playMusic(ConstMemory(p, wav.size()), { .loop = true, .fadeIn = .02f });
    }
}

extern "C"
{
    EMSCRIPTEN_KEEPALIVE int start_audio()
    {
        if (!device.open())
            return 0;
        if (!stream.active())
            stream = testSignal();
        return stream.active();
    }

    EMSCRIPTEN_KEEPALIVE void stop_audio() { device.close(); }
    EMSCRIPTEN_KEEPALIVE void pan_audio(float pan) { stream.setPan(pan); }

    EMSCRIPTEN_KEEPALIVE void effect()
    {
        std::vector<Frame> frames(sampleRate / 5);
        for (size_t i = 0; i < frames.size(); ++i)
        {
            const float t = float(i) / sampleRate;
            float x = .18f * std::exp(-28*t) * std::sin(6.2831853f * (900 - 1600*t) * t);
            frames[i] = { x, x };
        }
        device.play(Sample(std::move(frames)));
    }

    EMSCRIPTEN_KEEPALIVE void report_audio()
    {
        const auto stats = device.browserStats();
        static constexpr const char* names[] = { "Stopped", "Starting", "Running", "Suspended", "Worklet failed" };
        char status[256];
        std::snprintf(status, sizeof(status),
            "%s  ·  %.2f s played  ·  %u underruns\nQueued %.1f ms  ·  Browser base latency %.1f ms",
            names[stats.state], double(stats.frames) / sampleRate, stats.underruns, stats.queueMs, stats.baseLatencyMs);
        EM_ASM({
            document.getElementById('status').textContent = UTF8ToString($0);
            document.querySelector('meter').value = $1;
        }, status, stats.peak);
    }
}
