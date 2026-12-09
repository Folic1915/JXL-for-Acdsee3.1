// -- JxlDecoder implementation ---------------------------------------------
//
// One-shot libjxl decode with:
//   * a cheap header-only pass in OpenImage; full decode deferred to PageDecode
//     with 4 threads for thumbnails and 8 threads for full-size views,
//   * decoded pixel cache kept until the next decode / CloseImage to avoid
//     decoding the same image twice,
//   * integer-only scaling with separate same-size / box / bilinear paths.
//
// Only the first frame is kept; animations are coalesced so frame 0 is a
// complete image. Output is a 24-bit bottom-up BGR DIB.
//

#include "JxlDecoder.h"

#include <jxl/decode.h>
#include <jxl/codestream_header.h>
#include <jxl/color_encoding.h>
#include <jxl/cms.h>
#include <jxl/thread_parallel_runner.h>
#include <jxl/types.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

// -- Checkerboard constants for transparent background ---------------------
static constexpr int     kCheckerCell  = 8;
static constexpr uint8_t kCheckerLight = 224;
static constexpr uint8_t kCheckerDark  = 192;

// -- Shared libjxl thread pools --------------------------------------------
// One pool per thread count (1..8), created lazily and reused for the whole
// process. Thumbnails use a small pool; full-size views use the large one.
static void*        g_jxlRunners[9]    = {};
static std::once_flag g_runnerOnce[9];
static std::mutex   g_decodeMutex;     // a runner instance must not be used concurrently

static void* GetJxlRunner(int threads)
{
    int n = std::max(1, std::min(threads, 8));
    std::call_once(g_runnerOnce[n], [n]() {
        g_jxlRunners[n] = JxlThreadParallelRunnerCreate(nullptr, static_cast<size_t>(n));
    });
    return g_jxlRunners[n];
}

// -- sRGB output color encoding (without pulling in libjxl's encoder API) --
static void MakeSRGB(JxlColorEncoding* ce)
{
    std::memset(ce, 0, sizeof(*ce));
    ce->color_space      = JXL_COLOR_SPACE_RGB;
    ce->white_point      = JXL_WHITE_POINT_D65;
    ce->primaries        = JXL_PRIMARIES_SRGB;
    ce->transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
    ce->rendering_intent = JXL_RENDERING_INTENT_PERCEPTUAL;
}

// -- Integer helpers -------------------------------------------------------
static inline uint8_t CheckerColor(int x, int y)
{
    return ((x / kCheckerCell + y / kCheckerCell) & 1)
               ? kCheckerDark : kCheckerLight;
}

// (v * a + bg * (255 - a)) / 255, unbiased rounding.
static inline uint8_t BlendChannel(uint8_t v, uint8_t a, uint8_t bg)
{
    uint32_t n = static_cast<uint32_t>(v) * a
               + static_cast<uint32_t>(bg) * (255u - a);
    return static_cast<uint8_t>((n + 128u + (n >> 8)) >> 8);
}

// ===========================================================================
// Signature probe - zero-cost rejection of non-JXL data
// ===========================================================================

JxlDecoder::JxlSigCheck JxlDecoder::checkSignature(const uint8_t* buf, size_t len)
{
    if (!buf || len == 0)
        return JxlSigCheck::NotEnoughBytes;
    // libjxl only needs the file prefix; 16 bytes cover the 12-byte container
    // signature. Never look past the caller's buffer.
    const size_t probe = std::min<size_t>(len, 16);
    return static_cast<JxlSigCheck>(JxlSignatureCheck(buf, probe));
}

// ===========================================================================
// setInput() / parseHeader() - cheap header-only pass in OpenImage
// ===========================================================================

bool JxlDecoder::setInput(std::span<const uint8_t> bytes)
{
    decoded_ = false;
    cache_.clear();
    cache_channels_ = 0;
    width_ = height_ = 0;
    has_alpha_ = false;

    if (bytes.empty() || bytes.data() == nullptr || bytes.size() > MaxInputBytes)
        return false;
    input_.assign(bytes.begin(), bytes.end());
    return parseHeader(input_.data(), input_.size());
}

