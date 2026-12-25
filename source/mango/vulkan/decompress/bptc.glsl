R"GLSL(
// Index streams omit the high bit at each subset anchor.
uint weight(uvec4 b, uint pos, uint width, uint i, uint n, uint p)
{
    uint count = width;
    for (uint s=0u; s<n; ++s)
    {
        uint a = anchor(n,p,s);
        if (a < i) --pos;
        if (a == i) --count;
    }
    return weights[(1u << width)-4u + bits(b,pos+width*i,count)];
}

vec4 bc7(uvec4 b, uint i)
{
    uint m = uint(findLSB(b.x));
    if (m >= 8u) return vec4(0);
    uint n = nsub[m];
    uint p = bits(b,m+1u,pwidth[m]);
    uint subset = subsetAt(n,p,i);
    bool dual = m == 4u || m == 5u;
    uint rot = dual ? bits(b,m+1u,2u) : 0u;
    bool swapIndex = m == 4u && bits(b,7u,1u) != 0u;
    uint start = dual ? 8u : m+1u+pwidth[m];
    uint pstart = start + 2u*n*(rgbbits[m]*3u + abits[m]);
    uint indices = pstart + hasp[m]*n*(m == 1u ? 1u : 2u);
    uint w = weight(b,indices,ibits[m],i,n,p);
    uint w2 = dual ? weight(b,indices+31u,m == 4u ? 3u : 2u,i,n,p) : w;
    uvec4 result = uvec4(255);
    for (uint c=0u; c<4u; ++c)
    {
        uint width = c == 3u ? abits[m] : rgbbits[m];
        if (width == 0u) break;
        uvec2 ep;
        for (uint j=0u; j<2u; ++j)
        {
            uint e = subset*2u+j;
            uint v = bits(b,start+e*width,width);
            if (hasp[m] != 0u)
                v = v*2u + bits(b,pstart+(m == 1u ? subset : e),1u);
            uint precisionBits = width+hasp[m];
            v <<= 8u-precisionBits;
            ep[j] = v | (v >> precisionBits);
        }
        uint t = ((c == 3u) != swapIndex) ? w2 : w;
        result[c] = (ep.x*(64u-t)+ep.y*t+32u)>>6;
        start += width*2u*n;
    }
    if (rot != 0u)
    {
        uint v = result[rot-1u];
        result[rot-1u] = result.a;
        result.a = v;
    }
    return vec4(result)/255.0;
}

int unquant(int v, int width, bool snorm)
{
    if (snorm) v = bitfieldExtract(v,0,width);
    if (width >= 15 || v == 0) return v;
    int shift = snorm ? 15 : 16;
    int n = width-int(snorm);
    int top = (1<<shift)-1;
    return sign(v) * (abs(v) >= (1<<n)-1 ? top : ((abs(v)<<shift)+(1<<(shift-1)))>>n);
}

