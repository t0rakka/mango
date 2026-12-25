R"GLSL(
// SPDX-License-Identifier: Apache-2.0
// ASTC 2D decode adapted from Arm astcenc (source/external/astc).
// Copyright 2011-2024 Arm Limited
const vec4 invalidBlock = vec4(1,0,1,1);

// Integer sequence coding. Quantizers cycle through quint, trit and
// binary encodings after the initial binary quantizer.
uint sequenceBits(uint q, uint count)
{
    if (q==0u) return count;
    if (q%3u==1u) return (q/3u)*count + (8u*count+4u)/5u;
    if (q%3u==0u) return (q/3u-1u)*count + (7u*count+2u)/3u;
    return (q/3u+2u)*count;
}

uint integerAt(uvec4 b, uint start, uint q, uint count, uint index)
{
    if (q==0u || q%3u==2u)
    {
        uint width = sequenceBits(q,1u);
        return bits(b,start+index*width,width);
    }
    bool trit = q%3u==1u;
    uint width = trit ? q/3u : q/3u-1u;
    uint span = trit ? 5u : 3u;
    uint first = index-index%span;
    uint value = bits(b,start+sequenceBits(q,index),width);
    uint group = 0u;
    for (uint j=first; j<min(first+span,count); ++j)
    {
        uint pos = sequenceBits(q,j)+width;
        uint length = sequenceBits(q,j+1u)-pos;
        group |= bits(b,start+pos,length) << (pos-width*(j+1u)-(first/span)*(trit ? 8u : 7u));
    }
    uint digits = trit ? trits[group>>1] : quints[group>>1];
    digits >>= (group&1u)*16u + (index-first)*(trit ? 2u : 3u);
    return value | ((digits & (trit ? 3u : 7u)) << width);
}

uint partitionAt(uint seed, uint count, uvec2 p)
{
    if (count==1u) return 0u;
    if (bw*bh<32u) p*=2u;
    seed += (count-1u)*1024u;
    uint r = seed*0xeede0891u;
    r ^= r>>5;
    r += r<<16;
    r ^= r>>7;
    r ^= r>>3;
    r ^= r<<6;
    r ^= r>>17;
    uvec4 x = (uvec4(r)>>uvec4(0,8,16,24))&15u;
    uvec4 y = (uvec4(r)>>uvec4(4,12,20,28))&15u;
    uint a = (seed&2u)!=0u ? 4u : 5u;
    uint b = count==3u ? 6u : 5u;
    x = (x*x)>>((seed&1u)!=0u ? a : b);
    y = (y*y)>>((seed&1u)!=0u ? b : a);
    uvec4 score = (x*p.x + y*p.y + (uvec4(r)>>uvec4(14,10,6,2)))&63u;
    uint best = 0u;
    for (uint j=1u; j<count; ++j)
        if (score[j]>score[best]) best=j;
    return best;
}

uvec2 weightGrid(uint mode, out uint q, out uint planes)
{
    uint a = (mode>>5)&3u, b = (mode>>7)&3u;
    uint high = (mode>>9)&1u;
    planes = 1u+((mode>>10)&1u);
    uint m = mode&3u, n = (mode>>2)&3u;
    uvec2 grid;
    if (m!=0u)
    {
        if (n==0u) grid=uvec2(b+4u,a+2u);
        if (n==1u) grid=uvec2(b+8u,a+2u);
        if (n==2u) grid=uvec2(a+2u,b+8u);
        if (n==3u) grid=b>=2u ? uvec2(b,a+2u) : uvec2(a+2u,b+6u);
    }
    else
    {
        m=n;
        if (m==0u || (b==3u && a>=2u)) return uvec2(0);
        if (b==0u) grid=uvec2(12,a+2u);
        if (b==1u) grid=uvec2(a+2u,12);
        if (b==2u)
        {
            grid=uvec2(a+6u,6u+((mode>>9)&3u));
            planes=1u;
            high=0u;
        }
        if (b==3u) grid=a==0u ? uvec2(6,10) : uvec2(10,6);
    }
    q = 2u*(m-1u)+((mode>>4)&1u)+6u*high;
    return grid;
}

ivec4 interpolateWeights(uvec4 b, uvec2 p, uvec2 grid, uint q, uint planes, uint component)
{
    uvec2 size = uvec2(bw,bh);
    uvec2 pos = (((1024u+size/2u)/(size-1u))*p*(grid-1u)+32u)>>6;
    uint first = (pos.x>>4)+(pos.y>>4)*grid.x;
    uvec4 idx = first+uvec4(0,1,grid.x,grid.x+1u);
    ivec2 f = ivec2(pos&15u);
    int xy = (f.x*f.y+8)>>4;
    ivec4 coeff = ivec4(16-f.x-f.y+xy,f.x-xy,f.y-xy,xy);
    ivec4 result;
    uint count = grid.x*grid.y*planes;
    for (uint plane=0u; plane<planes; ++plane)
    {
        int sum=8;
        for (int j=0; j<4; ++j)
        {
            if (coeff[j]==0) continue;
            uint k = weightOffset[q]+integerAt(b,0u,q,count,idx[j]*planes+plane);
            sum += coeff[j]*int((weightTable[k>>2]>>((k&3u)*8u))&255u);
        }
        if (plane==0u) result=ivec4(sum>>4);
        else result[component]=sum>>4;
    }
    return result;
}

