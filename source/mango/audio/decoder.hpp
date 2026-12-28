#pragma once

#include <mango/audio/audio.hpp>

namespace mango::audio
{
    class Decoder
    {
        struct State;
        std::unique_ptr<State> state;

    public:
        explicit Decoder(ConstMemory data);
        ~Decoder();
        size_t read(std::span<Frame> output);
    };
}
