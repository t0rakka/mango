// Experimental Emdawn bridge. Each instance owns a device and accepts
// one request at a time. The caller owns the returned GPUTexture.
import init from './compute_jpeg.js';

export async function createDecoder() {
    if (!navigator.gpu)
        throw new Error('WebGPU unavailable. Use localhost or HTTPS in a WebGPU browser.');
    const wasm = await init();
    const device = await new Promise((resolve,reject) => {
        wasm.onDevice = resolve;
        wasm.onFailure = reason => reject(new Error(reason || 'Unable to initialize WebGPU'));
        wasm._startDevice();
    });
    let pending = false;
    async function decode(bytes, {compute = true} = {}) {
        if (pending) throw new Error('A JPEG request is already in progress');
        if (!(bytes instanceof Uint8Array) || bytes[0] !== 0xff || bytes[1] !== 0xd8)
            throw new Error('Expected JPEG bytes');
        pending = true;
        try {
            return await new Promise((resolve,reject) => {
                wasm.onFailure = reason => reject(new Error(reason || 'JPEG decoding failed'));
                wasm.onTexture = (texture, fallback, gpuMs) => resolve({texture, fallback, gpuMs});
                const ptr = wasm._malloc(bytes.length);
                if (!ptr) throw new Error('Insufficient WebAssembly memory');
                try {
                    wasm.HEAPU8.set(bytes, ptr);
                    wasm._decodeJpeg(ptr, bytes.length, compute);
                } finally {
                    // TextureDecoder takes its own copy before returning to JS.
                    wasm._free(ptr);
                }
            });
        } finally {
            pending = false;
        }
    }
    const threaded = typeof SharedArrayBuffer !== 'undefined' && wasm.HEAPU8.buffer instanceof SharedArrayBuffer;
    return {device, decode, threaded};
}