void ldrEndpoints(int v[8], uint m, out ivec4 a, out ivec4 z)
{
    if (m==6u || m==10u)
    {
        z=ivec4(v[0],v[1],v[2],m==6u ? 255 : v[5]);
        a=ivec4((z.rgb*v[3])>>8,m==6u ? 255 : v[4]);
        return;
    }
    a=ivec4(v[0],v[2],v[4],v[6]);
    z=ivec4(v[1],v[3],v[5],v[7]);
    if (m==1u)
    {
        a.r=(a.r>>2)|(z.r&192);
        z.r=a.r+(z.r&63);
    }
    else if ((m&1u)!=0u)
    {
        a=(a>>1)|(z&128);
        z=a+(bitfieldExtract(z,0,7)>>1);
    }
    if (m<6u)
    {
        a=a.rrrg;
        z=z.rrrg;
    }
    else if (a.r+a.g+a.b>z.r+z.g+z.b)
    {
        a.rg=(a.rg+a.b)>>1;
        z.rg=(z.rg+z.b)>>1;
        ivec4 t=a; a=z; z=t;
    }
    if (m<4u || m==8u || m==9u) { a.a=255; z.a=255; }
    a=clamp(a,0,255);
    z=clamp(z,0,255);
}

ivec3 majorFirst(ivec3 v, int major)
{
    return major==1 ? v.grb : major==2 ? v.bgr : v;
}

void hdrScale(int v[8], out ivec3 a, out ivec3 z)
{
    int code=(v[0]>>6)|((v[1]>>7)<<2)|((v[2]>>7)<<3);
    int major=code<12 ? code>>2 : code==15 ? 0 : code&3;
    int mode=code<12 ? code&3 : code==15 ? 5 : 4;
    int mask=1<<mode;
    int red=v[0]&63;
    ivec2 gb=ivec2(v[1],v[2]);
    int scale=v[3]&31;
    if ((mask&0x3d)!=0) scale|=v[3]&32;
    if ((mask&0x2d)!=0) scale|=v[3]&64;
    if (mode==2) scale|=v[3]&128;
    red|=mode==2 ? (v[2]&32)<<1 : (v[3]&128)>>1;
    if (mode<4) red|=(v[2]&64)<<1;
    if (mode==4) red|=(v[3]&64)<<1;
    if (mode==0 || mode==2) red|=(v[1]&96)<<3;
    if (mode==1 || mode==3) red|=(v[1]&64)<<2;
    if (mode==1) red|=(v[3]&96)<<4;
    if (mode==0) red|=(v[2]&32)<<5;
    gb &= mode>=4 ? 127 : (mode==1 || mode==3) ? 63 : 31;
    int shift=max(1,mode);
    z=majorFirst(ivec3(red,mode==5 ? gb : red-gb),major)<<shift;
    a=max(z-(scale<<shift),0);
    z=max(z,0);
}

void hdrRgb(int v[8], out ivec3 lo, out ivec3 hi)
{
    int mode=(v[1]>>7)|((v[2]>>7)<<1)|((v[3]>>7)<<2);
    int major=(v[4]>>7)|((v[5]>>7)<<1);
    if (major==3)
    {
        lo=ivec3(v[0]<<4,v[2]<<4,(v[4]&127)<<5);
        hi=ivec3(v[1]<<4,v[3]<<4,(v[5]&127)<<5);
        return;
    }
    int a=v[0]|((v[1]&64)<<2);
    ivec2 b=ivec2(v[2],v[3])&63;
    int c=v[1]&63;
    const int widths[]=int[](7,6,7,6,5,6,5,6);
    ivec2 d=bitfieldExtract(ivec2(v[4],v[5]),0,widths[mode]);
    int mask=1<<mode;
    if ((mask&0xa4)!=0) a|=(v[2]&64)<<3;
    if (mode==3) a|=(v[4]&64)<<3;
    if ((mask&0x50)!=0) a|=((v[4]&32)<<4)|((v[5]&32)<<5);
    if ((mask&0xa0)!=0) a|=(v[3]&64)<<4;
    if ((mask&0xc0)!=0) a|=(v[4]&64)<<5;
    if (mode==2) c|=v[3]&64;
    if ((mask&0xe8)!=0) c|=v[5]&64;
    if (mode==5) c|=(v[4]&64)<<1;
    if ((mask&0x5b)!=0) b|=ivec2(v[2],v[3])&64;
    if ((mask&0x12)!=0) b|=(ivec2(v[4],v[5])&64)<<1;
    int shift=3-(mode>>1);
    hi=clamp(majorFirst(ivec3(a,a-b),major)<<shift,0,4095);
    lo=clamp(majorFirst(ivec3(a-c,a-b-c-d),major)<<shift,0,4095);
}

