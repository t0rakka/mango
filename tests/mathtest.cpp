/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <type_traits>
#include <mango/math/math.hpp>
#include <mango/core/system.hpp>

using namespace mango;
using namespace mango::math;

static int g_count_failed = 0;

// ----------------------------------------------------------------------
// permutations
// ----------------------------------------------------------------------

/*

    vector * vector
    vector * shuffle_accessor (vector)
    vector * scalar_accesor (scalar)
    vector * scalar

    shuffle_accessor * vector
    shuffle_accessor * shuffle_accessor (vector)
    shuffle_accessor * scalar_accesor (scalar)
    shuffle_accessor * scalar

    scalar_accesor * vector
    scalar_accesor * shuffle_accessor (vector)
    scalar_accesor * scalar_accesor (scalar)
    scalar_accesor * scalar

    scalar * vector
    scalar * shuffle_accessor (vector)
    scalar * scalar_accesor (scalar)
    scalar * scalar   <-- use default scalar operators

*/

bool eq(float a, float b)
{
    // "good enough"
    return std::abs(a - b) < 0.00001f;
}

const char* get_status(bool identical)
{
    return identical ? ": OK" : ": FAILED";
}

void check(const char* text, float32x2 v, float x, float y)
{
    bool identical = eq(v.x, x) && eq(v.y, y);
    if (!identical)
        ++g_count_failed;
    const char* status = get_status(identical);
    printLine("  {} {:.6f} {:.6f}                   {}", text, float(v.x), float(v.y), status);
}

void check(const char* text, float32x3 v, float x, float y, float z)
{
    bool identical = eq(v.x, x) && eq(v.y, y) && eq(v.z, z);
    if (!identical)
        ++g_count_failed;
    const char* status = get_status(identical);
    printLine("  {} {:.6f} {:.6f} {:.6f}          {}", text, float(v.x), float(v.y), float(v.z), status);
}

void check(const char* text, float32x4 v, float x, float y, float z, float w)
{
    bool identical = eq(v.x, x) && eq(v.y, y) && eq(v.z, z) && eq(v.w, w);
    if (!identical)
        ++g_count_failed;
    const char* status = get_status(identical);
    printLine("  {} {:.6f} {:.6f} {:.6f} {:.6f} {}", text, float(v.x), float(v.y), float(v.z), float(v.w), status);
}

// ----------------------------------------------------------------------
// tests
// ----------------------------------------------------------------------

void test1(float32x4 a, float32x4 b)
{
    a = b.x;
    check("[test 01] a: ", a, 0.2f, 0.2f, 0.2f, 0.2f);
}

void test2(float32x4 a, float32x4 b)
{
    a.x = b.x;
    check("[test 02] a: ", a, 0.2f, 2.0f, 3.0f, 4.0f);
}

void test3(float32x4 a, float32x2 b)
{
    a.x = b.x;
    check("[test 03] a: ", a, 7.0f, 2.0f, 3.0f, 4.0f);
}

void test4(float32x4 a, float32x3 b)
{
    a.y = b.z;
    check("[test 04] a: ", a, 1.0f, 5.0f, 3.0f, 4.0f);
}

void test5(float32x4 a, float32x4 b)
{
    a = a * b.x;
    check("[test 05] a: ", a, 0.2f, 0.4f, 0.6f, 0.8f);
}

void test6(float32x4 a, float32x4 b)
{
    a = a.xxyy * (b.w + 1.0f) + b.x * a.yywx / (b.xxzz + 2.0f);
    check("[test 06] a: ", a, 1.981818f, 1.981818f, 3.907692f, 3.676923f);
}

void test7(float32x4 a, float32x4 b)
{
    a.x = b.x;
    a.y += b.y;
    a.z *= b.z;
    a.w /= b.w;
    check("[test 07] a: ", a, 0.2f, 2.4f, 1.8f, 5.0f);
}

void test8(float32x4 a, float32x4 b)
{
    float32x4 c;
    c = a.xxzz + b * 2.0f * a.x;
    c.x = b.x;
    c = a.xxyy * (b.w + 1.0f) + b.x * a.yywx / (b.xxzz + 2.0f);
    c = (a.x * b.y - 2.0f) * b.xxxx + a * min(a.xzzw, b.yywx) * std::clamp<float>(a.z, 1.0f, 2.0f);
    check("[test 08] c: ", c, 0.48f, 1.28f, 4.48f, 1.28f);
}

void test9(float32x4 a, float32x4 b)
{
    float32x4 c(a.ywzx);
    check("[test 09] c: ", c, 2.0f, 4.0f, 3.0f, 1.0f);
}

void test10(float32x4 a, float32x4 b)
{
    float32x3 c(a.xyz);
    float32x3 d(c.zxy);
    float32x3 e = c.zxy;
    check("[test 10] d: ", d, 3.0f, 1.0f, 2.0f);
    check("[test 10] e: ", e, 3.0f, 1.0f, 2.0f);
}