bool JxlDecoder::parseHeader(const uint8_t* data, size_t size)
{
    if (!data || size == 0)
        return false;

    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec)
        return false;

    bool ok = false;
    do {
        if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO) != JXL_DEC_SUCCESS)
            break;
        if (JxlDecoderSetInput(dec, data, size) != JXL_DEC_SUCCESS)
            break;
        JxlDecoderCloseInput(dec);

        // Bounded loop: JXL_DEC_SUCCESS is 0 and used to fall through here,
        // spinning forever on some malformed inputs. Now every outcome exits,
        // and the step cap guards against any future/unknown status.
        for (int step = 0; step < 64; ++step) {
            JxlDecoderStatus st = JxlDecoderProcessInput(dec);

            if (st == JXL_DEC_BASIC_INFO) {
                JxlBasicInfo info;
                std::memset(&info, 0, sizeof(info));
                if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS)
                    break;
                // Validate before uint32 -> int; reject absurd dimensions that
                // could never produce an allocatable 24-bpp DIB in 32-bit.
                if (info.xsize == 0 || info.ysize == 0 ||
                    info.xsize > MaxDim || info.ysize > MaxDim ||
                    static_cast<uint64_t>(info.xsize) * info.ysize > MaxPixels)
                    break;
                width_     = static_cast<int>(info.xsize);
                height_    = static_cast<int>(info.ysize);
                has_alpha_ = (info.alpha_bits > 0);
                ok = true;
                break;
            }

            // SUCCESS(0), ERROR, NEED_MORE_INPUT and any unknown status: with
            // only BASIC_INFO subscribed there is nothing more to gain.
            break;
        }
    } while (false);

    JxlDecoderDestroy(dec);
    DebugJxlTrace("JxlDecoder::parseHeader: ok=%d %dx%d alpha=%d",
                  (int)ok, width_, height_, (int)has_alpha_);
    return ok;
}

// ===========================================================================
// decodePixels() / decodeImpl() - full one-shot decode, first frame only
// ===========================================================================

bool JxlDecoder::decode(std::span<const uint8_t> bytes)
{
    return setInput(bytes) && decodePixels(4);
}

bool JxlDecoder::decodePixels(int threads)
{
    if (decoded_ && !cache_.empty())
        return true;
    if (input_.empty())
        return false;
    return decodeImpl(input_.data(), input_.size(), threads);
}

