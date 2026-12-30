/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <cmath>
#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include <mango/core/core.hpp>
#include <mango/font/renderer.hpp>

namespace font_demo
{
    using namespace mango;
    using namespace mango::font;
    using math::float32x4;

    struct Sample
    {
        TextRenderer& m_renderer;
        float contentScale = 1;
        Font m_body;
        Font m_hud;

        float m_fontPixelHeight = 32.0f;

        static constexpr size_t kFrameTimeHistory = 60;

        static constexpr std::array<float, 5> kUIScales { 1.0f, 1.25f, 1.50f, 1.75f, 2.0f };
        size_t m_uiScaleIndex = 0;

        float previewScale() const { return kUIScales[m_uiScaleIndex]; }
        float layout(float v) const { return v * contentScale; }
        float ui(float v) const { return v * contentScale * previewScale(); }

        void cycleUiScale()
        {
            m_uiScaleIndex = (m_uiScaleIndex + 1) % kUIScales.size();
        }

        float m_frameTimeMs = 0.0f;
        float m_queueTimeMs = 0.0f;
        float m_encodeTimeMs = 0.0f;
        std::array<float, kFrameTimeHistory> m_frameTimeHistory {};
        size_t m_frameTimeIndex = 0;
        size_t m_frameTimeCount = 0;
        std::string m_hudLine;

        static constexpr std::string_view m_lines[] =
        {
            "An ancient hero from the waters, from the waves he came while singing.",
            "Ready now I bring my singing, ready now my incantations.",
            "Ilmarinen, smith immortal, forged the wonder-grinder Sampo.",
            "Wainamoinen, old and truthful, sang the birth of ancient wisdom.",
            "Let the dead rest in the darkness, let the living wander light-foot.",
            "Thus began the ancient legends, thus began the old traditions.",
            "Runo after runo he counted, spell on spell he laid in order.",
            "From the forge of the Creator, from the hammer of the Maker.",
            "Never yet was born a singer, never will there be his equal.",
            "Ahti, ruler of the waters, lord of every lake and island.",
        };

        static constexpr const char* kHudFontPath = "data/fonts/NotoSans-Regular.ttf";
        static constexpr const char* kSampleText = "The quick brown fox jumps over the lazy dog.";
        static constexpr const char* kLigatureText = "ff fi fl ffi ffl office affine";

        static constexpr float kHudTop = 4.0f;
        static constexpr float kTestLeft = 8.0f;
        static constexpr float kLigatureLeft = 640.0f;
        static constexpr float kTestTop = 40.0f;
        static constexpr float kBodyTop = 220.0f;
        static constexpr float kCompareSize = 11.0f;
        static constexpr float kRowGap = 1.0f;
        static constexpr float kTitleGap = 1.0f;

        static constexpr std::array<float, 5> kTestSizes { 6.0f, 8.0f, 10.0f, 12.0f, 14.0f };

        struct HintingCompareRow
        {
            FontHinting hinting;
            const char* label;
        };

        // Add rows here when new FontHinting modes are implemented.
        static constexpr std::array<HintingCompareRow, 4> kHintingCompareRows
        {{
            { FontHinting::None, "No hinting: " },
            { FontHinting::Light, "Hinting (light): " },
            { FontHinting::Medium, "Hinting (medium): " },
            { FontHinting::Mono, "Hinting (mono): " },
        }};

        Sample(TextRenderer& renderer, const std::string& path)
            : m_renderer(renderer)
        {
            m_hud = m_renderer.load(kHudFontPath);
            if (!m_hud)
            {
                printLine(Print::Error, "Failed to load HUD font: {}", kHudFontPath);
            }

            m_body = m_renderer.load(path);
            if (!m_body)
            {
                printLine(Print::Error, "Failed to load body font: {}", path);
            }
            else
            {
                m_renderer.setSize(m_body, ui(m_fontPixelHeight));
            }
        }

        TextStyle titleStyle(float pixelHeight) const
        {
            return TextStyle
            {
                .color = float32x4(0.7f, 0.82f, 0.95f, 1.0f),
                .pixelHeight = layout(pixelHeight),
                .hinting = FontHinting::None,
            };
        }

        TextStyle labelStyle(FontHinting hinting = FontHinting::None) const
        {
            return TextStyle
            {
                .color = float32x4(0.55f, 0.65f, 0.78f, 1.0f),
                .pixelHeight = ui(11.0f),
                .hinting = hinting,
            };
        }

        TextStyle sampleStyle(float pixelHeight, FontHinting hinting = FontHinting::None) const
        {
            return TextStyle
            {
                .color = float32x4(0.92f, 0.94f, 0.98f, 1.0f),
                .pixelHeight = ui(pixelHeight),
                .hinting = hinting,
            };
        }

        float rowAdvance(Font font, const TextStyle& a, const TextStyle& b, float gap) const
        {
            return std::max(m_renderer.lineHeight(font, a), m_renderer.lineHeight(font, b)) + ui(gap);
        }

        void advanceRow(TextCursor& cursor, Font font, const TextStyle& a, const TextStyle& b, float gap = kRowGap) const
        {
            cursor.y += rowAdvance(font, a, b, gap);
        }

        void drawAtBaseline(Font font, float x, float baseline_y, std::string_view utf8, const TextStyle& style)
        {
            m_renderer.draw(font, x, baseline_y, utf8, style);
        }

