// Experimental Emdawn bridge. Each instance owns a device and accepts
// one request at a time. The caller owns the returned GPUTexture.
import init from './compute_jpeg.js';

// https://bugzilla.mozilla.org/show_bug.cgi?id=1870699
// Affected Firefox builds poll idle WebGPU queues every 100 ms. JPEG verification
// (MapAsync) and the benchmark's onSubmittedWorkDone() can each cost one tick.
// Check an idle device before benchmarking so fixed builds skip the workaround.
async function needsFirefoxPolling(queue) {
    if (!/\bFirefox\//.test(navigator.userAgent)) return false;
    let slow = 0;
    for (let i = 0; i < 3; ++i) {
        const start = performance.now();
        queue.submit([]);
        await queue.onSubmittedWorkDone();
        if (performance.now() - start >= 75) ++slow;
    }
    return slow >= 2;
}

export async function createDecoder() {
    if (!navigator.gpu)
        throw new Error('WebGPU unavailable. Use localhost or HTTPS in a WebGPU browser.');
    const wasm = await init();
    const device = await new Promise((resolve,reject) => {
        wasm.onDevice = resolve;
        wasm.onFailure = reason => reject(new Error(reason || 'Unable to initialize WebGPU'));
        wasm._startDevice();
    });
    const firefoxPolling = await needsFirefoxPolling(device.queue);
    function waitForGPU(promise) {
        if (!firefoxPolling) return promise;
        // Empty submissions prompt Firefox to poll. Only the original promise
        // determines completion, including validation failures and device loss.
        // Bound the extra submissions even if the device stops responding.
        let remaining = 32;
        let delay = 1;
        function poll() {
            device.queue.submit([]);
            delay = Math.min(delay * 2, 8);
            if (--remaining) timer = setTimeout(poll, delay);
        }
        let timer = setTimeout(poll, delay);
        return promise.finally(() => clearTimeout(timer));
    }
    const waitForQueue = () => waitForGPU(device.queue.onSubmittedWorkDone());

    let pending = false;
    async function decode(bytes, {compute = true} = {}) {
        if (pending) throw new Error('A JPEG request is already in progress');
        if (!(bytes instanceof Uint8Array) || bytes[0] !== 0xff || bytes[1] !== 0xd8)
            throw new Error('Expected JPEG bytes');
        pending = true;
        try {
            const result = new Promise((resolve,reject) => {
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
            return await (compute ? waitForGPU(result) : result);
        } finally {
            pending = false;
        }
    }
    const threaded = typeof SharedArrayBuffer !== 'undefined' && wasm.HEAPU8.buffer instanceof SharedArrayBuffer;
    return {device, decode, threaded, waitForQueue, firefoxPolling};
}
