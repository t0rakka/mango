# Basis Universal (vendored transcoder)

Mango vendors the [Basis Universal 3.0 transcoder](https://github.com/BinomialLLC/basis_universal/tree/v3_0/transcoder)
from tag `v3_0`, commit `eb4e84c867cfb72076a3b094eb66433d7089d33e`.
The upstream version string is `03.00`. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

## Integration

- `IMAGE_FORMAT_KTX2` controls the build. Basis Universal 3 requires
  `BASISD_SUPPORT_KTX2=1` even for its low-level transcoders. Mango's
  [KTX2 decoder](../../mango/image/image_ktx2.cpp) still parses the container
  and decompresses Zstd levels. `BASISD_SUPPORT_KTX2_ZSTD=0` keeps the
  upstream Zstd dependency out of the build.
- Mango disables the optional LDR and HDR image input APIs. Only the
  upstream `transcoder/` directory and license files are vendored.
- The decoder calls `basisu_transcoder_init(true)` once to allow available
  SIMD implementations with scalar fallback. GCC and Clang compile the
  transcoder with `-fno-strict-aliasing -ffp-contract=off`.

## Upgrading

1. Check out the selected release tag of [BinomialLLC/basis_universal](https://github.com/BinomialLLC/basis_universal)
   in a private temporary directory. Compare and sync `transcoder/`, `LICENSE`
   and `NOTICE`. Update the tag and commit above.
2. Check the header list in `CMakeLists.txt` and the flags in
   `cmake/mango_libraries.cmake` against the new release.
3. Build and exercise the sample ETC1S, UASTC and UASTC HDR files from the repository root.

```sh
cmake --build build --target ktx2_memory_test ktx2_blocks
for file in examples/vulkan/data/ktx2/*.ktx2; do
    ./build/tests/ktx2_memory_test "$file"
    ./build/examples/image/ktx2_blocks --all "$file"
done
```

Compare the target matrix with the previous version. Some combinations
of input and output formats are unsupported.