void test11(float32x4 a, float32x4 b)
{
    float32x2 v2 = a.yx + b.xy + float32x2(0.0f, 1.0f);
    float32x3 v3 = v2.yxx;
    float32x4 v4 = v2.xxyy;
    v4.x += v3.y;
    v4.y += 1;
    v4.z -= 0.5;
    v4.w *= 0.5;
    check("[test 11] v2:", v2, 2.2f, 2.4f);
    check("[test 11] v3:", v3, 2.4f, 2.2f, 2.2f);
    check("[test 11] v4:", v4, 4.4f, 3.2f, 1.9f, 1.2f);
}

void test12(float32x4 a, float32x4 b)
{
    float32x2 a2 = a.xy;
    float32x2 b2 = b.xy;
    float32x3 a3 = a.xyz;
    float32x3 b3 = b.xyz;
    float32x4 a4 = a;
    float32x4 b4 = b;
    a2.xy = b.ww;
    b2.yx = b.xy;
    a3.yz = b.yx;
    b3.yz = a.wz;
    a4.wz = b.zy;
    b4.xy = a.yx;
    check("[test 12] a2:", a2, 0.8f, 0.8f);
    check("[test 12] b2:", b2, 0.4f, 0.2f);
    check("[test 12] a3:", a3, 1.0f, 0.4f, 0.2f);
    check("[test 12] b3:", b3, 0.2f, 4.0f, 3.0f);
    check("[test 12] a4:", a4, 1.0f, 2.0f, 0.4f, 0.6f);
    check("[test 12] b4:", b4, 2.0f, 1.0f, 0.6f, 0.8f);
}

void test()
{
    float32x4 a(1.00f, 2.00f, 3.00f, 4.00f);
    float32x4 b(0.20f, 0.40f, 0.60f, 0.80f);
    float32x2 c(7.0f);
    float32x3 d(5.0f);

    test1(a, b);
    test2(a, b);
    test3(a, c);
    test4(a, d);
    test5(a, b);
    test6(a, b);
    test7(a, b);
    test8(a, b);
    test9(a, b);
    test10(a, b);
    test11(a, b);
    test12(a, b);
}

void test_normalize_or_and_value_init()
{
    float32x3 zero(0, 0, 0);
    float32x3 fallback(0, 1, 0);
    check("[normalizeOr] zero:", normalizeOr(zero, fallback), 0, 1, 0);

    float32x3 v(3, 0, 4);
    float32x3 n = normalizeOr(v, fallback);
    check("[normalizeOr] 3-4-5:", n, 0.6f, 0, 0.8f);

    // Value-init zeroes; default-init may leave garbage (not asserted).
    float32x3 a {};
    float32x4 b {};
    check("[value-init] float32x3 {}:", a, 0, 0, 0);
    check("[value-init] float32x4 {}:", b, 0, 0, 0, 0);
}

void test_swizzle_assign()
{
    // Same-type swizzle must write only the selected lanes.
    {
        float32x3 a(1, 2, 3);
        float32x3 b(4, 5, 6);
        a.xy = b.xy;
        check("[swizzle] a.xy = b.xy:", a, 4, 5, 3);
    }
    {
        float32x4 a(1, 2, 3, 4);
        float32x4 b(5, 6, 7, 8);
        a.xy = b.xy;
        check("[swizzle] a4.xy = b4.xy:", a, 5, 6, 3, 4);
    }

    // Aliased permute: materialize source before writing.
    {
        float32x3 a(1, 2, 3);
        a.yxz = a;
        check("[swizzle] a.yxz = a:", a, 2, 1, 3);
    }
    {
        float32x3 a(1, 2, 3);
        a.xy = a.yx;
        check("[swizzle] a.xy = a.yx:", a, 2, 1, 3);
    }
    {
        float32x4 a(1, 2, 3, 4);
        a.wzyx = a;
        check("[swizzle] a.wzyx = a:", a, 4, 3, 2, 1);
    }

    // Repeated-index destinations must not be assignable.
    static_assert(!std::is_assignable_v<decltype(float32x3{}.xx), float32x2>);
    static_assert(!std::is_assignable_v<decltype(float32x3{}.xx), decltype(float32x3{}.xx)>);
    static_assert(std::is_assignable_v<decltype(float32x3{}.xy), float32x2>);
}

// ----------------------------------------------------------------------
// vec2, vec4
// ----------------------------------------------------------------------