float lns(int v)
{
    int m=v&2047;
    int t=m<512 ? m*3 : m<1536 ? m*4-512 : m*5-2048;
    return unpackHalf2x16(uint(min(((v>>11)<<10)|(t>>3),31743))).x;
}

vec4 hdrColor(int v[8], uint m, ivec4 w)
{
    ivec4 a=ivec4(0x780), z=a;
    if (m==2u)
    {
        a.rgb=ivec3(v[0]<=v[1] ? v[0]*16 : v[1]*16+8);
        z.rgb=ivec3(v[0]<=v[1] ? v[1]*16 : v[0]*16-8);
    }
    else if (m==3u)
    {
        int shift=v[0]>=128 ? 2 : 1;
        int mask=v[0]>=128 ? 31 : 15;
        a.rgb=ivec3(((v[1]&~mask)<<4)|((v[0]&127)<<shift));
        z.rgb=min(a.rgb+((v[1]&mask)<<shift),4095);
    }
    else if (m==7u) hdrScale(v,a.rgb,z.rgb);
    else hdrRgb(v,a.rgb,z.rgb);
    if (m==15u)
    {
        int mode=(v[6]>>7)|((v[7]>>7)<<1);
        a.a=(v[6]&127)<<5;
        z.a=(v[7]&127)<<5;
        if (mode!=3)
        {
            a.a=((v[6]&127)|(((v[7]&127)<<(mode+1))&0x780))<<(4-mode);
            z.a=clamp(a.a+(bitfieldExtract(v[7],0,6-mode)<<(4-mode)),0,4095);
        }
    }
    ivec4 c=((a<<4)*(64-w)+(z<<4)*w+32)>>6;
    float alpha=m==14u ? mix(float(v[6]),float(v[7]),float(w.a)/64.0)/255.0 : lns(c.a);
    return vec4(lns(c.r),lns(c.g),lns(c.b),alpha);
}

vec4 decodeBlock(uvec4 b, uint i)
{
    bool hdr=fmt>=1000066000u;
    uint mode=b.x&2047u;
    if ((mode&511u)==508u)
    {
        if ((b.x&3072u)!=3072u) return invalidBlock;
        if ((mode&512u)!=0u)
            return hdr ? vec4(unpackHalf2x16(b.z),unpackHalf2x16(b.w)) : invalidBlock;
        return vec4(unpackUnorm2x16(b.z),unpackUnorm2x16(b.w));
    }
    uint planes,q;
    uvec2 grid=weightGrid(mode,q,planes);
    if (grid.x==0u || grid.x>bw || grid.y>bh) return invalidBlock;
    uint weights=grid.x*grid.y*planes;
    uint length=sequenceBits(q,weights);
    uint n=bits(b,11u,2u)+1u;
    if (weights>64u || length<24u || length>96u || (planes==2u && n==4u)) return invalidBlock;
    uvec2 p=uvec2(i%bw,i/bw);
    uint part=partitionAt(bits(b,13u,10u),n,p);
    uint top=128u-length;
    uint start=n==1u ? 17u : 29u;
    uint cem=n==1u ? bits(b,13u,4u) : bits(b,25u,4u);
    uint base=n==1u ? 0u : bits(b,23u,2u);
    uint code=0u;
    if (base!=0u)
    {
        uint extra=3u*n-4u;
        top-=extra;
        code=bits(b,23u,6u)|(bits(b,top,extra)<<6);
    }
    uint count=0u, first=0u, m=0u;
    for (uint j=0u; j<n; ++j)
    {
        if (base!=0u)
            cem=((base-1u+((code>>(2u+j))&1u))<<2)|((code>>(2u+n+2u*j))&3u);
        if (j==part) { first=count; m=cem; }
        count+=2u+2u*(cem>>2);
    }
    uint component=0u;
    if (planes==2u) { top-=2u; component=bits(b,top,2u); }
    if (count>18u || top<start+sequenceBits(4u,count)) return invalidBlock;
    uint cq=20u;
    while (cq>4u && sequenceBits(cq,count)>top-start) --cq;
    int v[8];
    for (uint j=0u; j<8u; ++j)
    {
        v[j]=0;
        if (j>=2u+2u*(m>>2)) continue;
        uint k=colorOffset[cq-4u]+integerAt(b,start,cq,count,first+j);
        v[j]=int((colorTable[k>>2]>>((k&3u)*8u))&255u);
    }
    ivec4 w=interpolateWeights(bitfieldReverse(b.wzyx),p,grid,q,planes,component);
    if (m==2u || m==3u || m==7u || m==11u || m>=14u)
        return hdr ? hdrColor(v,m,w) : invalidBlock;
    ivec4 a,z;
    ldrEndpoints(v,m,a,z);
    if (!hdr && (fmt&1u)==0u)
    {
        a=(a<<8)+128;
        z=(z<<8)+128;
    }
    else { a*=257; z*=257; }
    ivec4 result=(a*(64-w)+z*w+32)>>6;
    return hdr ? vec4(result)/65535.0 : vec4(result>>8)/255.0;
}
)GLSL"
