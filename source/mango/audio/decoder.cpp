#include "decoder.hpp"
#include <mango/filesystem/file.hpp>
#include <algorithm>
#include <cmath>
#include <climits>
#include <cstring>
#include <mango/core/exception.hpp>

#define DR_MP3_NO_STDIO
#define DR_MP3_IMPLEMENTATION
#include "../../external/audio/dr_mp3.h"
#define DR_WAV_NO_STDIO
#define DR_WAV_IMPLEMENTATION
#include "../../external/audio/dr_wav.h"
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "../../external/audio/stb_vorbis.c"

namespace mango::audio
{
    struct Decoder::State
    {
        drwav wav {};
        drmp3 mp3 {};
        stb_vorbis* ogg = nullptr;
        bool wave = false, mpeg = false;
        unsigned channels = 0, rate = 0;
        float pcm[4096];
        int offset = 0, frames = 0;
        Frame a, b;
        double phase = 0;
        bool ready = false, last = false, ended = false;

        ~State()
        {
            if (ogg) stb_vorbis_close(ogg);
            if (wave) drwav_uninit(&wav);
            if (mpeg) drmp3_uninit(&mp3);
        }

        bool open(ConstMemory memory)
        {
            const auto* data = memory.address;
            const auto size = memory.size;
            if (!data || size < 4)
                return false;
            if (!std::memcmp(data, "OggS", 4))
            {
                if (size > INT_MAX)
                    return false;
                ogg = stb_vorbis_open_memory(data, int(size), nullptr, nullptr);
                if (!ogg)
                    return false;
                const auto info = stb_vorbis_get_info(ogg);
                channels = info.channels;
                rate = info.sample_rate;
            }
            else if ((wave = drwav_init_memory(&wav, data, size_t(size), nullptr) != 0))
            {
                channels = wav.channels;
                rate = wav.sampleRate;
            }
            else if ((mpeg = drmp3_init_memory(&mp3, data, size_t(size), nullptr) != 0))
            {
                channels = mp3.channels;
                rate = mp3.sampleRate;
            }
            return channels && channels <= 2 && rate >= 1000 && rate <= 384000;
        }

        bool next(Frame& value)
        {
            if (offset >= frames)
            {
                const int count = int(std::size(pcm) / channels);
                if (ogg)
                    frames = stb_vorbis_get_samples_float_interleaved(ogg, channels, pcm, int(std::size(pcm)));
                else if (wave)
                    frames = int(drwav_read_pcm_frames_f32(&wav, count, pcm));
                else
                    frames = int(drmp3_read_pcm_frames_f32(&mp3, count, pcm));
                offset = 0;
                if (frames <= 0)
                    return false;
            }
            const auto* p = pcm + offset++ * channels;
            auto normalized = [](float x) { return std::isfinite(x) ? std::clamp(x, -1.f, 1.f) : 0.f; };
            value = { normalized(p[0]), normalized(p[channels == 1 ? 0 : 1]) };
            return true;
        }
    };

    Decoder::Decoder(ConstMemory data) : state(std::make_unique<State>())
    {
        if (!state->open(data))
            MANGO_EXCEPTION("[audio] Invalid or unsupported audio stream.");
    }

    Decoder::~Decoder() = default;

    size_t Decoder::read(std::span<Frame> output)
    {
        auto& s = *state;
        if (!s.ready)
        {
            if (!s.next(s.a))
                return 0;
            s.last = !s.next(s.b);
            s.ready = true;
        }
        size_t n = 0;
        while (n < output.size() && !s.ended)
        {
            const float t = float(s.phase / sampleRate);
            output[n++] = s.last ? s.a : Frame { std::lerp(s.a.left, s.b.left, t),
                                               std::lerp(s.a.right, s.b.right, t) };
            s.phase += s.rate;
            while (s.phase >= sampleRate)
            {
                s.phase -= sampleRate;
                if (s.last)
                {
                    s.ended = true;
                    break;
                }
                s.a = s.b;
                s.last = !s.next(s.b);
            }
        }
        return n;
    }

    Sample::Sample(ConstMemory encoded)
    {
        Decoder decoder(encoded);
        auto pcm = std::make_shared<std::vector<Frame>>();
        Frame block[1024];
        while (const size_t n = decoder.read(block))
            pcm->insert(pcm->end(), block, block + n);
        if (pcm->empty())
            MANGO_EXCEPTION("[audio] Empty sample.");
        m_frames = std::move(pcm);
    }

    Sample::Sample(const std::string& filename)
        : Sample(filesystem::File(filename))
    {
    }

    Sample::Sample(const filesystem::Path& path, const std::string& filename)
        : Sample(filesystem::File(path, filename))
    {
    }

    Sample::Sample(std::vector<Frame> pcm)
        : m_frames(std::make_shared<const std::vector<Frame>>(std::move(pcm)))
    {
    }
}