bool JxlDecoder::decodeImpl(const uint8_t* data, size_t size, int threads)
{
    decoded_ = false;
    // Keep dimensions/alpha from the header pass; only drop decoded pixels.
    std::vector<uint8_t>().swap(cache_);
    cache_channels_ = 0;

    if (!data || size == 0 || width_ <= 0 || height_ <= 0 ||
        static_cast<uint32_t>(width_) > MaxDim ||
        static_cast<uint32_t>(height_) > MaxDim ||
        static_cast<uint64_t>(width_) * height_ > MaxPixels) {
        DebugJxlTrace("JxlDecoder::decode: no header / empty / oversized input");
        return false;
    }

    void* runner = GetJxlRunner(threads);
    std::lock_guard<std::mutex> lock(g_decodeMutex);

    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) {
        DebugJxlTrace("JxlDecoder::decode: JxlDecoderCreate FAILED");
        return false;
    }

    bool ok = false;
    do {
        if (runner && JxlDecoderSetParallelRunner(
                dec, JxlThreadParallelRunner, runner) != JXL_DEC_SUCCESS) {
            DebugJxlTrace("JxlDecoder::decode: SetParallelRunner failed");
        }

        // CMS must be configured before feeding input, so XYB can be converted
        // to sRGB when we request the output color profile.
        const JxlCmsInterface* cms = JxlGetDefaultCms();
        if (!cms || JxlDecoderSetCms(dec, *cms) != JXL_DEC_SUCCESS)
            break;

        // Coalescing: frame 0 of an animation must be a complete image.
        if (JxlDecoderSetCoalescing(dec, JXL_TRUE) != JXL_DEC_SUCCESS)
            break;

        if (JxlDecoderSubscribeEvents(dec,
                JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING |
                JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS)
            break;

        if (JxlDecoderSetInput(dec, data, size) != JXL_DEC_SUCCESS)
            break;
        JxlDecoderCloseInput(dec);

        JxlBasicInfo info;
        std::memset(&info, 0, sizeof(info));
        bool gotInfo = false;
        int  channels = 4;

        for (;;) {
            JxlDecoderStatus st = JxlDecoderProcessInput(dec);

            if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT)
                break;

            if (st == JXL_DEC_BASIC_INFO) {
                if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS)
                    break;
                gotInfo = true;
                width_     = static_cast<int>(info.xsize);
                height_    = static_cast<int>(info.ysize);
                has_alpha_ = (info.alpha_bits > 0);
                channels   = has_alpha_ ? 4 : 3;
                DebugJxlTrace("JxlDecoder::decode: %dx%d ch=%d anim=%d",
                              width_, height_, channels, (int)info.have_animation);
                if (width_ <= 0 || height_ <= 0)
                    break;
                continue;
            }

            if (st == JXL_DEC_COLOR_ENCODING) {
                JxlColorEncoding srgb;
                MakeSRGB(&srgb);
                JxlDecoderSetOutputColorProfile(dec, &srgb, nullptr, 0);
                continue;
            }

            if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                JxlPixelFormat fmt = {
                    static_cast<uint32_t>(channels),
                    JXL_TYPE_UINT8,
                    JXL_NATIVE_ENDIAN,
                    0
                };
                size_t need = 0;
                if (JxlDecoderImageOutBufferSize(dec, &fmt, &need) != JXL_DEC_SUCCESS
                    || need == 0)
                    break;
                try {
                    cache_.assign(need, 0);
                } catch (...) {
                    DebugJxlTrace("JxlDecoder::decode: cache alloc FAILED (%zu)", need);
                    break;
                }
                cache_channels_ = channels;
                if (JxlDecoderSetImageOutBuffer(dec, &fmt, cache_.data(), need)
                    != JXL_DEC_SUCCESS)
                    break;
                continue;
            }

            if (st == JXL_DEC_FULL_IMAGE || st == JXL_DEC_SUCCESS) {
                ok = gotInfo && !cache_.empty();
                break;
            }

            break; // any other status: treat as failure
        }
    } while (false);

    JxlDecoderDestroy(dec);

    if (!ok) {
        cache_.clear();
        cache_channels_ = 0;
        width_ = height_ = 0;
        has_alpha_ = false;
    } else {
        decoded_ = true;
    }
    return ok;
}

// ===========================================================================
// cache lifetime
// ===========================================================================

bool JxlDecoder::ensurePixels()
{
    if (!cache_.empty() && cache_channels_ > 0)
        return true;
    if (input_.empty())
        return false;
    return decodeImpl(input_.data(), input_.size(), 4);
}

// ===========================================================================
// resolveOutputSize - 55% area threshold (same policy as the WebP plug-in)
// ===========================================================================

std::pair<int,int> JxlDecoder::resolveOutputSize(int reqW, int reqH) const
{
    if (reqW <= 0 || reqH <= 0)
        return { width_, height_ };

    if ((int64_t)reqW * reqH >= (int64_t)width_ * height_ * 55 / 100)
        return { width_, height_ };

    return { reqW, reqH };
}

// ===========================================================================
// same-size fast path: direct RGB(A) -> bottom-up BGR conversion
// ===========================================================================

