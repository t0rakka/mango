R"GLSL(
// ETC and EAC store the most significant byte first, selectors in column order.
uint reverseBytes(uint x)
{
    return (x<<24) | ((x<<8)&0xff0000u) | ((x>>8)&0xff00u) | (x>>24);
}

float eac(uvec2 b, uint i, bool alpha, bool snorm)
{
    const ivec4 modifiers[] = ivec4[](
        ivec4(2,5,8,14), ivec4(2,6,9,12), ivec4(1,4,7,12), ivec4(1,3,5,12),
        ivec4(2,5,7,11), ivec4(2,6,8,10), ivec4(3,6,7,10), ivec4(2,4,7,10),
        ivec4(1,5,7,9), ivec4(1,4,7,9), ivec4(1,3,7,9), ivec4(1,4,6,9),
        ivec4(2,3,6,9), ivec4(0,1,2,9), ivec4(3,5,7,8), ivec4(2,4,6,8));
    int base = int(b.x >> 24);
    int scale = int((b.x>>20)&15u);
    uint k = bits(uvec4(b.yx,0,0),45u-3u*i,3u);
    int d = modifiers[(b.x>>16)&15u][k&3u];
    if (k < 4u) d = -1-d;
    if (alpha) return clamp(float(base+d*scale)/255.0,0.0,1.0);
    if (snorm) base = max(-127,bitfieldExtract(base,0,8));
    int v = base*8 + (snorm ? 0 : 4) + d*max(1,scale*8);
    return snorm ? clamp(float(v)/1023.0,-1.0,1.0) : clamp(float(v)/2047.0,0.0,1.0);
}

ivec3 expand676(ivec3 c)
{
    return (c << ivec3(2,1,2)) | (c >> ivec3(4,6,4));
}

ivec3 rgb444(uint c)
{
    return ivec3((uvec3(c)>>uvec3(8,4,0))&15u)*17;
}

vec4 decodeBlock(uvec4 b, uint i)
{
    uint x = i%4u, y = i/4u, j = 4u*x+y;
    b = uvec4(reverseBytes(b.x),reverseBytes(b.y),reverseBytes(b.z),reverseBytes(b.w));
    if (fmt >= 153u)
    {
        bool snorm = (fmt & 1u) == 0u;
        return vec4(eac(b.xy,j,false,snorm),fmt>=155u ? eac(b.zw,j,false,snorm) : 0.0,0,1);
    }
    bool rgba = fmt >= 151u;
    bool a1 = fmt == 149u || fmt == 150u;
    uint h = rgba ? b.z : b.x, l = rgba ? b.w : b.y;
    bool diff = (h&2u)!=0u;
    bool punch = a1 && !diff;
    uint k = ((l>>j)&1u) | ((l>>(15u+j))&2u);
    ivec3 raw = ivec3((uvec3(h)>>uvec3(24,16,8))&255u);
    ivec3 a = raw>>3;
    ivec3 z = a + bitfieldExtract(raw,0,3);
    bvec3 overflow = greaterThan(uvec3(z),uvec3(31));
    const int dist[] = int[](3,6,11,16,23,32,41,64);
    ivec3 color;
    if ((!a1 && !diff) || !any(overflow))
    {
        const int modTable[] = int[](2,8,5,17,9,29,13,42,18,60,24,80,33,106,47,183);
        bool second = ((h&1u)!=0u ? y : x) >= 2u;
        uint table = (h>>(second ? 2 : 5))&7u;
        int d = punch && k==0u ? 0 : modTable[2u*table+(k&1u)];
        color = second ? z : a;
        color = diff || a1 ? (color<<3)|(color>>2) : ((second ? raw : raw>>4)&15)*17;
        color += k<2u ? d : -d;
    }
    else if (overflow.r) // T
    {
        int d = dist[((h>>1)&6u)|(h&1u)];
        color = k==0u ? rgb444(((h>>17)&0xc00u)|((h>>16)&0x300u)|(h>>16&255u))
                      : rgb444(h>>4) + (2-int(k))*d;
    }
    else if (overflow.g) // H
    {
        uint c0 = ((h>>19)&0xfe0u)|((h>>16)&0x18u)|((h>>15)&7u);
        uint c1 = (h>>3)&4095u;
        int d = dist[(h&4u)|((h&1u)<<1)|uint(c0>=c1)];
        color = rgb444(k<2u ? c0 : c1) + ((k&1u)==0u ? d : -d);
    }
    else // Planar
    {
        ivec3 o = expand676(ivec3((h>>25)&63u,((h>>18)&64u)|((h>>17)&63u),
            ((h>>11)&32u)|((h>>8)&24u)|((h>>7)&7u)));
        ivec3 u = expand676(ivec3(((h>>1)&62u)|(h&1u),l>>25,(l>>19)&63u));
        ivec3 v = expand676(ivec3((l>>13)&63u,(l>>6)&127u,l&63u));
        color = o + ((int(x)*(u-o)+int(y)*(v-o)+2)>>2);
        punch = false;
    }
    if (punch && k==2u) return vec4(0);
    return vec4(vec3(clamp(color,0,255))/255.0,rgba ? eac(b.xy,j,true,false) : 1.0);
}
)GLSL"
