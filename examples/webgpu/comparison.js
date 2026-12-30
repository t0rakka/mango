import { createDecoder } from './mango-jpeg.js';

const $ = id => document.getElementById(id);
const paths = [
    { name: 'Mango GPU', run: () => mango(true) },
    { name: 'Mango CPU', run: () => mango(false) },
    { name: 'createImageBitmap()', run: () => browser(true) },
    { name: 'Image.decode()', run: () => browser(false) }
];
let decoder, device, preview, bytes, report, busy = true;
const ms = value => value.toFixed(2) + ' ms';

function median(values) {
    const sorted = [...values].sort((a,b) => a-b);
    const mid = Math.floor(sorted.length / 2);
    return sorted.length % 2 ? sorted[mid] : (sorted[mid-1]+sorted[mid])/2;
}

function status(message, error = false) {
    $('status').classList.toggle('error', error);
    $('status').textContent = message;
}

function lock(value) {
    busy = value;
    for (const id of ['choose','reset','run','count','save']) $(id).disabled = busy;
    $('run').disabled = busy || !bytes;
    $('save').disabled = busy || !report;
    for (const path of paths) path.button.disabled = busy || !path.texture;
}

async function mango(compute) {
    const result = await decoder.decode(bytes, {compute});
    if (compute && result.fallback) {
        result.texture.destroy();
        throw new Error('CPU fallback · ' + result.fallback);
    }
    return result;
}

async function browser(bitmap) {
    const blob = new Blob([bytes], {type:'image/jpeg'});
    let source, url;
    try {
        if (bitmap) {
            source = await createImageBitmap(blob);
        } else {
            url = URL.createObjectURL(blob);
            source = new Image();
            source.src = url;
            await source.decode();
        }
        const size = [source.width, source.height];
        const texture = device.createTexture({
            size, format:'rgba8unorm-srgb',
            usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT
        });
        device.queue.copyExternalImageToTexture({source}, {texture}, size);
        return {texture};
    } finally {
        if (url) URL.revokeObjectURL(url);
        if (bitmap) source?.close();
    }
}

function createPreview() {
    const canvas = document.querySelector('canvas');
    const context = canvas.getContext('webgpu');
    const format = navigator.gpu.getPreferredCanvasFormat();
    context.configure({device,format,alphaMode:'opaque'});
    const module = device.createShaderModule({code:`
        struct Vertex { @builtin(position) pos: vec4f, @location(0) uv: vec2f }
        @vertex fn vs(@builtin(vertex_index) i: u32) -> Vertex {
            let uv = vec2f(f32((i<<1u)&2u),f32(i&2u));
            return Vertex(vec4f(uv*vec2f(2,-2)+vec2f(-1,1),0,1),uv);
        }
        @group(0) @binding(0) var photo: texture_2d<f32>;
        @group(0) @binding(1) var filtering: sampler;
        @fragment fn fs(v: Vertex) -> @location(0) vec4f {
            let c = textureSample(photo, filtering, v.uv).rgb;
            return vec4f(select(1.055*pow(c,vec3f(1.0/2.4))-0.055,12.92*c,c<=vec3f(0.0031308)),1);
        }`});
    const pipeline = device.createRenderPipeline({
        layout:'auto', vertex:{module,entryPoint:'vs'}, fragment:{module,entryPoint:'fs',targets:[{format}]}
    });
    const sampler = device.createSampler({minFilter:'linear',magFilter:'linear'});
    return path => {
        canvas.style.visibility = 'visible';
        const texture = path.texture;
        const scale = Math.min(canvas.width/texture.width, canvas.height/texture.height);
        const w = texture.width*scale, h = texture.height*scale;
        const encoder = device.createCommandEncoder();
        const pass = encoder.beginRenderPass({colorAttachments:[{
            view:context.getCurrentTexture().createView(), loadOp:'clear', storeOp:'store', clearValue:[0.03,0.04,0.06,1]
        }]});
        pass.setViewport((canvas.width-w)/2,(canvas.height-h)/2,w,h,0,1);
        pass.setPipeline(pipeline);
        pass.setBindGroup(0,device.createBindGroup({
            layout:pipeline.getBindGroupLayout(0),
            entries:[{binding:0,resource:texture.createView()},{binding:1,resource:sampler}]
        }));
        pass.draw(3);
        pass.end();
        device.queue.submit([encoder.finish()]);
        for (const p of paths) p.button.setAttribute('aria-pressed',String(p===path));
        $('showing').textContent = 'Preview · ' + path.name + ' · ' + texture.width + ' × ' + texture.height;
    };
}

function render() {
    const max = Math.max(...paths.map(p => p.times.length ? median(p.times) : 0));
    for (const p of paths) {
        const time = p.times.length ? median(p.times) : 0;
        p.value.textContent = p.error ? 'Unavailable' : p.times.length ? ms(time) : '—';
        p.fill.style.width = (max ? time/max*100 : 0) + '%';
        p.info.textContent = p.error || (p.first !== undefined
            ? 'First ' + ms(p.first) + (p.gpu.length ? ' · GPU pass ' + ms(median(p.gpu)) : '')
            : 'Waiting');
    }
}