void test_vec_size()
{
    /* These must be exact sizes, no padding allowed as they will be used as
       storage for rendering APIs like D3D12 and Vulkan.
    */

    // half vectors
    static_assert(sizeof(float16x4) == 8, "float16x4 size == 8");

    // float vectors
    static_assert(sizeof(float32x2)  ==  8, "float32x2 size == 8");
    static_assert(sizeof(float32x3)  == 12, "float32x3 size == 12");
    static_assert(sizeof(float32x4)  == 16, "float32x4 size == 16");
    static_assert(sizeof(float32x8)  == 32, "float32x8 size == 32");
    static_assert(sizeof(float32x16) == 64, "float32x16 size == 64");

    // double vectors
    static_assert(sizeof(float64x2) == 16, "float64x2 size == 16");
    static_assert(sizeof(float64x3) == 24, "float64x3 size == 24");
    static_assert(sizeof(float64x4) == 32, "float64x4 size == 32");
    static_assert(sizeof(float64x8) == 64, "float64x8 size == 64");

    // integer vectors
    static_assert(sizeof(int32x2)  ==  8, "int32x2 size == 8");
    static_assert(sizeof(int32x3)  == 12, "int32x3 size == 12");
    static_assert(sizeof(uint32x2) ==  8, "uint32x2 size == 8");
    static_assert(sizeof(uint32x3) == 12, "uint32x3 size == 12");

    // 128 bit integer vectors
    static_assert(sizeof(int8x16)  == 16, "int8x16 size == 16");
    static_assert(sizeof(int16x8)  == 16, "int16x8 size == 16");
    static_assert(sizeof(int32x4)  == 16, "int32x4 size == 16");
    static_assert(sizeof(int64x2)  == 16, "int64x2 size == 16");
    static_assert(sizeof(uint8x16) == 16, "uint8x16 size == 16");
    static_assert(sizeof(uint16x8) == 16, "uint16x8 size == 16");
    static_assert(sizeof(uint32x4) == 16, "uint32x4 size == 16");
    static_assert(sizeof(uint64x2) == 16, "uint64x2 size == 16");

    // 256 bit integer vectors
    static_assert(sizeof(int8x32)   == 32, "int8x32 size == 32");
    static_assert(sizeof(int16x16)  == 32, "int16x16 size == 32");
    static_assert(sizeof(int32x8)   == 32, "int32x8 size == 32");
    static_assert(sizeof(int64x4)   == 32, "int64x4 size == 32");
    static_assert(sizeof(uint8x32)  == 32, "uint8x32 size == 32");
    static_assert(sizeof(uint16x16) == 32, "uint16x16 size == 32"); 
    static_assert(sizeof(uint32x8)  == 32, "uint32x8 size == 32");
    static_assert(sizeof(uint64x4)  == 32, "uint64x4 size == 32");

    // 512 bit integer vectors
    static_assert(sizeof(int8x64)   == 64, "int8x64 size == 64");
    static_assert(sizeof(int16x32)  == 64, "int16x32 size == 64");
    static_assert(sizeof(int32x16)  == 64, "int32x16 size == 64");
    static_assert(sizeof(int64x8)   == 64, "int64x8 size == 64"); 
    static_assert(sizeof(uint8x64)  == 64, "uint8x64 size == 64");
    static_assert(sizeof(uint16x32) == 64, "uint16x32 size == 64");
    static_assert(sizeof(uint32x16) == 64, "uint32x16 size == 64");
    static_assert(sizeof(uint64x8)  == 64, "uint64x8 size == 64"); 
}

void test_vec2()
{
    float32x2 a(1.0f, 2.0f);
    float32x2 r0 = a.xx;
    MANGO_UNREFERENCED(r0);
}

template <typename ScalarType>
void test_vec4()
{
    using VectorType = Vector<ScalarType, 4>;

    VectorType a(ScalarType(1), ScalarType(2), ScalarType(3), ScalarType(4));
    VectorType b(ScalarType(5), ScalarType(6), ScalarType(7), ScalarType(8));

    VectorType v0 = a + b;
    VectorType v1 = a + b.wzxy;
    VectorType v2 = a + b.y;
    VectorType v3 = a + ScalarType(2);

    MANGO_UNREFERENCED(v0);
    MANGO_UNREFERENCED(v1);
    MANGO_UNREFERENCED(v2);
    MANGO_UNREFERENCED(v3);
}

// ----------------------------------------------------------------------
// float32x3, float32x4
// ----------------------------------------------------------------------

void test_float32x3()
{
    float32x3 a(1.0f, 2.0f, 3.0f);
    float32x3 b(2.0f, 3.0f, 4.0f);
    float32x3 c;
    auto r0 = a.xxz;
    auto r1 = a.xz;
    float s = length(a);
    s = length(a.xy);
    c = project(a, b);
    c = reflect(a, b);
    c = refract(a, b, 1.5f);
    c = cross(a, b);
    MANGO_UNREFERENCED(r0);
    MANGO_UNREFERENCED(r1);
    MANGO_UNREFERENCED(s);
    MANGO_UNREFERENCED(c);
}

