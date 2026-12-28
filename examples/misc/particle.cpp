/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/memory.hpp>
#include <mango/core/timer.hpp>
#include <mango/math/vector.hpp>
#include <cstdio>
#include <random>

using namespace mango;
using namespace mango::math;

namespace
{
    constexpr size_t count = 1'000'000;
    constexpr int frames = 60;
    constexpr size_t lanes = float32x4::VectorSize;
    constexpr size_t groups = count / lanes;
    static_assert(count % lanes == 0);

    // Only the first layout interleaves these cold fields with the hot data.
    struct Appearance
    {
        u32 color;
        float radius;
        float rotation;
    };

    struct Particle
    {
        float32x4 position;
        float32x4 velocity;
        Appearance appearance;
    };

    struct ArrayOfStructures
    {
        AlignedStorage<Particle> particles { count };

        void update()
        {
            for (auto& p : particles)
                p.position += p.velocity;
        }
    };

    struct SeparateVectors
    {
        AlignedStorage<float32x4> positions { count };
        AlignedStorage<float32x4> velocities { count };

        void update()
        {
            for (size_t i = 0; i < count; ++i)
                positions[i] += velocities[i];
        }
    };

    // Each SIMD lane holds the same coordinate of a different particle.
    // Control the low address bits so both experiments use the same loop
    // and differ only in where the six streams begin.
    constexpr size_t spacing = 128 / sizeof(float32x4);

    struct Axis
    {
        AlignedStorage<float32x4> storage { groups + 5 * spacing, 4096 };
        float32x4* data;

        explicit Axis(size_t offset)
            : data(storage.data() + offset)
        {
        }
    };

    struct SeparateAxes
    {
        Axis x, y, z, vx, vy, vz;

        explicit SeparateAxes(size_t step)
            : x(0), y(step), z(2 * step), vx(3 * step), vy(4 * step), vz(5 * step)
        {
        }

        void update()
        {
            for (size_t i = 0; i < groups; ++i)
            {
                x.data[i] += vx.data[i];
                y.data[i] += vy.data[i];
                z.data[i] += vz.data[i];
            }
        }
    };

    struct PackedAxes
    {
        // Keep the three SIMD vectors for each group of four particles together.
        using XYZ = Vector<float32x4, 3>;
        AlignedStorage<XYZ> positions { groups };
        AlignedStorage<XYZ> velocities { groups };

        void update()
        {
            for (size_t i = 0; i < groups; ++i)
            {
                positions[i].x += velocities[i].x;
                positions[i].y += velocities[i].y;
                positions[i].z += velocities[i].z;
            }
        }
    };

    template <typename Scene>
    u64 measure(Scene& scene)
    {
        const u64 start = Time::ns();
        scene.update();
        return Time::ns() - start;
    }

    void report(const char* layout, u64 ns)
    {
        const double ms = ns / 1e6;
        std::printf("%-42s %10.2f %10.3f %10.0f\n", layout, ms, ms / frames, frames * 1000 / ms);
    }
}

int main()
{
    ArrayOfStructures aos;
    SeparateVectors vectors;
    SeparateAxes aligned(0);
    SeparateAxes staggered(spacing);
    PackedAxes packed;

    // Give every layout identical inputs. Separate layouts omit unused appearance data.
    std::mt19937 random(42);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (size_t i = 0; i < count; ++i)
    {
        const size_t group = i / lanes;
        const size_t lane = i % lanes;
        auto& p = aos.particles[i];
        p.position = float32x4(dist(random), dist(random), dist(random), 1.0f);
        p.velocity = float32x4(dist(random), dist(random), dist(random), 0.0f);
        vectors.positions[i] = p.position;
        vectors.velocities[i] = p.velocity;

        for (auto* axes : { &aligned, &staggered })
        {
            axes->x.data[group][lane] = p.position.x;
            axes->y.data[group][lane] = p.position.y;
            axes->z.data[group][lane] = p.position.z;
            axes->vx.data[group][lane] = p.velocity.x;
            axes->vy.data[group][lane] = p.velocity.y;
            axes->vz.data[group][lane] = p.velocity.z;
        }
        auto& pos = packed.positions[group];
        auto& vel = packed.velocities[group];
        pos.x[lane] = p.position.x;
        pos.y[lane] = p.position.y;
        pos.z[lane] = p.position.z;
        vel.x[lane] = p.velocity.x;
        vel.y[lane] = p.velocity.y;
        vel.z[lane] = p.velocity.z;
    }

    u64 t1 = 0, t2 = 0, t3 = 0, t3b = 0, t4 = 0;
    for (int frame = 0; frame < frames; ++frame)
    {
        t1 += measure(aos);
        t2 += measure(vectors);
        t3 += measure(aligned);
        t3b += measure(staggered);
        t4 += measure(packed);
    }

    // Consume every updated position outside the timed region.
    for (size_t i = 0; i < count; ++i)
    {
        const auto& p = aos.particles[i].position;
        const auto& v = vectors.positions[i];
        const size_t group = i / lanes;
        const size_t lane = i % lanes;
        const auto& q = packed.positions[group];
        auto matches = [&](const SeparateAxes& axes)
        {
            return p.x == axes.x.data[group][lane] && p.y == axes.y.data[group][lane]
                && p.z == axes.z.data[group][lane];
        };
        if (p.x != v.x || p.y != v.y || p.z != v.z || !matches(aligned) || !matches(staggered)
            || p.x != q.x[lane] || p.y != q.y[lane] || p.z != q.z[lane])
        {
            std::fprintf(stderr, "Position mismatch at particle %zu\n", i);
            return 1;
        }
    }

    std::printf("Particle update: %zu particles x %d frames, single CPU thread\n", count, frames);
    std::printf("Timing position += velocity only (no rendering)\n\n");
    std::printf("%-42s %10s %10s %10s\n", "Memory layout", "Total ms", "ms/frame", "Frames/s");
    report("1   AoS: position, velocity, appearance", t1);
    report("2   SoA: separate XYZW vectors", t2);
    report("3a  SoA: six XYZ arrays, aligned starts", t3);
    report("3b  SoA: six XYZ arrays, staggered starts", t3b);
    report("4   Packed XYZ: four particles per group", t4);
    std::printf("\n3a and 3b use the same SIMD loop over X, Y, Z and their velocities.\n"
                "3a starts all six arrays on 4 KiB boundaries. 3b offsets each successive\n"
                "array by 128 bytes to test sensitivity to matching address bits.\n"
                "All five layouts produced identical XYZ positions.\n");
}