void JxlDecoder::copySameSize(int outW, int outH,
                              uint8_t* dst, int stride) const
{
    const int ch = cache_channels_;
    const uint8_t* src = cache_.data();
    const size_t srcStride = static_cast<size_t>(width_) * ch;

    for (int y = 0; y < outH; ++y) {
        const uint8_t* s = src + static_cast<size_t>(y) * srcStride;
        uint8_t* d = dst + static_cast<size_t>(outH - 1 - y) * stride;

        if (ch == 3) {
            for (int x = 0; x < outW; ++x) {
                const uint8_t* p = s + static_cast<size_t>(x) * 3;
                uint8_t* q = d + static_cast<size_t>(x) * 3;
                q[0] = p[2]; q[1] = p[1]; q[2] = p[0];
            }
        } else {
            for (int x = 0; x < outW; ++x) {
                const uint8_t* p = s + static_cast<size_t>(x) * 4;
                uint8_t* q = d + static_cast<size_t>(x) * 3;
                uint8_t a = p[3];
                uint8_t bg = CheckerColor(x, y);
                q[0] = BlendChannel(p[2], a, bg);
                q[1] = BlendChannel(p[1], a, bg);
                q[2] = BlendChannel(p[0], a, bg);
            }
        }
    }
}

// ===========================================================================
// box downscale: integer premultiplied average over each source region
// ===========================================================================

void JxlDecoder::boxScale(int outW, int outH,
                          uint8_t* dst, int stride) const
{
    const double sx = static_cast<double>(width_)  / outW;
    const double sy = static_cast<double>(height_) / outH;
    const int ch = cache_channels_;
    const uint8_t* src = cache_.data();
    const size_t srcStride = static_cast<size_t>(width_) * ch;

    std::vector<int> x0(outW), x1(outW), y0(outH), y1(outH);
    for (int x = 0; x < outW; ++x) {
        x0[x] = std::min(width_  - 1, static_cast<int>(std::floor(x  * sx)));
        x1[x] = std::min(width_,     static_cast<int>(std::ceil ((x+1) * sx)));
        if (x1[x] <= x0[x]) x1[x] = x0[x] + 1;
    }
    for (int y = 0; y < outH; ++y) {
        y0[y] = std::min(height_ - 1, static_cast<int>(std::floor(y  * sy)));
        y1[y] = std::min(height_,     static_cast<int>(std::ceil ((y+1) * sy)));
        if (y1[y] <= y0[y]) y1[y] = y0[y] + 1;
    }

    for (int y = 0; y < outH; ++y) {
        uint8_t* d = dst + static_cast<size_t>(outH - 1 - y) * stride;
        for (int x = 0; x < outW; ++x) {
            uint64_t sr = 0, sg = 0, sb = 0, sa = 0;
            uint32_t sw = 0;
            for (int yy = y0[y]; yy < y1[y]; ++yy) {
                const uint8_t* row = src + static_cast<size_t>(yy) * srcStride;
                for (int xx = x0[x]; xx < x1[x]; ++xx) {
                    const uint8_t* p = row + static_cast<size_t>(xx) * ch;
                    uint32_t a = (ch == 4) ? p[3] : 255u;
                    sr += static_cast<uint64_t>(p[0]) * a;
                    sg += static_cast<uint64_t>(p[1]) * a;
                    sb += static_cast<uint64_t>(p[2]) * a;
                    sa += a;
                    ++sw;
                }
            }
            uint8_t r = 0, g = 0, b = 0;
            if (sa) {
                r = static_cast<uint8_t>(sr / sa);
                g = static_cast<uint8_t>(sg / sa);
                b = static_cast<uint8_t>(sb / sa);
            }
            uint8_t a = static_cast<uint8_t>((sa + sw / 2) / sw);
            uint8_t bg = CheckerColor(x, y);
            uint8_t* q = d + static_cast<size_t>(x) * 3;
            q[0] = BlendChannel(b, a, bg);
            q[1] = BlendChannel(g, a, bg);
            q[2] = BlendChannel(r, a, bg);
        }
    }
}

// ===========================================================================
// bilinear upscale: 16.16 fixed-point, premultiplied
// ===========================================================================

