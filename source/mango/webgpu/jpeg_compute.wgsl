// Port of the Vulkan JPEG decoder. Frame and Huffman tables share one
// binding so that all stages fit WebGPU's eight storage buffer budget.
struct Frame {
    width: u32, height: u32, xmcu: u32, nmcu: u32,
    xb: u32, yb: u32, bpm: u32, nch: u32,
    segments: u32, dc: u32, ac: u32, qt: u32,
    quant: array<i32, 256>,
    maxc: array<i32, 144>,
    voff: array<i32, 144>,
    hv: array<u32, 512>,
    lut: array<u32, 4096>,
    // Four words per chunk, four per segment, then a restart bitmap.
    indices: array<u32>,
}
struct Walk {
    start: vec2u, finish: vec2u, count: u32, first: u32,
}
struct Status {
    verified: atomic<u32>, errors: atomic<u32>,
}
@group(0) @binding(0) var<storage, read> f: Frame;
@group(0) @binding(1) var<storage, read> words: array<u32>;
@group(0) @binding(2) var<storage, read_write> walks: array<Walk>;
@group(0) @binding(3) var<storage, read_write> coef: array<u32>;
@group(0) @binding(4) var<storage, read_write> delta: array<i32>;
@group(0) @binding(5) var<storage, read_write> totals: array<vec4i>;
@group(0) @binding(6) var<storage, read_write> status: Status;
@group(0) @binding(7) var outputImage: texture_storage_2d<rgba8unorm, write>;

fn peek(pos: u32) -> u32 {
    let i = pos >> 5u;
    let n = pos & 31u;
    return (words[i] << n) | select(words[i+1u] >> (32u-n), 0u, n == 0u);
}

// Packed entry: bits consumed, magnitude width, zigzag advance.
// The short-code table is identical to the Vulkan decoder's 10-bit LUT.
fn symbol(bits: u32, b: u32, dc: bool) -> u32 {
    let table = (select(f.ac, f.dc, dc) >> (3u*b)) & 7u;
    let idx = table * 1024u + (bits >> 22u);
    let entry = (f.lut[idx/2u] >> ((idx & 1u)*16u)) & 65535u;
    if entry != 0u { return entry; }
    for (var n = 11u; n <= 16u; n++) {
        let code = i32(bits >> (32u-n));
        let index = table * 18u + n;
        if code <= f.maxc[index] {
            let k = table * 256u + u32(code + f.voff[index]);
            let v = (f.hv[k/4u] >> ((k & 3u)*8u)) & 255u;
            let size = v & 15u;
            let run = v >> 4u;
            let advance = select(select(64u, run+1u, size != 0u || run == 15u), 1u, dc);
            return (n+size) | (size << 5u) | (advance << 9u);
        }
    }
    // A speculative walk can start mid-code. Mark invalid entries for the
    // final coefficient pass only. Advance even on a bad prefix.
    return 0x80000010u | (select(64u, 1u, dc) << 9u);
}

// State at a symbol boundary: bit position, block within MCU and zigzag
// cursor. Start optimistically, then correct from the previous chunk.
// Alternating banks replace cross-workgroup reads of concurrently written data.
fn walk(i: u32, bank: u32, seed: bool) {
    if i >= f.nch { return; }
    let base = i*4u;
    let stop = f.indices[base+1u];
    let prev = (1u-bank)*f.nch+i;
    let dst = bank*f.nch+i;
    var start = vec2u(f.indices[base], 0);
    if !seed {
        if f.indices[base+2u] == 0u { start = walks[prev-1u].finish; }
        if all(start == walks[prev].start) {
            walks[dst] = walks[prev];
            return;
        }
    }
    var pos = start.x;
    var b = start.y >> 8u;
    var z = start.y & 255u;
    var count = 0u;
    while pos < stop {
        let h = symbol(peek(pos), b, z == 0u);
        pos += h & 31u;
        z += (h >> 9u) & 127u;
        if z >= 64u {
            z = 0u;
            b = select(b+1u, 0u, b+1u == f.bpm);
            count++;
        }
    }
    walks[dst] = Walk(start, vec2u(pos, (b << 8u) | z), count, 0u);
}

@compute @workgroup_size(64)
fn seedWalk(@builtin(global_invocation_id) id: vec3u) { walk(id.x, 0u, true); }
@compute @workgroup_size(64)
fn oddWalk(@builtin(global_invocation_id) id: vec3u) { walk(id.x, 1u, false); }
@compute @workgroup_size(64)
fn evenWalk(@builtin(global_invocation_id) id: vec3u) { walk(id.x, 0u, false); }

