# Compression (`compression.dll`, `Compression001`)

One interface over ready-made codecs; nothing in it is home-made. Interface: `src/engine/interface/i_compression.hpp`. Implementation: `src/engine/compression/module.cpp`.

| Codec | `ECompression` | Library | For |
| --- | --- | --- | --- |
| zstd | `kZstd` | zstd | The default: best ratio per millisecond. The only one with dictionaries. |
| LZ4 | `kLz4` | lz4 (frame format, `lz4frame.h`) | Fastest; per-frame data |
| gzip | `kGzip` | zlib | Interchange with other tools (`.gz`) |
| zlib | `kZlib` | zlib | zlib-wrapped deflate |
| Brotli | `kBrotli` | brotli | Web-style assets |

## Use

```cpp
auto* compression = module.getInterface<zigzag::ICompression>(zigzag::kCompressionInterface);
auto packed = compression->compress(zigzag::ECompression::kZstd, bytes);            // std::expected<bytes, error>
auto plain = compression->decompress(zigzag::ECompression::kZstd, *packed, 1 << 20); // maxOutput: 1 MiB
auto any = compression->decompressAny(received, 1 << 20);                           // codec from the magic bytes
```

- **`maxOutput` is mandatory on every decompression.** Output past it is an error, and decoding stops there: a hostile packet or file cannot expand without limit (a "zip bomb").
- **Levels:** `levels(codec)` gives `{min, standard, max}`; min is the fastest, max the smallest output. `kCompressionDefaultLevel` (the default argument) means `standard`. A level outside the range is an error. Standards: zstd 3, LZ4 0, gzip / zlib 6, Brotli 6 (Brotli's own default, 11, is far too slow for a game).
- **`bound(codec, size)`**: the largest possible output for `size` input bytes (Brotli: for levels 2 and up).
- **`detect(bytes)`** names zstd, LZ4, gzip and zlib by their magic bytes. Brotli has no magic bytes: `detect` returns `nullopt` for it, and `decompressAny` tries Brotli when nothing else matched.
- Errors (corrupt or truncated data, bytes after the end, the wrong codec, too much output) come back as a message, never a crash.

## Dictionaries (zstd)

Small inputs (network packets, small asset files) compress poorly on their own because each starts with an empty history. A dictionary trained on typical samples fixes that:

```cpp
auto dictionary = compression->trainDictionary(samples, 16 * 1024);   // a few hundred samples or more
auto packed = compression->compressWith(*dictionary, packet);
auto plain = compression->decompressWith(*dictionary, *packed, maxSize);
```

Both ends need the same dictionary; ship it with the game. Data compressed with a dictionary does not decompress without it.

## Streams

For data that arrives or leaves in pieces (large files, downloads):

```cpp
zigzag::ICompressionStream* out = compression->createCompressor(zigzag::ECompression::kZstd);
for (auto chunk : chunks) append(out->write(chunk).value());
append(out->finish().value());
compression->destroy(out);
```

`createDecompressor(codec, maxOutput)` works the same way; `maxOutput` limits the stream's total output, and `finish()` fails if the compressed data stopped early. What a stream writes concatenated is what one `compress` / `decompress` call would accept or give. After an error every call returns that error.

## Threads

The module holds no state: every call makes its own codec context, so `compress`, `decompress` and the rest are safe from any thread or job at once (`threading::run`, `threading::forEach`). A stream object belongs to one thread at a time.

## Tests

`src/tests/e2e/compression_test.cpp`: round trip per codec and level, empty and large inputs, the bound, corrupt / truncated / trailing input, `maxOutput` against a bomb, `detect`, streams in odd-sized pieces, a dictionary on small packets, calls from many jobs at once.