void JxlDecoder::bilinearScale(int outW, int outH,
                               uint8_t* dst, int stride) const
{
    const double sx = static_cast<double>(width_)  / outW;
    const double sy = static_cast<double>(height_) / outH;
    const int ch = cache_channels_;
    const uint8_t* src = cache_.data();
    const size_t srcStride = static_cast<size_t>(width_) * ch;

    std::vector<int> ix0(outW), ix1(outW), iy0(outH), iy1(outH);
    std::vector<uint32_t> wx(outW), wy(outH);
    auto axis = [](int out, double scale, int limit,
                   std::vector<int>& i0, std::vector<int>& i1,
                   std::vector<uint32_t>& w) {
        for (int o = 0; o < out; ++o) {
            double f = (o + 0.5) * scale - 0.5;
            int i = static_cast<int>(std::floor(f));
            uint32_t frac = static_cast<uint32_t>(std::lround((f - i) * 65536.0));
            if (frac > 65536u) frac = 65536u;
            i0[o] = std::max(0, std::min(limit - 1, i));
            i1[o] = std::max(0, std::min(limit - 1, i + 1));
            w[o] = frac;
        }
    };
    axis(outW, sx, width_,  ix0, ix1, wx);
    axis(outH, sy, height_, iy0, iy1, wy);

    auto sample = [&](int x, int y) -> const uint8_t* {
        return src + static_cast<size_t>(y) * srcStride
                   + static_cast<size_t>(x) * ch;
    };

    for (int y = 0; y < outH; ++y) {
        uint8_t* d = dst + static_cast<size_t>(outH - 1 - y) * stride;
        const uint64_t wy0 = 65536u - wy[y], wy1 = wy[y];
        for (int x = 0; x < outW; ++x) {
            const uint64_t wx0 = 65536u - wx[x], wx1 = wx[x];
            uint64_t sr = 0, sg = 0, sb = 0, sa = 0;
            const int xs[2] = { ix0[x], ix1[x] };
            const int ys[2] = { iy0[y], iy1[y] };
            for (int j = 0; j < 2; ++j) {
                for (int i = 0; i < 2; ++i) {
                    uint64_t w = (i ? wx1 : wx0) * (j ? wy1 : wy0);
                    if (!w) continue;
                    const uint8_t* p = sample(xs[i], ys[j]);
                    uint32_t a = (ch == 4) ? p[3] : 255u;
                    sr += static_cast<uint64_t>(p[0]) * a * w;
                    sg += static_cast<uint64_t>(p[1]) * a * w;
                    sb += static_cast<uint64_t>(p[2]) * a * w;
                    sa += static_cast<uint64_t>(a) * w;
                }
            }
            uint8_t r = 0, g = 0, b = 0;
            if (sa) {
                r = static_cast<uint8_t>(sr / sa);
                g = static_cast<uint8_t>(sg / sa);
                b = static_cast<uint8_t>(sb / sa);
            }
            uint8_t a = static_cast<uint8_t>(std::min<uint64_t>(255, sa >> 32));
            uint8_t bg = CheckerColor(x, y);
            uint8_t* q = d + static_cast<size_t>(x) * 3;
            q[0] = BlendChannel(b, a, bg);
            q[1] = BlendChannel(g, a, bg);
            q[2] = BlendChannel(r, a, bg);
        }
    }
}

// ===========================================================================
// getFrame - fill the whole DIB, then release the full-size cache
// ===========================================================================

bool JxlDecoder::getFrame(int index, uint8_t* dst, int stride, int outW, int outH)
{
    if (index != 0 || outW <= 0 || outH <= 0 || !dst
        || stride < outW * 3 || !ensurePixels()) {
        DebugJxlTrace("JxlDecoder::getFrame: invalid params idx=%d %dx%d",
                      index, outW, outH);
        return false;
    }

    if (outW == width_ && outH == height_) {
        copySameSize(outW, outH, dst, stride);
    } else {
        const double sx = static_cast<double>(width_)  / outW;
        const double sy = static_cast<double>(height_) / outH;
        if (sx >= 1.5 || sy >= 1.5)
            boxScale(outW, outH, dst, stride);
        else
            bilinearScale(outW, outH, dst, stride);
    }

    // Keep the decoded cache until the next decode / CloseImage so a second
    // PageDecode on this image (thumbnail -> full view) is essentially free.
    return true;
}