// BC6H endpoint bit layouts follow source/external/bc/BC6HBC7.cpp
// Copyright (c) Microsoft Corporation. Licensed under the MIT License.
vec4 bc6(uvec4 b, uint i)
{
    uint mode = b.x & 3u;
    if (mode >= 2u) mode = b.x & 31u;
    bool single = (mode & 3u) == 3u;
    bool snorm = fmt == 144u;
    uint partitionId = single ? 0u : bits(b,77u,5u);
    uint s = subsetAt(single ? 1u : 2u,partitionId,i);
    int w = int(weight(b,single ? 65u : 82u,single ? 4u : 3u,i,single ? 1u : 2u,partitionId));
    ivec3 ep[4];
    int width;
    ivec3 delta;
    switch (mode)
    {
        case 0x00u:
            width = 10; delta = ivec3(5, 5, 5);
            ep[0] = ivec3(bits(b,5u,10u), bits(b,15u,10u), bits(b,25u,10u));
            ep[1] = ivec3(bits(b,35u,5u), bits(b,45u,5u), bits(b,55u,5u));
            ep[2] = ivec3(bits(b,65u,5u), bits(b,2u,1u) << 4 | bits(b,41u,4u), bits(b,3u,1u) << 4 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,5u), bits(b,40u,1u) << 4 | bits(b,51u,4u), bits(b,4u,1u) << 4 | bits(b,50u,1u) | bits(b,60u,1u) << 1 | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x01u:
            width = 7; delta = ivec3(6, 6, 6);
            ep[0] = ivec3(bits(b,5u,7u), bits(b,15u,7u), bits(b,25u,7u));
            ep[1] = ivec3(bits(b,35u,6u), bits(b,45u,6u), bits(b,55u,6u));
            ep[2] = ivec3(bits(b,65u,6u), bits(b,2u,1u) << 5 | bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,22u,1u) << 5 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,6u), bits(b,3u,2u) << 4 | bits(b,51u,4u), bits(b,12u,2u) | bits(b,23u,1u) << 2 | bits(b,32u,1u) << 3 | bits(b,33u,1u) << 5 | bits(b,34u,1u) << 4);
            break;
        case 0x02u:
            width = 11; delta = ivec3(5, 4, 4);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,40u,1u) << 10, bits(b,15u,10u) | bits(b,49u,1u) << 10, bits(b,25u,10u) | bits(b,59u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,5u), bits(b,45u,4u), bits(b,55u,4u));
            ep[2] = ivec3(bits(b,65u,5u), bits(b,41u,4u), bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,5u), bits(b,51u,4u), bits(b,50u,1u) | bits(b,60u,1u) << 1 | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x06u:
            width = 11; delta = ivec3(4, 5, 4);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,39u,1u) << 10, bits(b,15u,10u) | bits(b,50u,1u) << 10, bits(b,25u,10u) | bits(b,59u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,4u), bits(b,45u,5u), bits(b,55u,4u));
            ep[2] = ivec3(bits(b,65u,4u), bits(b,41u,4u) | bits(b,75u,1u) << 4, bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,4u), bits(b,40u,1u) << 4 | bits(b,51u,4u), bits(b,60u,1u) << 1 | bits(b,69u,1u) | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x0au:
            width = 11; delta = ivec3(4, 4, 5);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,39u,1u) << 10, bits(b,15u,10u) | bits(b,49u,1u) << 10, bits(b,25u,10u) | bits(b,60u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,4u), bits(b,45u,4u), bits(b,55u,5u));
            ep[2] = ivec3(bits(b,65u,4u), bits(b,41u,4u), bits(b,40u,1u) << 4 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,4u), bits(b,51u,4u), bits(b,50u,1u) | bits(b,69u,2u) << 1 | bits(b,75u,1u) << 4 | bits(b,76u,1u) << 3);
            break;
        case 0x0eu:
            width = 9; delta = ivec3(5, 5, 5);
            ep[0] = ivec3(bits(b,5u,9u), bits(b,15u,9u), bits(b,25u,9u));
            ep[1] = ivec3(bits(b,35u,5u), bits(b,45u,5u), bits(b,55u,5u));
            ep[2] = ivec3(bits(b,65u,5u), bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,5u), bits(b,40u,1u) << 4 | bits(b,51u,4u), bits(b,34u,1u) << 4 | bits(b,50u,1u) | bits(b,60u,1u) << 1 | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x12u:
            width = 8; delta = ivec3(6, 5, 5);
            ep[0] = ivec3(bits(b,5u,8u), bits(b,15u,8u), bits(b,25u,8u));
            ep[1] = ivec3(bits(b,35u,6u), bits(b,45u,5u), bits(b,55u,5u));
            ep[2] = ivec3(bits(b,65u,6u), bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,6u), bits(b,13u,1u) << 4 | bits(b,51u,4u), bits(b,23u,1u) << 2 | bits(b,33u,2u) << 3 | bits(b,50u,1u) | bits(b,60u,1u) << 1);
            break;
        case 0x16u:
            width = 8; delta = ivec3(5, 6, 5);
            ep[0] = ivec3(bits(b,5u,8u), bits(b,15u,8u), bits(b,25u,8u));
            ep[1] = ivec3(bits(b,35u,5u), bits(b,45u,6u), bits(b,55u,5u));
            ep[2] = ivec3(bits(b,65u,5u), bits(b,23u,1u) << 5 | bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,5u), bits(b,33u,1u) << 5 | bits(b,40u,1u) << 4 | bits(b,51u,4u), bits(b,13u,1u) | bits(b,34u,1u) << 4 | bits(b,60u,1u) << 1 | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x1au:
            width = 8; delta = ivec3(5, 5, 6);
            ep[0] = ivec3(bits(b,5u,8u), bits(b,15u,8u), bits(b,25u,8u));
            ep[1] = ivec3(bits(b,35u,5u), bits(b,45u,5u), bits(b,55u,6u));
            ep[2] = ivec3(bits(b,65u,5u), bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,23u,1u) << 5 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,5u), bits(b,40u,1u) << 4 | bits(b,51u,4u), bits(b,13u,1u) << 1 | bits(b,33u,1u) << 5 | bits(b,34u,1u) << 4 | bits(b,50u,1u) | bits(b,70u,1u) << 2 | bits(b,76u,1u) << 3);
            break;
        case 0x1eu:
            width = 6; delta = ivec3(6, 6, 6);
            ep[0] = ivec3(bits(b,5u,6u), bits(b,15u,6u), bits(b,25u,6u));
            ep[1] = ivec3(bits(b,35u,6u), bits(b,45u,6u), bits(b,55u,6u));
            ep[2] = ivec3(bits(b,65u,6u), bits(b,21u,1u) << 5 | bits(b,24u,1u) << 4 | bits(b,41u,4u), bits(b,14u,1u) << 4 | bits(b,22u,1u) << 5 | bits(b,61u,4u));
            ep[3] = ivec3(bits(b,71u,6u), bits(b,11u,1u) << 4 | bits(b,31u,1u) << 5 | bits(b,51u,4u), bits(b,12u,2u) | bits(b,23u,1u) << 2 | bits(b,32u,1u) << 3 | bits(b,33u,1u) << 5 | bits(b,34u,1u) << 4);
            break;
        case 0x03u:
            width = 10; delta = ivec3(10, 10, 10);
            ep[0] = ivec3(bits(b,5u,10u), bits(b,15u,10u), bits(b,25u,10u));
            ep[1] = ivec3(bits(b,35u,10u), bits(b,45u,10u), bits(b,55u,10u));
            break;
        case 0x07u:
            width = 11; delta = ivec3(9, 9, 9);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,44u,1u) << 10, bits(b,15u,10u) | bits(b,54u,1u) << 10, bits(b,25u,10u) | bits(b,64u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,9u), bits(b,45u,9u), bits(b,55u,9u));
            break;
        case 0x0bu:
            width = 12; delta = ivec3(8, 8, 8);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,43u,1u) << 11 | bits(b,44u,1u) << 10, bits(b,15u,10u) | bits(b,53u,1u) << 11 | bits(b,54u,1u) << 10, bits(b,25u,10u) | bits(b,63u,1u) << 11 | bits(b,64u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,8u), bits(b,45u,8u), bits(b,55u,8u));
            break;
        case 0x0fu:
            width = 16; delta = ivec3(4, 4, 4);
            ep[0] = ivec3(bits(b,5u,10u) | bits(b,39u,1u) << 15 | bits(b,40u,1u) << 14 | bits(b,41u,1u) << 13 | bits(b,42u,1u) << 12 | bits(b,43u,1u) << 11 | bits(b,44u,1u) << 10, bits(b,15u,10u) | bits(b,49u,1u) << 15 | bits(b,50u,1u) << 14 | bits(b,51u,1u) << 13 | bits(b,52u,1u) << 12 | bits(b,53u,1u) << 11 | bits(b,54u,1u) << 10, bits(b,25u,10u) | bits(b,59u,1u) << 15 | bits(b,60u,1u) << 14 | bits(b,61u,1u) << 13 | bits(b,62u,1u) << 12 | bits(b,63u,1u) << 11 | bits(b,64u,1u) << 10);
            ep[1] = ivec3(bits(b,35u,4u), bits(b,45u,4u), bits(b,55u,4u));
            break;
        default: return vec4(0,0,0,1);
    }
    vec3 outColor;
    for (int c=0; c<3; ++c)
    {
        ivec2 pair;
        for (uint j=0u; j<2u; ++j)
        {
            uint e = 2u*s+j;
            int v = ep[e][c];
            if (e != 0u && mode != 3u && mode != 30u)
                v = (ep[0][c]+bitfieldExtract(v,0,delta[c])) & ((1<<width)-1);
            pair[j] = unquant(v,width,snorm);
        }
        int v = (pair.x*(64-w)+pair.y*w+32)>>6;
        int magnitude = (abs(v)*31) >> (snorm ? 5 : 6);
        outColor[c] = unpackHalf2x16(uint(magnitude | (v<0 ? 32768 : 0))).x;
    }
    return vec4(outColor,1);
}

vec4 decodeBlock(uvec4 b, uint i)
{
    return fmt < 145u ? bc6(b,i) : bc7(b,i);
}
)GLSL"