void test_float32x4()
{
    float32x4 a(1.0f, 2.0f, 3.0f, 4.0f);
    float32x4 b(5.0f, 6.0f, 7.0f, 8.0f);

    float32x4 v0 = a * b;
    float32x4 v1 = a * b.xyzw;
    float32x4 v2 = a * b.x;
    float32x4 v3 = a * 1.5f;

    float32x4 v4 = b.xyyw * a;
    float32x4 v5 = a.xyww * b.xxzw + a * b.x;
    float32x4 v6 = b.xyyw * b.y;
    float32x4 v7 = b.xyxw * 1.5f;

    float32x4 s0 = a.y * b;
    float32x4 s1 = a.y * b.xyww;
    float s2 = a.y * b.z;
    float s3 = a.y * 1.5f;

    float32x4 s4 = 1.5f * b;
    float32x4 s5 = 1.5f * b.xyzx;
    float s6 = 1.5f * b.z;
    float s7 = 1.5f * 1.5f;

    //

    v0 = a + b;
    v1 = a + b.xyzw;
    v2 = a + b.x;
    v3 = a + 1.5f;

    v4 = b.xyyw + a;
    v5 = a.xyww + b.xxzw + a + b.x;
    v6 = b.xyyw + b.y;
    v7 = b.xyxw + 1.5f;

    s0 = a.y + b;
    s1 = a.y + b.xyww;
    s2 = a.y + b.z;
    s3 = a.y + 1.5f;

    s4 = 1.5f + b;
    s5 = 1.5f + b.xyzx;
    s6 = 1.5f + b.z;
    s7 = 1.5f + 1.5f;

    //

    v7 = float32x4(b.xywz).xxyy * 1.2f * a.wxzz / b.z;

    v0 += 1.0f;
    v0 += b.x;
    v0 += b.xxyy;
    v0 -= 1.0f;
    v0 -= b.x;
    v0 -= b.xxyy;
    v0 *= 2.0f;
    v0 *= b.y;
    v0 *= b.yzwx;
    v0 /= 2.0f;
    v0 /= b.z;
    v0 /= b.yzwx;

    v0.x = v1.y;
    v0.x = -v1.y;
    v0.x = +v1.y;
    v0.x += v1.y;
    v0.x -= v1.y;
    v0.x *= v1.y;
    v0.x /= v1.y;

    int sum = 0;
    sum += v0.x < v1.y;
    sum += 1.0f < v1.y;
    sum += v0.x < 1.0f;                                                                                                                                                                                           

    v0 = abs(v0);
    v0 = abs(v0 + v1);
    v0 = abs(v1.xzwx);
    v0 = abs(v0.xxyy + v1.xzwx);

    v0 = sign(v0);
    v0 = sign(v0 + v1);
    v0 = sign(v1.xzwx);
    v0 = sign(v0.xxyy + v1.xzwx);

    v0 = fract(v0);
    v0 = fract(v0 + v1);
    v0 = fract(v1.xzwx);
    v0 = fract(v0.xxyy + v1.xzwx);

    v0 = min(v0, v1);
    v0 = min(v0, v1 + v2);
    v0 = min(v0, v1.xzwx);
    v0 = min(v0, v1.xxyy + v2.xzwx);
    v0 = min(v0.xxyy + v1.xywz, v1.xywz + v2.xywz);
    v0 = min(v0.xyzz, 1.0f);

    v0 = max(v0, v1);
    v0 = max(v0, v1 + v2);
    v0 = max(v0, v1.xzwx);
    v0 = max(v0, v1.xxyy + v2.xzwx);
    v0 = max(v0.xxyy + v1.xywz, v1.xywz + v2.xywz);

    v0 = lerp(v0, v1, 0.5f);
    v0 = lerp(v0, v1, v2.y);
    v0 = lerp(v0.xxzz, v1.wyxz + v2, (v1.xxzz + v2.xywz).w);

    v0 = unpacklo(v1, v2);
    v0 = unpackhi(v1, v2);

    v0 = ~v1;
    v0 = ~v1.xwyz;
    v0 = ~(v1 + v2);

    v0 = v1 & v2;
    v0 = v1 & v2.x;
    v0 = v1.x & v2.xwwy;
    v0 = v1.xwyz & v2.xwwy;

    v0 = v1 | v2;
    v0 = v1 | v2.x;
    v0 = v1.x | v2.xwwy;
    v0 = v1.xwyz | v2.xwwy;

    v0 = v1 ^ v2;
    v0 = v1 ^ v2.x;
    v0 = v1.x ^ v2.xwwy;
    v0 = v1.xwyz ^ v2.xwwy;

    v0 = nand(v1, v2);
    v0 = nand(v1, v2.x);
    v0 = nand(v1.x, v2.xwwy);
    v0 = nand(v1.xwyz, v2.xwwy);

    auto m0 = v0 > v1;
    m0 = v0 > v1 + v2;
    m0 = v0 > v1.xzwx;
    m0 = v0 > v1.xxyy + v2.xzwx;
    m0 = v0 > v0.xxyy + v1.xywz;
    m0 = v0 > v1.xywz + v2.xywz;
    m0 = 1.0f > v0;
    m0 = 1.0f > (v0 + v1);
    m0 = 1.0f > v0.xzwx;
    m0 = v0 > 1.0f;
    m0 = (v0 + v1) > 1.0f;
    m0 = v0.xxyy > 1.0f;
    m0 = v0.x > (v0 + v1).xxzw;

    auto m1 = v0 >= v1;
    m1 = v0 >= v1 + v2;
    m1 = v0 >= v1.xzwx;
    m1 = v0 >= v1.xxyy + v2.xzwx;
    m1 = v0 >= v0.xxyy + v1.xywz;
    m1 = v0 >= v1.xywz + v2.xywz;
    m1 = 1.0f >= v0;
    m1 = 1.0f >= (v0 + v1);
    m1 = 1.0f >= v0.xzwx;
    m1 = v0 >= 1.0f;
    m1 = (v0 + v1) >= 1.0f;
    m1 = v0.xxyy >= 1.0f;
    m1 = v0.x >= (v0 + v1).xxzw;

    auto m2 = v0 < v1;
    m2 = v0 < v1 + v2;
    m2 = v0 < v1.xzwx;
    m2 = v0 < v1.xxyy + v2.xzwx;
    m2 = v0 < v0.xxyy + v1.xywz;
    m2 = v0 < v1.xywz + v2.xywz;
    m2 = 1.0f < v0;
    m2 = 1.0f < (v0 + v1);
    m2 = 1.0f < v0.xzwx;
    m2 = v0 < 1.0f;
    m2 = (v0 + v1) < 1.0f;
    m2 = v0.xxyy < 1.0f;
    m2 = v0.x < (v0 + v1).xxzw;

    auto m3 = v0 <= v1;
    m3 = v0 <= v1 + v2;
    m3 = v0 <= v1.xzwx;
    m3 = v0 <= v1.xxyy + v2.xzwx;
    m3 = v0 <= v0.xxyy + v1.xywz;
    m3 = v0 <= v1.xywz + v2.xywz;
    m3 = 1.0f <= v0;
    m3 = 1.0f <= (v0 + v1);
    m3 = 1.0f <= v0.xzwx;
    m3 = v0 <= 1.0f;
    m3 = (v0 + v1) <= 1.0f;
    m3 = v0.xxyy <= 1.0f;
    m3 = v0.x <= (v0 + v1).xxzw;

    auto m4 = v0 == v1;
    m4 = v0 == v1 + v2;
    m4 = v0 == v1.xzwx;
    m4 = v0 == v1.xxyy + v2.xzwx;
    m4 = v0 == v0.xxyy + v1.xywz;
    m4 = v0 == v1.xywz + v2.xywz;
    m4 = 1.0f == v0;
    m4 = 1.0f == (v0 + v1);
    m4 = 1.0f == v0.xzwx;
    m4 = v0 == 1.0f;
    m4 = (v0 + v1) == 1.0f;
    m4 = v0.xxyy == 1.0f;
    m4 = v0.x == (v0 + v1).xxzw;

    auto m5 = v0 != v1;
    m5 = v0 != v1 + v2;
    m5 = v0 != v1.xzwx;
    m5 = v0 != v1.xxyy + v2.xzwx;
    m5 = v0 != v0.xxyy + v1.xywz;
    m5 = v0 != v1.xywz + v2.xywz;
    m5 = 1.0f != v0;
    m5 = 1.0f != (v0 + v1);
    m5 = 1.0f != v0.xzwx;
    m5 = v0 != 1.0f;
    m5 = (v0 + v1) != 1.0f;
    m5 = v0.xxyy != 1.0f;
    m5 = v0.x != (v0 + v1).xxzw;

    float s;
    s = dot(v0, v1);
    s = dot(v0.yzwx, v1.yzwx);
    s = length(v0);
    s = length(v0.yzwx);
    s = distance(v0, v1);
    s = distance(v0.yzwx, v1);
    s = distance(v0, v1.yzwx);
    s = distance(v0.yzwx, v1.yzwx);
    v0 = normalize(v0);
    v0 = normalize(v0.yzwx);
    MANGO_UNREFERENCED(v0);
    MANGO_UNREFERENCED(v1);
    MANGO_UNREFERENCED(v2);
    MANGO_UNREFERENCED(v3);
    MANGO_UNREFERENCED(v4);
    MANGO_UNREFERENCED(v5);
    MANGO_UNREFERENCED(v6);
    MANGO_UNREFERENCED(v7);
    MANGO_UNREFERENCED(s0);
    MANGO_UNREFERENCED(s1);
    MANGO_UNREFERENCED(s2);
    MANGO_UNREFERENCED(s3);
    MANGO_UNREFERENCED(s4);
    MANGO_UNREFERENCED(s5);
    MANGO_UNREFERENCED(s6);
    MANGO_UNREFERENCED(s7);
    MANGO_UNREFERENCED(sum);
    MANGO_UNREFERENCED(m0);
    MANGO_UNREFERENCED(m1);
    MANGO_UNREFERENCED(m2);
    MANGO_UNREFERENCED(m3);
    MANGO_UNREFERENCED(m4);
    MANGO_UNREFERENCED(m5);
    MANGO_UNREFERENCED(s);
}

