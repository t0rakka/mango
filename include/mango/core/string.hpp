/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <system_error>
#include <mango/core/configure.hpp>
#include <mango/core/external/fast_float/fast_float.h>

namespace mango
{

    // Unicode conversions (UTF-8 decoder DFA by Bjoern Hoehrmann, 2008-2010;
    // see http://bjoern.hoehrmann.de/utf-8/decoder/dfa/ ).
    bool is_utf8(std::string_view s);
    bool is_utf8(const std::string& s);

    std::u32string utf32_from_utf8(std::string_view str);
    std::u32string utf32_from_utf8(const std::string& str);
    // Clears dest and reuses its capacity.
    void utf32_from_utf8(std::u32string& dest, std::string_view str);

    std::u16string utf16_from_utf8(std::string_view str);
    std::u16string utf16_from_utf8(const std::string& str);
    std::string utf8_from_utf16(const std::u16string& str);
    std::string utf8_from_utf32(const std::u32string& str);

    // microsoft specific unicode conversions
    std::string u16_toBytes(const std::wstring& source);
    std::wstring u16_fromBytes(const std::string& source);

    // string utilities
    std::string toLower(std::string_view s) noexcept;
    std::string toUpper(std::string_view s) noexcept;
    std::string removePrefix(std::string_view s, std::string_view prefix) noexcept;
    bool isPrefix(std::string_view s, std::string_view prefix) noexcept;
    bool isMatch(std::string_view s, std::string_view pattern) noexcept;
    void replace(std::string& s, std::string_view from, std::string_view to) noexcept;
    std::vector<std::string> split(const std::string& s, char delimiter) noexcept;
    std::vector<std::string> split(const std::string& s, const char* delimiter) noexcept;
    std::vector<std::string> split(const std::string& s, const std::string& delimiter) noexcept;
    std::vector<std::string_view> split(std::string_view s, std::string_view delimiter) noexcept;
    const u8* memchr(const u8* p, u8 value, size_t count) noexcept;
    size_t stringLength(const char* s, size_t maxlen) noexcept;
    int parseInt(std::string_view str) noexcept;
    bool tryParseInt(std::string_view str, int& value) noexcept;
    bool parseSize2D(std::string_view str, int& width, int& height) noexcept;

    // Accept a numeric prefix. Use tryParseFloat to require the entire token.
    inline float parseFloat(std::string_view str) noexcept
    {
        float value = 0.0f;
        fast_float::from_chars(str.data(), str.data() + str.size(), value);
        return value;
    }

    inline bool tryParseFloat(std::string_view str, float& value) noexcept
    {
        if (str.empty())
        {
            return false;
        }

        const auto result = fast_float::from_chars(str.data(), str.data() + str.size(), value);
        return result.ec == std::errc() && result.ptr == str.data() + str.size();
    }

} // namespace mango