// One workgroup per restart interval. Each lane scans four chunks, then
// the group scans the lane totals and carries the sum into the next tile.
var<workgroup> counts: array<u32, 256>;
var<workgroup> bounds: vec2u;
@compute @workgroup_size(256)
fn prefix(@builtin(workgroup_id) g: vec3u, @builtin(local_invocation_index) t: u32) {
    let p = (f.nch + g.x)*4u;
    if t == 0u { bounds = vec2u(f.indices[p], f.indices[p+1u]); }
    let range = workgroupUniformLoad(&bounds);
    var block = f.indices[p+2u];
    for (var tile = range.x; tile < range.y; tile += 1024u) {
        let start = tile + t*4u;
        let end = min(start+4u, range.y);
        var offsets = vec4u(0);
        var n = 0u;
        for (var i = start; i < end; i++) {
            if i > range.x && any(walks[i].start != walks[i-1u].finish) {
                atomicStore(&status.errors, 1u);
            }
            offsets[i-start] = n;
            n += walks[i].count;
        }
        workgroupBarrier();
        counts[t] = n;
        workgroupBarrier();
        for (var step = 1u; step < 256u; step *= 2u) {
            if t >= step { n += counts[t-step]; }
            workgroupBarrier();
            counts[t] = n;
            workgroupBarrier();
        }
        var first = block;
        if t > 0u { first += counts[t-1u]; }
        for (var i = start; i < end; i++) { walks[i].first = first + offsets[i-start]; }
        block += counts[255];
    }
    if t == 0u && block == f.indices[p+3u] { atomicAdd(&status.verified, 1u); }
}

// The chunk containing the DC symbol owns the entire block. Finish its
// last block across the boundary and skip any leading partial block.
// AC coefficients are signed 16-bit pairs in spectral order. Host code clears
// the coefficient buffer, so zero runs require no writes.
@compute @workgroup_size(64)
fn writeBlocks(@builtin(global_invocation_id) id: vec3u) {
    let i = id.x;
    if i >= f.nch || atomicLoad(&status.verified) != f.segments || atomicLoad(&status.errors) != 0u { return; }
    let w = walks[i];
    var pos = w.start.x;
    var b = w.start.y >> 8u;
    var z = w.start.y & 255u;
    var block = w.first;
    // A block belongs to one lane. Its two halfwords arrive consecutively
    // when both are nonzero, so merge them without a storage read.
    var prevIndex = 0xffffffffu;
    var prevValue = 0u;
    var skip = z != 0u;
    let limit = f.indices[i*4u+3u];
    let stop = f.indices[i*4u+1u];
    while block < limit && (pos < stop || z != 0u) {
        let bits = peek(pos);
        let h = symbol(bits, b, z == 0u);
        let n = h & 31u;
        let size = (h >> 5u) & 15u;
        let advance = (h >> 9u) & 127u;
        if (h >> 31u) != 0u || (advance != 64u && z+advance > 64u) {
            atomicAdd(&status.errors, 1u);
            return;
        }
        if size != 0u && !skip {
            let v = i32((bits << (n-size)) >> (32u-size));
            let value = select(v - (1 << size) + 1, v, v >= (1 << (size-1u)));
            if z == 0u {
                delta[block] = value;
            } else {
                let k = z + advance - 1u;
                let index = block*32u + k/2u;
                let bits16 = (u32(value) & 65535u) << (16u*(k & 1u));
                coef[index] = bits16 | select(0u, prevValue, index == prevIndex);
                prevIndex = index;
                prevValue = bits16;
            }
        }
        pos += n;
        z += advance;
        if z >= 64u {
            z = 0u;
            skip = false;
            block++;
            b = select(b+1u, 0u, b+1u == f.bpm);
        }
    }
}

// Segmented DC scan. x records a restart, yzw hold the three predictors.
fn combine(a: vec4i, b: vec4i) -> vec4i {
    return select(vec4i(a.x, a.yzw+b.yzw), b, b.x != 0);
}
fn restart(m: u32) -> bool {
    let mask = f.indices[(f.nch+f.segments)*4u + m/32u];
    return (mask & (1u << (m & 31u))) != 0u;
}
fn component(b: u32) -> u32 {
    return select(0u, b + 3u - f.bpm, b+2u >= f.bpm && f.bpm > 1u);
}
var<workgroup> sums: array<vec4i, 128>;
fn dcScan(t: u32, g: u32, write: bool) {
    let begin = g*512u+t*4u;
    let end = min(begin+4u, f.nmcu);
    var acc = vec4i(0);
    for (var m = begin; m < end; m++) {
        if restart(m) { acc = vec4i(1,0,0,0); }
        for (var b = 0u; b < f.bpm; b++) {
            acc[1u+component(b)] += delta[m*f.bpm+b];
        }
    }
    sums[t] = acc;
    workgroupBarrier();
    for (var step = 1u; step < 128u; step *= 2u) {
        var v = sums[t];
        if t >= step { v = combine(sums[t-step], v); }
        workgroupBarrier();
        sums[t] = v;
        workgroupBarrier();
    }
    if !write {
        if t == 127u { totals[g] = sums[t]; }
        return;
    }
    var carry = totals[g];
    if t > 0u { carry = combine(carry, sums[t-1u]); }
    for (var m = begin; m < end; m++) {
        if restart(m) { carry = vec4i(1,0,0,0); }
        for (var b = 0u; b < f.bpm; b++) {
            let k = m*f.bpm+b;
            let c = 1u+component(b);
            carry[c] += delta[k];
            delta[k] = carry[c];
        }
    }
}

