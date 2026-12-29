var Module = {
    arguments: ['--nomt', '--count', '10', 'conquer.jpg'],
    print: line => postMessage({ line }),
    printErr: line => postMessage({ line }),
    onAbort: reason => postMessage({ error: String(reason || "WebAssembly aborted") }),
    onExit: code => postMessage({ code })
};
importScripts('jpeg_benchmark.js');
