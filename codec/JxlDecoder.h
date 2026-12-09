// -- JxlDecoder - decode a static JPEG XL image into 24-bit BGR DIB --------
//
// Thin C++ wrapper around libjxl's one-shot decode API. Only the first frame
// is decoded (animations are treated as a still). Output is always 24-bit
// bottom-up BGR (DIB format), with alpha blended against a checkerboard.
//
// Performance notes:
//  - OpenImage only parses the JXL header and retains the compressed bytes;
//    the expensive pixel decode is deferred to PageDecode, where the requested
//    output size is known. Thumbnails use 4 libjxl threads, full-size views 8.
//  - a decoded full-size cache is kept until the next decode or CloseImage so
//    repeated PageDecode calls on the same image do not decode twice.
//  - scaling uses integer arithmetic with dedicated same-size / box / bilinear
//    paths instead of a per-pixel double-precision sampler.
//

#ifndef JXL_DECODER_H
#define JXL_DECODER_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Debug trace macro (snprintf works on both MSVC and MinGW)
// ---------------------------------------------------------------------------
#ifdef DEBUG_JXL_TRACE
#  include <cstdio>
#  include <windows.h>
#  define DebugJxlTrace(fmt, ...)                                            \
       do { char _t[512];                                                    \
            snprintf(_t, sizeof(_t), (fmt), ##__VA_ARGS__);                   \
            OutputDebugStringA(_t); } while(0)
#else
#  define DebugJxlTrace(fmt, ...) ((void)0)
#endif

class JxlDecoder {
public:
    JxlDecoder() = default;
    ~JxlDecoder() = default;

    // Result of a zero-cost JXL signature probe on the first bytes of a file.
    // Numeric values mirror libjxl's JxlSignature so the plug-in layer can use
    // this without including <jxl/decode.h> (jxl_dec is linked PRIVATE here).
    enum class JxlSigCheck {
        NotEnoughBytes = 0,
        Invalid        = 1,
        Codestream     = 2,
        Container      = 3,
    };

    // Sanity limits. A 32-bit process cannot safely allocate a 24-bpp DIB for
    // images beyond these, and untrusted (e.g. archive) input must not be able
    // to force unbounded allocations.
    static constexpr size_t MaxInputBytes = 256u << 20;   // 256 MiB compressed
    static constexpr uint32_t MaxDim      = 16384;        // max width / height
    static constexpr uint64_t MaxPixels   = 64ull << 20;  // 64 MP total

    // Cheap signature check on the beginning of a buffer. Never allocates,
    // never creates a decoder, reads at most 16 bytes. Used by OpenImage to
    // instantly reject non-JXL virtual files inside ZIP/RAR archives.
    static JxlSigCheck checkSignature(const uint8_t* buf, size_t len);

    // Retain compressed input and parse only BASIC_INFO (very cheap).
    bool setInput(std::span<const uint8_t> bytes);

    // Full pixel decode. Safe to call repeatedly; no-op if already decoded.
    // threads: 1..8, 0 = plug-in default (4).
    bool decodePixels(int threads = 0);

    // Convenience: setInput + decodePixels(4).
    bool decode(std::span<const uint8_t> bytes);

    // -- Image info ----------------------------------------------------------
    bool hasAlpha()          const { return has_alpha_; }
    int  getWidth()          const { return width_; }
    int  getHeight()         const { return height_; }
    int  getBitsPerSample()  const { return 8; }
    int  getFrameCount()     const { return 1; }   // static only
    bool hasPixels()         const { return decoded_ && !cache_.empty(); }

    // -- Frame decode --------------------------------------------------------
    std::pair<int,int> resolveOutputSize(int reqW, int reqH) const;
    bool getFrame(int index, uint8_t* dst, int stride, int outW, int outH);

private:
    int  width_       = 0;
    int  height_      = 0;
    bool has_alpha_   = false;

    // Full-size top-down RGB (3) or RGBA (4) pixels, kept until next decode.
    std::vector<uint8_t> cache_;
    int cache_channels_ = 0;

    // Original compressed bytes (usually < 1 MB) kept for deferred decode.
    std::vector<uint8_t> input_;
    bool decoded_ = false;

    bool parseHeader(const uint8_t* data, size_t size);
    bool decodeImpl(const uint8_t* data, size_t size, int threads);
    bool ensurePixels();

    // --- scaling paths ------------------------------------------------------
    void copySameSize(int outW, int outH, uint8_t* dst, int stride) const;
    void boxScale(int outW, int outH, uint8_t* dst, int stride) const;
    void bilinearScale(int outW, int outH, uint8_t* dst, int stride) const;
};

#endif // JXL_DECODER_H