// ----------------------------------------------------------------------
// composite vector
// ----------------------------------------------------------------------

namespace composite
{
    using scalar = float32x4;
    using vec3 = Vector<scalar, 3>;

    void test_vec3()
    {
        vec3 a(1.0f, 2.0f, 3.0f);
        vec3 b(4.0f, 5.0f, 6.0f);

        vec3 c = a + b;
        c = 2.0f * a;
        c = 4 * a;
        c = 1.5f * a + b * 2.0f;
        c = b.x * a + b * b.z;
        c = a * dot(a, c) + normalize(a * b.y);
        c = dot(a, c) * a + normalize(a.y * b);
        c = dot(a, b) * c;
        c = scalar(2.0f) * a;
        c = clamp(c, 0.0f, 1.0f);
        c = clamp(a, b, c.x);
        c += 1.0f;
        c += scalar(2.0f);
        scalar s = a.x * b.y;
        vec3 d = sin(a.x) * cos(c);
        d = sign(a.x) * sign(b);
        d = floor(a.x) * ceil(b);
        d = lerp(a, b, 0.5f);
        d = lerp(a, b, c.x);
        d = smoothstep(a, b, c.x);
        d = cross(a, b);
        d = normalize(a);
        d = reflect(a, b);
        d = refract(a, b, 1.0f);
        d = refract(a, b, c.z);

        MANGO_UNREFERENCED(c);
        MANGO_UNREFERENCED(d);
        MANGO_UNREFERENCED(s);
    }

} // namespace composite

