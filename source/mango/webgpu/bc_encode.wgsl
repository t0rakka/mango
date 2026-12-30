// One invocation per 4x4 block. The storage buffer layout also satisfies
// copyBufferToTexture's 256-byte pitch. No pixel or block readback is needed.
override mode: u32;
override srgb: bool;
override punch: bool;
@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var<storage, read_write> blocks: array<u32>;
var<private> pixels: array<vec4f, 16>;

fn rgb565(c: vec3f) -> u32 {
    let v = vec3u(round(c * vec3f(31,63,31)));
    return (v.r<<11u) | (v.g<<5u) | v.b;
}

fn expand565(c: u32) -> vec3f {
    return vec3f(f32(c>>11u)/31.0, f32((c>>5u)&63u)/63.0, f32(c&31u)/31.0);
}

// BC1, also the color half of BC2/BC3. Transparent texels do not
// contribute to endpoints. Only BC1 uses the three-color palette.
fn color(lo: vec3f, hi: vec3f, transparent: bool) -> vec2u {
    let x = rgb565(lo);
    let y = rgb565(hi);
    var a = max(x,y);
    var b = min(x,y);
    if transparent { a = min(x,y); b = max(x,y); }
    let ca = expand565(a);
    let cb = expand565(b);
    let v = cb-ca;
    let scale = select(3.0,2.0,transparent) / max(dot(v,v),1e-10);
    var indices = 0u;
    for (var i = 0u; i < 16u; i++) {
        let t = u32(round(max(0.0,dot(pixels[i].rgb-ca,v)*scale)));
        var k = select(1u,t+1u,t < select(3u,2u,transparent));
        if t == 0u { k = 0u; }
        if transparent && pixels[i].a < 0.5 { k = 3u; }
        indices |= k << (i*2u);
    }
    return vec2u(a | (b<<16u),indices);
}

// BC4, each half of BC5 and BC3 alpha. Store the larger endpoint first
// to select the eight-entry palette. Selector 5 straddles the word boundary.
fn channel(c: u32) -> vec2u {
    var low = 1.0;
    var high = 0.0;
    for (var i = 0u; i < 16u; i++) {
        low = min(low,pixels[i][c]);
        high = max(high,pixels[i][c]);
    }
    let a = round(high*255.0);
    let b = round(low*255.0);
    var pair = vec2u(u32(a) | (u32(b)<<8u),0);
    for (var i = 0u; i < 16u; i++) {
        let t = u32(round(clamp((a-pixels[i][c]*255.0)*7.0/max(a-b,1.0),0.0,7.0)));
        let k = select(select(t+1u,1u,t==7u),0u,t==0u);
        let bit = 16u+3u*i;
        if bit < 32u { pair.x |= k << bit; }
        if bit == 31u { pair.y |= k >> 1u; }
        if bit >= 32u { pair.y |= k << (bit-32u); }
    }
    return pair;
}

fn halfCodes(c: vec3f) -> vec3f {
    let xy = pack2x16float(c.xy);
    return vec3f(vec3u(xy&65535u,xy>>16u,pack2x16float(vec2f(c.z,0))));
}

// Mode 6 uses a common low bit per RGBA endpoint. Keep opaque alpha exact.
fn endpoint(c: vec4f) -> vec4u {
    let v = c*255.0;
    let even = min(round(v*0.5)*2.0,vec4f(254));
    let odd = max(round((v-1.0)*0.5)*2.0+1.0,vec4f(1));
    return vec4u(select(even,odd,c.a==1.0 || dot(odd-v,odd-v)<dot(even-v,even-v)));
}