@compute @workgroup_size(128)
fn dcLocal(@builtin(local_invocation_index) t: u32, @builtin(workgroup_id) g: vec3u) {
    dcScan(t, g.x, false);
}
@compute @workgroup_size(1)
fn dcGroups() {
    var carry = vec4i(0);
    for (var i = 0u; i < (f.nmcu+511u)/512u; i++) {
        let v = totals[i];
        totals[i] = carry;
        carry = combine(carry, v);
    }
}
@compute @workgroup_size(128)
fn dcWrite(@builtin(local_invocation_index) t: u32, @builtin(workgroup_id) g: vec3u) {
    dcScan(t, g.x, true);
}

// One workgroup per MCU, eight lanes per 8x8 block. The ninth word in
// each row keeps column reads from repeatedly hitting the same bank.
const zigzag = array<u32, 64>(
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
);
var<workgroup> samples: array<i32, 8*72>;

// Same fixed-point butterfly and rounding as the Vulkan full-size iDCT.
fn transform(s: array<i32,8>, bias: i32, shift: u32) -> array<i32,8> {
    let n = (s[2]+s[6])*2217;
    let t2 = n - s[6]*7567;
    let t3 = n + s[2]*3135;
    let t0 = ((s[0]+s[4]) << 12u) + bias;
    let t1 = ((s[0]-s[4]) << 12u) + bias;
    let x = vec4i(t0+t3, t1+t2, t1-t2, t0-t3);
    let p5 = (s[7]+s[3]+s[5]+s[1])*4816;
    let p1 = p5 - (s[7]+s[1])*3685;
    let p2 = p5 - (s[5]+s[3])*10497;
    let p3 = (s[7]+s[3])*(-8034);
    let p4 = (s[5]+s[1])*(-1597);
    let y = vec4i(p1+p4+s[1]*6149, p2+p3+s[3]*12586,
                  p2+p4+s[5]*8410, p1+p3+s[7]*1223);
    let a = (x+y) >> vec4u(shift);
    let b = (x-y) >> vec4u(shift);
    return array<i32,8>(a.x,a.y,a.z,a.w,b.w,b.z,b.y,b.x);
}

fn reconstruct(lane: u32, g: vec3u, lanes: u32) {
    let m = g.y*f.xmcu + g.x;
    let b = lane/8u;
    let col = lane%8u;
    let base = b*72u;
    if b < f.bpm {
        let block = m*f.bpm+b;
        let q = ((f.qt >> (2u*b)) & 3u)*64u;
        for (var k = 0u; k < 4u; k++) {
            let pair = coef[block*32u+col*4u+k];
            let j = col*8u+2u*k;
            let z0 = zigzag[j];
            let z1 = zigzag[j+1u];
            let a = select(i32(pair << 16u) >> 16u, delta[block], j == 0u);
            samples[base+z0+z0/8u] = a*f.quant[q+z0];
            samples[base+z1+z1/8u] = (i32(pair) >> 16u)*f.quant[q+z1];
        }
    }
    workgroupBarrier();
    var s: array<i32,8>;
    for (var i = 0u; i < 8u; i++) { s[i] = samples[base+col+i*9u]; }
    workgroupBarrier();
    let vertical = transform(s, 512, 10u);
    for (var i = 0u; i < 8u; i++) { samples[base+col*9u+i] = vertical[i]; }
    workgroupBarrier();
    for (var i = 0u; i < 8u; i++) { s[i] = samples[base+col+i*9u]; }
    workgroupBarrier();
    let row = transform(s, 65536 + (128 << 17u), 17u);
    for (var i = 0u; i < 8u; i++) { samples[base+col*9u+i] = clamp(row[i],0,255); }
    workgroupBarrier();

    for (var p = lane; p < f.xb*f.yb; p += lanes) {
        let x = p%f.xb;
        let y = p/f.xb;
        let coord = g.xy * vec2u(f.xb, f.yb) + vec2u(x,y);
        if coord.x >= f.width || coord.y >= f.height { continue; }
        let luma = (y/8u)*(f.xb/8u)+x/8u;
        let value = samples[luma*72u+(y%8u)*9u+x%8u];
        var rgb = vec3i(value);
        if f.bpm > 1u {
            let chroma = (f.bpm-2u)*72u + (y*8u/f.yb)*9u + (x*8u/f.xb);
            let cb = samples[chroma]-128;
            let cr = samples[chroma+72u]-128;
            rgb += vec3i((cr*91881) >> 16u, -((cb*22554+cr*46802) >> 16u), (cb*116130) >> 16u);
        }
        textureStore(outputImage, coord, vec4f(vec3f(rgb)/255.0, 1));
    }
}

// Eight lanes per block. Grayscale and 4:4:4 need at most 24 lanes.
@compute @workgroup_size(32)
fn idctSmall(@builtin(local_invocation_index) lane: u32, @builtin(workgroup_id) g: vec3u) {
    reconstruct(lane, g, 32u);
}
@compute @workgroup_size(64)
fn idct(@builtin(local_invocation_index) lane: u32, @builtin(workgroup_id) g: vec3u) {
    reconstruct(lane, g, 64u);
}