// ----------------------------------------------------------------------
// legacy tests
// ----------------------------------------------------------------------

float32x4 example1()
{
    float32x4 a(1.0f, 2.0f, 3.0f, 4.0f);
    float32x4 b = sin(a);
    float32x4 c = cross(a, b) * 1.5f - a * 2.0f * dot(a, b * 3.0f);
    return c;
}

float32x4 example2(const float32x4& a, const float32x4& b)
{
    float32x4 c = a.xxyy * 2.0f - b * b.wwww;
    return c / c.x;
}

float32x4 example3(const float32x4& a, const float32x4& b)
{
    float32x4 result = select(a > b, sin(a), cos(b));
    return result;
}

float32x4 example4(const float32x4& a, const float32x4& b)
{
    float32x4 result;

    // Same as example3 but using scalars instead of select()
    for (int i = 0; i < 4; ++i)
    {
        result[i] = a[i] > b[i] ? sin(a[i]) : cos(b[i]);
    }

    return result;
}

float32x4 example5(float32x4 a)
{
    float32x2 low = a.xy;
    float32x2 high = a.zw;
    return float32x4(high, low);
}

float32x3 example6(float32x3 a, float32x3 b, float32x3 c)
{
    // compute triangle normal given three vertices (a, b, c)
    float32x3 normal = cross(a - b, a - c);
    return normalize(normal);
}

void example7(float32x3 normal, float dist)
{
    Plane plane(normal, dist);
    float32x3 p(20.0f, 0.0f, 0.0f);
    float distanceToPlane = plane.distance(p);
    if (distanceToPlane < 0)
    {
        // point p is behind the plane
    }
}

void example8(const Plane& plane, float32x3 point0, float32x3 point1)
{
    Ray ray(point0, point1);

    Intersect is;
    if (is.intersect(ray, plane))
    {
        // compute point of intersection
        float32x3 p = ray.origin + ray.direction * is.t0;
        MANGO_UNREFERENCED(p);
    }
}

void example9(const Sphere& sphere, const Ray& ray)
{
    IntersectRange is;
    if (is.intersect(ray, sphere))
    {
        // compute points where ray enters and leaves the sphere
        float32x3 enter = ray.origin + ray.direction * is.t0;
        float32x3 leave = ray.origin + ray.direction * is.t1;
        MANGO_UNREFERENCED(enter);
        MANGO_UNREFERENCED(leave);
    }
}

void example10(const std::vector<Box>& boxes, const Ray& ray)
{
    FastRay fast(ray);

    for (auto& box : boxes)
    {
        IntersectRange is;
        if (is.intersect(fast, box))
        {
            float32x3 enter = ray.origin + ray.direction * is.t0;
            float32x3 leave = ray.origin + ray.direction * is.t1;
            MANGO_UNREFERENCED(enter);
            MANGO_UNREFERENCED(leave);
        }
    }
}

void example11()
{
    float32x4 linear(1.0f, 0.5f, 0.5f, 1.0f);
    float32x4 nonlinear = linear_to_srgb(linear);
    linear = srgb_to_linear(nonlinear);
}

void example12()
{
    {
        simd::f32x4 a = simd::f32x4_set(1.0f, 2.0f, 2.0f, 1.0f);
        simd::f32x4 b = simd::f32x4_set(0.0f, 1.0f, 0.5f, 0.5f);
        simd::f32x4 c = simd::add(a, b);
        simd::f32x4 d = simd::mul(c, b);
        simd::f32x4 e = simd::select(simd::compare_gt(a, b), d, c);
        MANGO_UNREFERENCED(e);
    }

    {
        float32x4 a(1.0f, 2.0f, 2.0f, 1.0f);
        float32x4 b(0.0f, 1.0f, 0.5f, 0.5f);
        float32x4 c = a + b;
        float32x4 d = c * b;
        float32x4 e = select(a > b, d, c);
        MANGO_UNREFERENCED(e);
    }
}

void example13()
{
    float32x4 a(1.0f, 2.0f, 2.0f, 1.0f);
    float s = 0.0f;
    int i = 0;
    s = clamp(s, 0.0f, 1.0f);
    s = clamp(s, 0, 1);
    s = clamp(s, 0.0, 1.0);
    s = clamp(s, 0, 1.0);
    s = clamp(a.x, 0.0f, 1.0f);
    i = clamp(7, 0, 1);
    s = abs(0.4f);
    s = abs(a.x);
    s = fract(0.5f);
    s = fract(a.x);
    MANGO_UNREFERENCED(s);
    MANGO_UNREFERENCED(i);
}