// BC7 mode 6 and unsigned BC6H mode 11 share one subset and 4-bit
// selectors. Texel zero has only three bits, so swap endpoints if needed.
fn singleSubset(lo: vec4f, hi: vec4f) -> vec4u {
    var a = lo;
    var b = hi;
    let axis = b-a;
    let scale = 15.0 / max(dot(axis,axis),1e-10);
    var idx = vec2u(0);
    for (var i = 0u; i < 16u; i++) {
        let t = u32(round(clamp(dot(pixels[i]-a,axis)*scale,0.0,15.0)));
        idx[i/8u] |= t << (4u*(i%8u));
    }
    if (idx.x & 8u) != 0u {
        a = hi;
        b = lo;
        idx = ~idx;
    }
    idx.x = (idx.x & 0xfffffff0u) | ((idx.x & 7u)<<1u);
    if mode == 6u {
        let x = vec3u(min(a.rgb/31.0, vec3f(1023)));
        let y = vec3u(min(b.rgb/31.0, vec3f(1023)));
        return vec4u(3u | (x.r<<5u) | (x.g<<15u) | (x.b<<25u),
                     (x.b>>7u) | (y.r<<3u) | (y.g<<13u) | (y.b<<23u),
                     (y.b>>9u) | idx.x, idx.y);
    }
    let x = endpoint(a);
    let y = endpoint(b);
    let u = x >> vec4u(1);
    let v = y >> vec4u(1);
    return vec4u(64u | (u.r<<7u) | (v.r<<14u) | (u.g<<21u) | (v.g<<28u),
                 (v.g>>4u) | (u.b<<3u) | (v.b<<10u) | (u.a<<17u) | (v.a<<24u) | (x.r<<31u),
                 (y.r&1u) | idx.x, idx.y);
}

@compute @workgroup_size(8,8)
fn encode(@builtin(global_invocation_id) id: vec3u) {
    let dims = textureDimensions(source,0);
    let size = (dims + 3u) / 4u;
    if any(id.xy >= size) { return; }
    let words = select(4u,2u,mode==1u || mode==4u);
    let pitch = ((size.x*words+63u)/64u)*64u;
    let offset = id.y*pitch + id.x*words;
    var mean = vec4f(0);
    var count = 0.0;
    for (var i = 0u; i < 16u; i++) {
        let p = textureLoad(source, min(id.xy*4u+vec2u(i%4u,i/4u), dims-1u), 0);
        var c = clamp(p,vec4f(0),vec4f(1));
        if srgb {
            let rgb = select(1.055*pow(c.rgb,vec3f(1.0/2.4))-0.055,12.92*c.rgb,c.rgb<=vec3f(0.0031308));
            c = vec4f(rgb,c.a);
        }
        if mode == 6u { c = vec4f(halfCodes(clamp(p.rgb,vec3f(0),vec3f(65504))),1); }
        pixels[i] = c;
        if punch && c.a < 0.5 { continue; }
        mean += c;
        count += 1.0;
    }
    if mode == 4u || mode == 5u {
        let r = channel(0u);
        blocks[offset] = r.x;
        blocks[offset+1u] = r.y;
        if mode == 5u {
            let g = channel(1u);
            blocks[offset+2u] = g.x;
            blocks[offset+3u] = g.y;
        }
        return;
    }
    // Fit a line through the mean and the farthest sample. Project onto
    // this line to find endpoints, including opposite channel gradients.
    mean /= max(count,1.0);
    var axis = vec4f(0);
    for (var i = 0u; i < 16u; i++) {
        if punch && pixels[i].a < 0.5 { continue; }
        var v = pixels[i]-mean;
        if mode != 7u { v.a = 0.0; }
        if dot(v,v)>dot(axis,axis) { axis = v; }
    }
    let norm = max(dot(axis,axis),1e-10);
    var low = 0.0;
    var high = 0.0;
    for (var i = 0u; i < 16u; i++) {
        if punch && pixels[i].a < 0.5 { continue; }
        let d = dot(pixels[i]-mean,axis)/norm;
        low = min(low,d);
        high = max(high,d);
    }
    let ceiling = vec4f(select(1.0,31743.0,mode==6u));
    let lo = clamp(mean+axis*low,vec4f(0),ceiling);
    let hi = clamp(mean+axis*high,vec4f(0),ceiling);
    var result: vec4u;
    if mode >= 6u {
        result = singleSubset(lo,hi);
    } else {
        let rgb = color(lo.rgb,hi.rgb,punch && count<16.0);
        if mode == 1u {
            blocks[offset] = rgb.x;
            blocks[offset+1u] = rgb.y;
            return;
        }
        var alpha = vec2u(0);
        if mode == 2u {
            for (var i = 0u; i < 16u; i++) {
                alpha[i/8u] |= u32(round(pixels[i].a*15.0)) << (4u*(i%8u));
            }
        } else {
            alpha = channel(3u);
        }
        result = vec4u(alpha,rgb);
    }
    for (var i = 0u; i < 4u; i++) { blocks[offset+i] = result[i]; }
}
