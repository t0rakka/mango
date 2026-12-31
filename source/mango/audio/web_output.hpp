/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <emscripten/emscripten.h>

extern "C" EMSCRIPTEN_KEEPALIVE void mango_audio_fill(mango::audio::Mixer* mixer, mango::audio::Frame* pcm, int count)
{
    mixer->render({ pcm, size_t(count) });
}

// Keep Wasm and the mixer on the caller's thread. Transfer a bounded pool of
// stereo chunks to the worklet, which never needs a shared Wasm heap or a lock.
EM_JS(int, mango_audio_open, (void* id, void* mixer, void* pcm, int frames, int rate), {
    if (typeof AudioContext === 'undefined' || typeof AudioWorkletNode === 'undefined')
        return 0;
    const devices = Module['mangoAudio'] ||= new Map();
    const previous = devices.get(id);
    if (previous && !previous.failed) {
        previous.context.resume().catch(previous.fail);
        return 1;
    }
    let context;
    try {
        context = new AudioContext({ sampleRate: rate, latencyHint: 'interactive' });
    } catch (error) {
        console.error(error);
        return 0;
    }
    const state = { context, frames: 0, misses: 0, peak: 0, queued: 0 };
    devices.set(id, state);
    const live = () => devices.get(id) === state && !state.failed;
    state.fail = error => {
        if (!live()) return;
        console.error('Mango AudioWorklet', error);
        state.failed = true;
        context.close();
    };
    context.resume().catch(state.fail);
    const source = `
        class MangoOutput extends AudioWorkletProcessor {
            constructor(options) {
                super();
                this.queue = options.processorOptions.queue;
                this.offset = this.frames = this.misses = this.peak = 0;
                this.port.onmessage = event => this.queue.push(event.data);
            }
            process(inputs, outputs) {
                const [left, right] = outputs[0];
                for (let i = 0; i < left.length; ++i) {
                    const chunk = this.queue[0];
                    if (!chunk) {
                        ++this.misses;
                        break; // remaining frames are already silent
                    }
                    left[i] = chunk[this.offset++];
                    right[i] = chunk[this.offset++];
                    this.peak = Math.max(this.peak, Math.abs(left[i]), Math.abs(right[i]));
                    ++this.frames;
                    if (this.offset === chunk.length) {
                        this.queue.shift();
                        this.port.postMessage({ chunk, frames: this.frames, misses: this.misses,
                            peak: this.peak, queued: this.queue.length }, [chunk.buffer]);
                        this.offset = this.peak = 0;
                    }
                }
                return true;
            }
        }
        registerProcessor('mango-output', MangoOutput);
    `;
    const url = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }));
    context.audioWorklet.addModule(url).then(() => {
        if (!live()) return;
        const fill = chunk => {
            _mango_audio_fill(mixer, pcm, frames);
            chunk.set(HEAPF32.subarray(pcm >>> 2, (pcm >>> 2) + frames * 2));
            return chunk;
        };
        // Prime before connecting so the first quantum has data even if
        // delivery of MessagePort events lags the start of rendering.
        const queue = Array.from({ length: 3 }, () => fill(new Float32Array(frames * 2)));
        const node = state.node = new AudioWorkletNode(context, 'mango-output', {
            numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2], processorOptions: { queue }
        });
        node.onprocessorerror = state.fail;
        node.port.onmessage = ({ data }) => {
            if (!live()) return;
            state.frames = data.frames;
            state.misses = data.misses;
            state.peak = data.peak;
            state.queued = data.queued * frames;
            node.port.postMessage(fill(data.chunk), [data.chunk.buffer]);
        };
        node.connect(context.destination);
    }).catch(state.fail).finally(() => URL.revokeObjectURL(url));
    return 1;
});

EM_JS(void, mango_audio_suspend, (void* id), {
    const state = Module['mangoAudio'].get(id);
    if (state && !state.failed)
        state.context.suspend().catch(state.fail);
});

EM_JS(void, mango_audio_close, (void* id), {
    const devices = Module['mangoAudio'];
    const state = devices && devices.get(id);
    if (!state) return;
    devices.delete(id);
    if (state.node) {
        state.node.disconnect();
        state.node.port.close();
    }
    if (!state.failed) state.context.close();
});

EM_JS(void, mango_audio_stats, (void* id, unsigned* counts, float* values), {
    const state = Module['mangoAudio'].get(id);
    const ctx = state.context;
    HEAPU32[counts >>> 2] = state.failed ? 4 : !state.node ? 1 : ctx.state === 'running' ? 2 : 3;
    HEAPU32[(counts >>> 2)+1] = state.frames;
    HEAPU32[(counts >>> 2)+2] = state.misses;
    HEAPF32[values >>> 2] = state.queued * 1000 / ctx.sampleRate;
    HEAPF32[(values >>> 2)+1] = (ctx.baseLatency || 0) * 1000;
    HEAPF32[(values >>> 2)+2] = state.peak;
});