void example()
{
    float32x4 a(1.0f, 2.0f, 3.0f, 4.0f);
    float32x4 b(0.0f, 1.0f, 0.5f, 0.5f);
    float32x4 c;

    float32x3 v0(1.0f, 2.0f, 3.0f);
    float32x3 v1(4.0f, 5.0f, 6.0f);
    float32x3 v2(2.0f, 3.0f, 1.0f);

    Plane plane(v0, 1.0f);
    Ray ray(v1, v2);
    Sphere sphere(v1, 1.0f);
    std::vector<Box> boxes;

    c = example1();
    c = example2(a, b);
    c = example3(a, b);
    c = example4(a, b);
    c = example5(a);
    v0 = example6(v0, v1, v2);
    example7(v0, 1.0f);
    example8(plane, v1, v2);
    example9(sphere, ray);
    example10(boxes, ray);
    example11();
    example12();
    example13();
}

void benchmark()
{
    constexpr u64 mul_iterations = 10'000'000;
    constexpr u64 inv_iterations = 1'000'000;

    auto identity_error = [] (const Matrix4x4& m) -> float
    {
        float max_error = 0.0f;
        for (int y = 0; y < 4; ++y)
        {
            for (int x = 0; x < 4; ++x)
            {
                const float expected = (x == y) ? 1.0f : 0.0f;
                max_error = std::max(max_error, std::abs(m[y][x] - expected));
            }
        }
        return max_error;
    };

    // ------------------------------------------------------------------
    // matrix4x4 * matrix4x4
    // ------------------------------------------------------------------

    constexpr float eps = 0.00001f;

    const Matrix4x4 mul_base_a(
        1.1f, 2.2f, 3.3f, 4.4f,
        5.5f, 6.6f, 7.7f, 8.8f,
        9.9f, 1.2f, 2.3f, 3.4f,
        4.5f, 5.6f, 6.7f, 7.8f);

    const Matrix4x4 mul_base_b(
        7.1f, 6.2f, 5.3f, 4.4f,
        3.5f, 2.6f, 1.7f, 0.8f,
        9.9f, 8.1f, 7.2f, 6.3f,
        5.4f, 4.5f, 3.6f, 2.7f);
    constexpr u32 mul_variant_count = 8;
    const float32x4 mul_delta_a0[mul_variant_count] = {
        float32x4(-4.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-3.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-2.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-1.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 1.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 2.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 3.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 4.0f * eps, 0.0f, 0.0f, 0.0f),
    };
    const float32x4 mul_delta_a3[mul_variant_count] = {
        float32x4(0.0f, -4.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -3.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -2.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -1.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  1.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  2.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  3.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  4.0f * eps, 0.0f, 0.0f),
    };
    const float32x4 mul_delta_b1[mul_variant_count] = {
        float32x4(0.0f,  4.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  3.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  2.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f,  1.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -1.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -2.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -3.0f * eps, 0.0f, 0.0f),
        float32x4(0.0f, -4.0f * eps, 0.0f, 0.0f),
    };
    const float32x4 mul_delta_b2[mul_variant_count] = {
        float32x4( 2.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-1.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 3.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-2.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 4.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-3.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4( 1.0f * eps, 0.0f, 0.0f, 0.0f),
        float32x4(-4.0f * eps, 0.0f, 0.0f, 0.0f),
    };

    float32x4 mul_sink_vec = float32x4(0.0f, 0.0f, 0.0f, 0.0f);
    const u64 mul_t0 = Time::us();

    for (u64 i = 0; i < mul_iterations; ++i)
    {
        const u32 index = u32(i & (mul_variant_count - 1));

        Matrix4x4 mul_a = mul_base_a;
        Matrix4x4 mul_b = mul_base_b;
        mul_a[0] = mul_a[0] + mul_delta_a0[index];
        mul_a[3] = mul_a[3] + mul_delta_a3[index];
        mul_b[1] = mul_b[1] + mul_delta_b1[index];
        mul_b[2] = mul_b[2] + mul_delta_b2[index];

        Matrix4x4 c = mul_a * mul_b;
        mul_sink_vec += c[0];
        mul_sink_vec += c[1];
        mul_sink_vec += c[2];
        mul_sink_vec += c[3];
    }

    float mul_sink = dot(mul_sink_vec, float32x4(1.0f, 1.0f, 1.0f, 1.0f));

    const u64 mul_t1 = Time::us();
    const double mul_elapsed_us = double(mul_t1 - mul_t0);
    const double mul_per_sec = (double(mul_iterations) * 1000000.0) / mul_elapsed_us;

    printLine("  matrix4x4 * matrix4x4");
    printLine("    iterations : {}", static_cast<unsigned long long>(mul_iterations));
    printLine("    elapsed    : {:.3f} ms", mul_elapsed_us / 1000.0);
    printLine("    throughput : {:.3f} M mul/s", mul_per_sec / 1000000.0);
    printLine("    sink       : {:.9f}", mul_sink);
    printLine("");

    // ------------------------------------------------------------------
    // matrix4x4 inverse
    // ------------------------------------------------------------------

    const Matrix4x4 base_general(
        1.1f, 0.3f, 0.2f, 0.0f,
        0.4f, 0.9f, 0.5f, 0.0f,
        0.2f, 0.7f, 1.3f, 0.0f,
        3.0f, -2.0f, 5.0f, 1.0f);
    const Matrix4x4 base_rot = Matrix4x4::rotateXYZ(0.27f, -0.43f, 0.19f);
    const Matrix4x4 base_trs =
        Matrix4x4::scale(1.2f, 0.8f, 1.4f) *
        base_rot *
        Matrix4x4::translate(3.0f, -2.0f, 5.0f);
    const Matrix4x4 base_tr =
        base_rot *
        Matrix4x4::translate(3.0f, -2.0f, 5.0f);

    volatile float inv_sink = 0.0f;

    auto run_inverse_benchmark = [&](const char* name, Matrix4x4 (*fn)(const Matrix4x4&), auto make_matrix)
    {
        const u64 t0 = Time::us();
        for (u64 i = 0; i < inv_iterations; ++i)
        {
            const Matrix4x4 matrix = make_matrix(i);
            Matrix4x4 inv = fn(matrix);
            inv_sink += inv[0].x + inv[1].y + inv[2].z + inv[3].w;
        }
        const u64 t1 = Time::us();
        const double elapsed_us = double(t1 - t0);
        const double inv_per_sec = (double(inv_iterations) * 1000000.0) / elapsed_us;
        const Matrix4x4 matrix = make_matrix(inv_iterations + 17);
        const Matrix4x4 inv = fn(matrix);
        const float err = identity_error(matrix * inv);

        printLine("    {}", name);
        printLine("      throughput : {:.3f} M inv/s", inv_per_sec / 1000000.0);
        printLine("      max error  : {:.9f}", err);
        if (err > 1e-4f)
            ++g_count_failed;
    };

    printLine("  matrix4x4 inverse");
    printLine("    iterations : {}", static_cast<unsigned long long>(inv_iterations));

    Matrix4x4 general_pos = base_general;
    general_pos[0] = general_pos[0] + float32x4( eps, 0.0f, 0.0f, 0.0f);
    general_pos[1] = general_pos[1] + float32x4(0.0f,  eps, 0.0f, 0.0f);
    general_pos[3] = general_pos[3] + float32x4( eps, -eps,  eps, 0.0f);

    Matrix4x4 general_neg = base_general;
    general_neg[0] = general_neg[0] + float32x4(-eps, 0.0f, 0.0f, 0.0f);
    general_neg[1] = general_neg[1] + float32x4(0.0f, -eps, 0.0f, 0.0f);
    general_neg[3] = general_neg[3] + float32x4(-eps,  eps, -eps, 0.0f);

    const Matrix4x4 general_matrix[2] = { general_pos, general_neg };

    Matrix4x4 trs_pos = base_trs;
    trs_pos[0] = trs_pos[0] + float32x4( eps, 0.0f, 0.0f, 0.0f);
    trs_pos[1] = trs_pos[1] + float32x4(0.0f, -eps, 0.0f, 0.0f);
    trs_pos[2] = trs_pos[2] + float32x4(0.0f, 0.0f,  eps, 0.0f);
    trs_pos[3] = trs_pos[3] + float32x4( eps, -eps,  eps, 0.0f);

    Matrix4x4 trs_neg = base_trs;
    trs_neg[0] = trs_neg[0] + float32x4(-eps, 0.0f, 0.0f, 0.0f);
    trs_neg[1] = trs_neg[1] + float32x4(0.0f,  eps, 0.0f, 0.0f);
    trs_neg[2] = trs_neg[2] + float32x4(0.0f, 0.0f, -eps, 0.0f);
    trs_neg[3] = trs_neg[3] + float32x4(-eps,  eps, -eps, 0.0f);

    const Matrix4x4 trs_matrix[2] = { trs_pos, trs_neg };

    Matrix4x4 tr_pos = base_tr;
    tr_pos[3] = tr_pos[3] + float32x4( eps, -eps,  eps, 0.0f);

    Matrix4x4 tr_neg = base_tr;
    tr_neg[3] = tr_neg[3] + float32x4(-eps,  eps, -eps, 0.0f);

    const Matrix4x4 tr_matrix[2] = { tr_pos, tr_neg };

    run_inverse_benchmark("inverse (general)", inverse, [=](u64 i)
    {
        return general_matrix[i & 1];
    });

    run_inverse_benchmark("inverseTRS (TRS only)", inverseTRS, [=](u64 i)
    {
        return trs_matrix[i & 1];
    });

    run_inverse_benchmark("inverseTR (TR only)", inverseTR, [=](u64 i)
    {
        return tr_matrix[i & 1];
    });

    printLine("    sink       : {:.9f}", inv_sink);
}

// ----------------------------------------------------------------------
// main
// ----------------------------------------------------------------------

int main()
{
    printLine("");
    printLine("[validation]");
    printLine("");

    // validation
    test();
    test_swizzle_assign();
    test_normalize_or_and_value_init();

    // regression testing
    test_vec_size();
    test_vec2();
    test_vec4<float>();
    test_vec4<double>();
    test_vec4<s32>();
    test_vec4<u32>();
    test_vec4<s64>();
    test_vec4<u64>();
    test_float32x3();
    test_float32x4();
    composite::test_vec3();
    example();

    printLine("");
    printLine("[benchmark]");
    printLine("");

    // benchmarking
    benchmark();

    if (g_count_failed)
    {
        printLine("");
        printLine("  {} check(s) FAILED.", g_count_failed);
        return 1;
    }

    return 0;
}
