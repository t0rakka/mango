// Scanline Sweeper. Same monotone quadratic segments, fractional pixel
// origins and signed area integration as vulkan/font/shaders.cpp.
// Rasterization bins the glyph rectangles and preserves painter's order.
struct Glyph {
    header: vec4f,
    color: vec4f,
    window: vec4f,
    rect: vec4f,
}
@group(0) @binding(0) var<storage, read> contours: array<vec2u>;
@group(0) @binding(1) var<storage, read> points: array<vec2f>;
@group(0) @binding(2) var<storage, read> glyphs: array<Glyph>;
@group(0) @binding(3) var<uniform> viewport: vec2f;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(flat) index: u32,
}

@vertex fn vs(@builtin(vertex_index) vertex: u32, @builtin(instance_index) index: u32) -> Vertex {
    let rect = glyphs[index].rect;
    let corner = vec2f(f32(vertex & 1u), f32(vertex >> 1u));
    // A fractional baseline can add a partial last row or column.
    // Match the Vulkan coverage test -1 < pixel - origin < extent.
    let p = mix(floor(rect.xy), ceil(rect.xy + rect.zw), corner);
    return Vertex(vec4f(p / viewport * vec2f(2, -2) + vec2f(-1, 1), 0, 1), index);
}

fn bezier(a: vec2f, b: vec2f, c: vec2f, t: f32) -> vec2f {
    return mix(mix(a, b, t), mix(b, c, t), t);
}

fn intersect(a: f32, b: f32, c: f32, edge: f32) -> f32 {
    let qa = -2.0 * b + a + c;
    if abs(qa) < 1e-3 {
        return (edge - a) / (c - a);
    }
    let qb = 2.0 * (b - a);
    let d = max(0.0, qb * qb - 4.0 * qa * (a - edge));
    let inv = 0.5 / qa;
    return -qb * inv + sign(c - a) * sqrt(d) * inv;
}

fn clipX(a: f32, b: f32, c: f32, edge: f32) -> f32 {
    let start = select(1.0, 0.0, c > a);
    if min(a, c) >= edge { return start; }
    if max(a, c) <= edge { return 1.0 - start; }
    return intersect(a, b, c, edge);
}

fn sweep(size: vec2f, a: vec2f, b: vec2f, c: vec2f) -> f32 {
    let delta = c - a;
    let top = min(max(a.y, c.y), size.y);
    let bottom = max(min(a.y, c.y), 0.0);
    if top <= bottom || min(a.x, c.x) >= size.x { return 0.0; }
    if a.x == b.x && a.x == c.x {
        return sign(delta.y) * min(size.x, size.x - a.x) * (top - bottom);
    }

    let t0 = intersect(a.y, b.y, c.y, select(size.y, 0.0, delta.y > 0.0));
    let t1 = intersect(a.y, b.y, c.y, select(0.0, size.y, delta.y > 0.0));
    let v0 = bezier(a, b, c, saturate(t0));
    let v1 = bezier(a, b, c, saturate(t1));
    if max(v0.x, v1.x) <= 0.0 { return (v1.y - v0.y) * size.x; }
    if min(v0.x, v1.x) >= size.x { return 0.0; }

    let left = clipX(a.x, b.x, c.x, select(size.x, 0.0, delta.x > 0.0));
    let right = clipX(a.x, b.x, c.x, select(0.0, size.x, delta.x > 0.0));
    let lo = saturate(max(t0, left));
    let hi = saturate(min(t1, right));
    let q0 = bezier(a, b, c, lo);
    let q1 = bezier(a, b, c, hi);
    var area = 0.0;
    if lo > 0.0 && delta.x > 0.0 {
        area = (q0.y - select(top, bottom, delta.y > 0.0)) * size.x;
    }
    if hi < 1.0 && delta.x < 0.0 {
        area += (select(bottom, top, delta.y > 0.0) - q1.y) * size.x;
    }
    return area + (size.x - 0.5 * (q0.x + q1.x)) * (q1.y - q0.y);
}

@fragment fn fs(v: Vertex) -> @location(0) vec4f {
    let g = glyphs[v.index];
    let pixel = floor(v.position.xy) - g.rect.xy;
    let size = g.window.zw;
    let offset = g.window.xy + pixel * vec2f(size.x, -size.y);
    var area = 0.0;
    for (var i = 0u; i < u32(g.header.y); i++) {
        let contour = contours[u32(g.header.x) + i];
        for (var j = 0u; j < contour.y; j++) {
            let k = 3u * (contour.x + j);
            let a = points[k] - offset;
            let c = points[k + 2u] - offset;
            if max(a.y, c.y) <= 0.0 || min(a.y, c.y) >= size.y { continue; }
            area += sweep(size, a, points[k + 1u] - offset, c);
        }
    }
    var alpha = saturate(area / (size.x * size.y));
    let darkening = saturate((max(size.x, size.y) - 55.0) / 155.0) * g.header.z;
    if darkening > 0.0 {
        alpha = 1.0 - pow(1.0 - alpha, 1.0 + 0.45 * darkening);
    }
    return vec4f(g.color.rgb, alpha * g.color.a);
}
