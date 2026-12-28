/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"
#include <mango/audio/audio.hpp>
#include <array>
#include <chrono>
#include <thread>

namespace
{
    using namespace mango;
    using namespace mango::audio;

    // Stereo, signed 16-bit, 24 kHz. Two frames become four at mix rate.
    constexpr u8 wav[] = {
        'R','I','F','F',44,0,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,2,0,192,93,0,0,0,119,1,0,4,0,16,0,
        'd','a','t','a',8,0,0,0,0,64,0,192,0,32,0,224
    };

    bool decode()
    {
        Sample sample(ConstMemory(wav, sizeof(wav)));
        auto frames = sample.frames();
        CORE_CHECK(frames.size() == 4);
        CORE_CHECK(frames[0].left == .5f && frames[0].right == -.5f);
        CORE_CHECK(frames[1].left == .375f && frames[1].right == -.375f);
        CORE_CHECK(frames[3].left == .25f && frames[3].right == -.25f);
        try
        {
            Sample invalid(ConstMemory(wav, 3));
            return false;
        }
        catch (const std::exception&) {}
        return true;
    }

    bool voices()
    {
        Mixer mixer(1);
        Frame out[2];
        Voice first = mixer.play(Sample(ConstMemory(wav, sizeof(wav))), { .pan = -1, .pitch = 2 });
        CORE_CHECK(first.active());
        CORE_CHECK(!mixer.play(Sample(ConstMemory(wav, sizeof(wav)))).active());
        first.pause();
        mixer.render(out);
        CORE_CHECK(out[0].left == 0 && first.active());
        first.resume();
        mixer.render(out);
        CORE_CHECK(out[0].left == .5f && out[1].left == .25f && out[0].right == 0);
        CORE_CHECK(!first.active());
        auto second = mixer.play(Sample(ConstMemory(wav, sizeof(wav))), { .pan = 1, .loop = true });
        first.stop();
        second.setPitch(.5f);
        mixer.render(out);
        CORE_CHECK(second.active() && out[0].left == 0 && out[1].right == -.4375f);
        second.setVolume(.5f, 0);
        second.setPan(0);
        std::array<Frame, 512> block;
        mixer.render(block);
        CORE_CHECK(block[504].left == .1875f && block[504].right == -.1875f);
        second.stop(.005f);
        mixer.render(block);
        CORE_CHECK(!second.active() && block[0].left > 0 && block.back().left == 0);
        return true;
    }

    bool synthesis()
    {
        Mixer mixer;
        auto fill = [](void*, std::span<Frame> out) noexcept
        {
            for (auto& f : out)
                f = { .75f, -.75f };
        };
        std::array<Frame, 513> block;
        Mixer muted;
        muted.setVolume(0);
        muted.play(fill, nullptr);
        muted.render(block);
        CORE_CHECK(block.front().left == 0 && block.front().right == 0);
        for (int i = 0; i < 64; ++i)
            CORE_CHECK(mixer.play(fill, nullptr).active());
        CORE_CHECK(!mixer.play(fill, nullptr).active());
        mixer.render(block);
        CORE_CHECK(block.back().left == 1 && block.back().right == -1);
        mixer.stopAll();
        mixer.render(block);
        CORE_CHECK(block[0].left == 0 && block[0].right == 0);
        mixer.setVolume(.5f);
        mixer.setEffectsVolume(.5f);
        mixer.play(fill, nullptr);
        mixer.render(block);
        CORE_CHECK(block.back().left == .1875f && block.back().right == -.1875f);
        return true;
    }

    bool ringWrap()
    {
        // More than two ring lengths. Every frame is nonzero so an underrun
        // can be distinguished from dropped or reordered PCM.
        std::vector<u8> bytes(wav, wav + 44);
        for (unsigned i = 0; i < 40001; ++i)
            bytes.insert(bytes.end(), {0, u8(1 + i % 100), 0, u8(110 - i % 100)});
        for (unsigned i = 0; i < 4; ++i)
        {
            bytes[4+i] = u8((bytes.size() - 8) >> (8*i));
            bytes[40+i] = u8((bytes.size() - 44) >> (8*i));
        }
        Mixer mixer;
        ConstMemory data(bytes.data(), bytes.size());
        Sample reference(data);
        auto voice = mixer.playMusic(data);
        bytes.clear();
        bytes.shrink_to_fit();
        size_t index = 0;
        Frame block[513];
        for (int i = 0; i < 2000 && voice.active(); ++i)
        {
            mixer.render(block);
            for (auto f : block)
            {
                if (f.left == 0 && f.right == 0)
                    continue;
                CORE_CHECK(index < reference.frames().size());
                auto expected = reference.frames()[index++];
                CORE_CHECK(f.left == expected.left && f.right == expected.right);
            }
            if (!block[0].left)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CORE_CHECK(index == 80002 && !voice.active());
        return true;
    }

    bool streaming()
    {
        Mixer mixer(1);
        for (bool loop : {false, true})
        {
            auto voice = mixer.playMusic(ConstMemory(wav, sizeof(wav)), { .loop = loop });
            Frame out[4];
            unsigned heard = 0;
            for (int i = 0; i < 1000 && voice.active() && heard < 12; ++i)
            {
                mixer.render(out);
                for (auto frame : out)
                {
                    if (frame.left != 0)
                    {
                        CORE_CHECK(frame.left == -frame.right);
                        ++heard;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CORE_CHECK(loop ? heard >= 12 : heard == 4);
            CORE_CHECK(voice.active() == loop);
            voice.pause();
            voice.stop();
            mixer.render(out);
            mixer.collect();
            CORE_CHECK(!voice.active());
        }
        return true;
    }
}

int main(int argc, char** argv)
{
    const mango::test::Case cases[] = {
        { "WAV decode and resampling", decode },
        { "voice lifetime, controls and fades", voices },
        { "64 voices, buses and clipping", synthesis },
        { "streaming ring wrap and input lifetime", ringWrap },
        { "streaming, looping and retirement", streaming }
    };
    return mango::test::run_cases("audio_test", cases, std::size(cases), argc, argv);
}