async function measure(path, warmup) {
    if (path.error) return;
    let result, elapsed;
    device.pushErrorScope('validation');
    try {
        const start = performance.now();
        result = await path.run();
        await decoder.waitForQueue();
        elapsed = performance.now()-start;
    } catch (error) {
        path.error = error.message;
    } finally {
        const validation = await device.popErrorScope();
        if (validation) path.error = validation.message;
    }
    if (path.error) {
        result?.texture.destroy();
        path.texture?.destroy();
        path.texture = null;
        path.times = [];
        return;
    }
    if (warmup) {
        path.first = elapsed;
        path.texture = result.texture;
    } else {
        path.times.push(elapsed);
        if (result.gpuMs) path.gpu.push(result.gpuMs);
        result.texture.destroy();
    }
}

async function run(file) {
    lock(true);
    report = null;
    status('Preparing JPEG…');
    $('summary').textContent = '';
    $('showing').textContent = 'Preparing preview…';
    document.querySelector('canvas').style.visibility = 'hidden';
    for (const path of paths) {
        path.texture?.destroy();
        path.button.setAttribute('aria-pressed','false');
        Object.assign(path,{times:[],gpu:[],first:undefined,texture:null,error:null});
    }
    render();
    try {
        if (file !== undefined) {
            bytes = null;
            $('file').textContent = file?.name || 'Default JPEG';
            $('size').textContent = '';
            const input = file || await fetch('default.jpg');
            if (!file && !input.ok) throw new Error('Default JPEG failed to load');
            const data = new Uint8Array(await input.arrayBuffer());
            if (data[0] !== 0xff || data[1] !== 0xd8) throw new Error('Choose a JPEG file.');
            bytes = data;
            $('size').textContent = (bytes.length/1024).toFixed(1)+' KiB';
        }
        const rounds = Number($('count').value);
        await decoder.waitForQueue();
        for (let i = 0; i <= rounds; ++i) {
            status(i ? 'Round '+i+' of '+rounds : 'Warming up all four paths…');
            for (let j = 0; j < paths.length; ++j)
                await measure(paths[(i+j)%paths.length],i===0);
            render();
            if (!i) {
                const first = paths.find(p=>p.texture);
                if (!first) throw new Error('No path could decode this file.');
                preview(first);
                await decoder.waitForQueue();
            }
        }
        const working = paths.filter(p=>p.times.length);
        if (!working.length) throw new Error('No completed measurements.');
        preview(working[0]);
        status('Median · '+rounds+' runs per method');
        const [gpu,,bitmap] = paths;
        if (gpu.times.length && bitmap.times.length && median(gpu.times) > 0) {
            const ratio = median(bitmap.times)/median(gpu.times);
            $('summary').textContent = 'createImageBitmap() took ' + ratio.toFixed(2) + '× the time of Mango GPU.';
        } else if (working.length > 1) {
            const fastest = working.reduce((a,b)=>median(a.times)<=median(b.times)?a:b);
            $('summary').textContent = fastest.name+' had the lowest median on this device.';
        }
        report = {
            browser:navigator.userAgent, adapter:$('device').textContent, bytes:bytes.length,
            firefoxPolling:decoder.firefoxPolling,
            metric:'Milliseconds from in-memory input to WebGPU queue completion',
            results:paths.map(p=>({name:p.name, first:p.first, times:p.times,
                median:p.times.length ? median(p.times) : null, gpuPass:p.gpu, error:p.error,
                width:p.texture?.width, height:p.texture?.height}))
        };
    } catch (error) {
        status(error.message,true);
        $('showing').textContent = 'Choose a different JPEG to try again.';
    } finally {
        lock(false);
    }
}

for (const path of paths) {
    const row = document.createElement('div');
    row.className = 'path';
    row.innerHTML = '<div class="bar"><button disabled></button><span class="value"></span></div><div class="track"><div></div></div><div class="meta"></div>';
    path.button = row.querySelector('button');
    path.button.textContent = path.name;
    path.button.title = 'Preview this texture';
    path.button.onclick = () => preview(path);
    path.value = row.querySelector('.value');
    path.fill = row.querySelector('.track div');
    path.info = row.querySelector('.meta');
    $('rows').append(row);
}
$('choose').onclick = () => $('input').click();
$('input').onchange = () => {
    const file = $('input').files[0];
    $('input').value = '';
    if (file && !busy) run(file);
};
$('reset').onclick = () => run(null);
$('run').onclick = () => run();
const drop = document.querySelector('.preview');
drop.ondragover = event => { event.preventDefault(); drop.classList.add('drag'); };
drop.ondragleave = () => drop.classList.remove('drag');
drop.ondrop = event => {
    event.preventDefault();
    drop.classList.remove('drag');
    if (!busy && event.dataTransfer.files[0]) run(event.dataTransfer.files[0]);
};
$('save').onclick = () => {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([JSON.stringify(report,null,2)],{type:'application/json'}));
    a.download = 'compute-jpeg.json';
    a.click();
    setTimeout(()=>URL.revokeObjectURL(a.href),1000);
};

try {
    decoder = await createDecoder();
    device = decoder.device;
    const info = device.adapterInfo;
    const adapter = [info?.vendor,info?.architecture,info?.description].filter(Boolean).join(' · ');
    $('device').textContent = (adapter || 'WebGPU device') + ' · ' +
        (decoder.threaded ? 'Wasm threads' : 'Wasm single-threaded');
    if (decoder.firefoxPolling) $('device').textContent += ' · Firefox queue polling workaround active';
    device.lost.then(() => { lock(true); status('Device lost. Reload to reconnect.',true); });
    preview = createPreview();
    await run(null);
} catch (error) {
    status(error.message,true);
}
