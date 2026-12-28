/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/audio/audio.hpp>
#include <chrono>
#include <cstdio>
#include <thread>

int main(int argc, char** argv)
{
    using namespace mango::audio;
    if (argc != 2)
    {
        std::puts("Usage: audio_play <file.wav|file.mp3|file.ogg>");
        return 1;
    }

    try
    {
        Device device;
        if (!device.open())
        {
            std::puts("No playback device.");
            return 1;
        }
        Voice music = device.playMusic(argv[1], { .volume = 0.6f, .fadeIn = 0.02f });
        while (music.active())
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        // Let the platform's queued buffers reach the speakers.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    catch (const std::exception& e)
    {
        std::puts(e.what());
        return 1;
    }
    return 0;
}