        void drawSizedSampleLine(TextCursor& cursor, float pixelHeight, FontHinting hinting)
        {
            if (!m_hud)
            {
                return;
            }

            const TextStyle tagStyle = labelStyle(hinting);
            const TextStyle textStyle = sampleStyle(pixelHeight, hinting);
            const std::string tag = fmt::format("{:2.0f} px: ", ui(pixelHeight));

            drawAtBaseline(m_hud, cursor.x, cursor.y, tag, tagStyle);
            const float sample_x = cursor.x + m_renderer.textWidth(m_hud, tag, tagStyle);
            drawAtBaseline(m_hud, sample_x, cursor.y, kSampleText, textStyle);
            advanceRow(cursor, m_hud, tagStyle, textStyle);
        }

        void drawHintingCompareLine(TextCursor& cursor, FontHinting hinting, std::string_view label)
        {
            if (!m_hud)
            {
                return;
            }

            // Labels use a fixed style; sample text uses the same pixel height for every mode.
            const TextStyle tagStyle = labelStyle(FontHinting::None);
            const TextStyle textStyle = sampleStyle(kCompareSize, hinting);

            drawAtBaseline(m_hud, cursor.x, cursor.y, label, tagStyle);
            const float sample_x = cursor.x + m_renderer.textWidth(m_hud, label, tagStyle);
            drawAtBaseline(m_hud, sample_x, cursor.y, kSampleText, textStyle);
            advanceRow(cursor, m_hud, tagStyle, textStyle);
        }

        void buildHintingTests()
        {
            if (!m_hud)
            {
                return;
            }

            TextStyle headerStyle = titleStyle(16.0f);

            TextCursor test = m_renderer.cursorTopLeft(m_hud, layout(kTestLeft), layout(kTestTop), headerStyle);
            m_renderer.draw(test, m_hud, "Hinting test font: NotoSans-Regular.ttf", headerStyle);
            advanceRow(test, m_hud, headerStyle, labelStyle(), kTitleGap);

            for (float size : kTestSizes)
            {
                drawSizedSampleLine(test, size, FontHinting::None);
            }

            for (const HintingCompareRow& row : kHintingCompareRows)
            {
                drawHintingCompareLine(test, row.hinting, row.label);
            }

            buildLigatureTests();
        }

        void buildLigatureTests()
        {
            if (!m_hud)
            {
                return;
            }

            TextStyle headerStyle = titleStyle(14.0f);

            TextCursor test = m_renderer.cursorTopLeft(m_hud, layout(kLigatureLeft), layout(kTestTop), headerStyle);
            m_renderer.draw(test, m_hud, "Ligatures: NotoSans-Regular.ttf", headerStyle);

            const TextStyle textStyle = sampleStyle(18.0f, FontHinting::None);
            advanceRow(test, m_hud, headerStyle, textStyle, kTitleGap);
            drawAtBaseline(m_hud, test.x, test.y, kLigatureText, textStyle);
        }

        void buildText()
        {
            m_renderer.beginFrame();

            TextStyle hudStyle { .color = float32x4(0.75f, 0.9f, 1.0f, 1.0f), .pixelHeight = layout(16.0f) };
            TextCursor hud = m_renderer.cursorTopLeft(m_hud, layout(8.0f), layout(kHudTop), hudStyle);
            m_renderer.draw(hud, m_hud, m_hudLine, hudStyle);

            buildHintingTests();

            // Animated body: smooth fractional scale (hinted modes snap to integer ppem).
            TextStyle bodyStyle
            {
                .color = float32x4(1.0f, 1.0f, 1.0f, 1.0f),
                .pixelHeight = m_fontPixelHeight,
                .hinting = FontHinting::None, // smooth fractional scale, do not use hinting
            };
            TextCursor body = m_renderer.cursorTopLeft(m_body, ui(40.0f), ui(kBodyTop), bodyStyle);

            for (auto line : m_lines)
            {
                m_renderer.drawLine(body, m_body, line, bodyStyle);
            }
        }

        void update(double time, double dt, float scale)
        {
            contentScale = scale;
            constexpr float body_min_size = 16.0f;
            constexpr float body_max_size = 128.0f;
            constexpr float cycle_seconds = 18.0f;

            const float phase = float(std::fmod(time, double(cycle_seconds))) / cycle_seconds;
            const float t = 0.5f + 0.5f * std::sin(phase * float(2.0 * 3.14159265358979323846) - float(3.14159265358979323846) * 0.5f);
            m_fontPixelHeight = ui(body_min_size) + t * ui(body_max_size - body_min_size);
            m_renderer.setSize(m_body, m_fontPixelHeight);

            const float frame_ms = float(dt * 1000.0);
            m_frameTimeHistory[m_frameTimeIndex] = frame_ms;
            m_frameTimeIndex = (m_frameTimeIndex + 1) % kFrameTimeHistory;
            m_frameTimeCount = std::min(m_frameTimeCount + 1, kFrameTimeHistory);

            float frame_sum = 0.0f;
            for (size_t i = 0; i < m_frameTimeCount; ++i)
            {
                frame_sum += m_frameTimeHistory[i];
            }
            m_frameTimeMs = frame_sum / float(m_frameTimeCount);

            const float fps = 1000.0f / std::max(m_frameTimeMs, 0.001f);
            m_hudLine = fmt::format("frame: {:6.3f} ms ({:3.0f} fps)  queue: {:5.3f} ms  encode: {:5.3f} ms  content: {:.1f}  preview: {:.1f}",
                m_frameTimeMs, fps, m_queueTimeMs, m_encodeTimeMs, contentScale, previewScale());
        }
    };

} // namespace font_demo
