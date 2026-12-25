R"GLSL(
// VkFormat 131..146: RGB/RGBA BC1, BC2, BC3, BC4 and BC5.
vec3 rgb565(uint value)
{
    uvec3 v = (uvec3(value) >> uvec3(11,5,0)) & uvec3(31,63,31);
    return vec3((v << uvec3(3,2,3)) | (v >> uvec3(2,4,2))) / 255.0;
}

float channel(uvec4 b, uint pos, uint i, bool snorm)
{
    int x = int(bits(b, pos, 8u));
    int y = int(bits(b, pos+8u, 8u));
    int k = int(bits(b, pos+16u+3u*i, 3u));
    if (snorm)
    {
        x = max(-127, bitfieldExtract(x, 0, 8));
        y = max(-127, bitfieldExtract(y, 0, 8));
    }
    float scale = snorm ? 127.0 : 255.0;
    if (k < 2) return float(k == 0 ? x : y) / scale;
    if (x <= y && k >= 6) return k == 7 ? 1.0 : (snorm ? -1.0 : 0.0);
    return mix(float(x), float(y), float(k-1) / (x > y ? 7.0 : 5.0)) / scale;
}

vec4 decodeBlock(uvec4 b, uint i)
{
    if (fmt >= 139u)
    {
        bool snorm = fmt == 140u || fmt == 142u;
        return vec4(channel(b, 0u, i, snorm), fmt >= 141u ? channel(b, 64u, i, snorm) : 0.0, 0, 1);
    }
    uint c = fmt < 135u ? b.x : b.z;
    uint k = ((fmt < 135u ? b.y : b.w) >> (2u*i)) & 3u;
    vec3 a = rgb565(c), z = rgb565(c >> 16);
    float alpha = 1.0;
    if (fmt >= 137u) alpha = channel(b, 0u, i, false);
    else if (fmt >= 135u) alpha = float(bits(b, 4u*i, 4u)) / 15.0;
    else if ((c & 65535u) <= (c >> 16) && k >= 2u)
    {
        if (k == 3u) return vec4(0,0,0,fmt < 133u ? 1 : 0);
        return vec4((a+z)*0.5, 1);
    }
    return vec4(k == 0u ? a : k == 1u ? z : mix(a,z,float(k-1u)/3.0), alpha);
}
)GLSL"
