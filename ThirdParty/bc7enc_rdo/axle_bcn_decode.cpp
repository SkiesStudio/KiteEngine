#include "axle_bcn_decode.hpp"
#include "bc7decomp.h"

#include <algorithm>
#include <cstring>

namespace Axle::BCn {

    namespace {

        inline uint16_t ReadU16LE(const uint8_t* p) {
            return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
        }

        inline uint32_t ReadU32LE(const uint8_t* p) {
            return static_cast<uint32_t>(p[0]) |
                   (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) |
                   (static_cast<uint32_t>(p[3]) << 24);
        }

        inline uint64_t ReadU48LE(const uint8_t* p) {
            uint64_t v = 0;
            for (int i = 0; i < 6; ++i) {
                v |= static_cast<uint64_t>(p[i]) << (i * 8);
            }
            return v;
        }

        inline void UnpackRGB565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
            const uint32_t r5 = (c >> 11) & 0x1Fu;
            const uint32_t g6 = (c >> 5) & 0x3Fu;
            const uint32_t b5 = c & 0x1Fu;
            r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
            b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
        }

        void DecodeScalarAlphaBlock(const uint8_t block[8], uint8_t outValues[16]) {
            const uint8_t a0 = block[0];
            const uint8_t a1 = block[1];
            uint8_t palette[8]{};
            palette[0] = a0;
            palette[1] = a1;
            if (a0 > a1) {
                for (int i = 1; i <= 6; ++i) {
                    palette[1 + i] = static_cast<uint8_t>(((7 - i) * a0 + i * a1 + 3) / 7);
                }
            } else {
                for (int i = 1; i <= 4; ++i) {
                    palette[1 + i] = static_cast<uint8_t>(((5 - i) * a0 + i * a1 + 2) / 5);
                }
                palette[6] = 0;
                palette[7] = 255;
            }
            const uint64_t bits = ReadU48LE(block + 2);
            for (int i = 0; i < 16; ++i) {
                const uint32_t idx = static_cast<uint32_t>((bits >> (i * 3)) & 0x7ull);
                outValues[i] = palette[idx];
            }
        }

        void DecodeBC1Color(const uint8_t block[8], bool allowPunchthrough, uint8_t outRGBA[64]) {
            const uint16_t c0 = ReadU16LE(block);
            const uint16_t c1 = ReadU16LE(block + 2);
            const uint32_t indices = ReadU32LE(block + 4);

            uint8_t pal[4][4]{};
            UnpackRGB565(c0, pal[0][0], pal[0][1], pal[0][2]);
            pal[0][3] = 255;
            UnpackRGB565(c1, pal[1][0], pal[1][1], pal[1][2]);
            pal[1][3] = 255;

            if (!allowPunchthrough || c0 > c1) {
                for (int ch = 0; ch < 3; ++ch) {
                    pal[2][ch] = static_cast<uint8_t>((2 * pal[0][ch] + pal[1][ch] + 1) / 3);
                    pal[3][ch] = static_cast<uint8_t>((pal[0][ch] + 2 * pal[1][ch] + 1) / 3);
                }
                pal[2][3] = 255;
                pal[3][3] = 255;
            } else {
                for (int ch = 0; ch < 3; ++ch) {
                    pal[2][ch] = static_cast<uint8_t>((pal[0][ch] + pal[1][ch]) / 2);
                    pal[3][ch] = 0;
                }
                pal[2][3] = 255;
                pal[3][3] = 0;
            }

            for (int i = 0; i < 16; ++i) {
                const uint32_t idx = (indices >> (i * 2)) & 0x3u;
                outRGBA[i * 4 + 0] = pal[idx][0];
                outRGBA[i * 4 + 1] = pal[idx][1];
                outRGBA[i * 4 + 2] = pal[idx][2];
                outRGBA[i * 4 + 3] = pal[idx][3];
            }
        }

    } // namespace

    bool DecodeBC1Block(const uint8_t block[8], uint8_t outRGBA[64]) {
        if (!block || !outRGBA) return false;
        DecodeBC1Color(block, true, outRGBA);
        return true;
    }

    bool DecodeBC3Block(const uint8_t block[16], uint8_t outRGBA[64]) {
        if (!block || !outRGBA) return false;
        uint8_t alphas[16]{};
        DecodeScalarAlphaBlock(block, alphas);
        DecodeBC1Color(block + 8, false, outRGBA);
        for (int i = 0; i < 16; ++i) {
            outRGBA[i * 4 + 3] = alphas[i];
        }
        return true;
    }

    bool DecodeBC4Block(const uint8_t block[8], uint8_t outRGBA[64]) {
        if (!block || !outRGBA) return false;
        uint8_t reds[16]{};
        DecodeScalarAlphaBlock(block, reds);
        for (int i = 0; i < 16; ++i) {
            outRGBA[i * 4 + 0] = reds[i];
            outRGBA[i * 4 + 1] = 0;
            outRGBA[i * 4 + 2] = 0;
            outRGBA[i * 4 + 3] = 255;
        }
        return true;
    }

    bool DecodeBC5Block(const uint8_t block[16], uint8_t outRGBA[64]) {
        if (!block || !outRGBA) return false;
        uint8_t reds[16]{};
        uint8_t greens[16]{};
        DecodeScalarAlphaBlock(block, reds);
        DecodeScalarAlphaBlock(block + 8, greens);
        for (int i = 0; i < 16; ++i) {
            outRGBA[i * 4 + 0] = reds[i];
            outRGBA[i * 4 + 1] = greens[i];
            outRGBA[i * 4 + 2] = 0;
            outRGBA[i * 4 + 3] = 255;
        }
        return true;
    }

    bool DecodeBC7Block(const uint8_t block[16], uint8_t outRGBA[64]) {
        if (!block || !outRGBA) return false;
        bc7decomp::color_rgba pixels[16];
        if (!bc7decomp::unpack_bc7(block, pixels)) {
            return false;
        }
        for (int i = 0; i < 16; ++i) {
            outRGBA[i * 4 + 0] = pixels[i].r;
            outRGBA[i * 4 + 1] = pixels[i].g;
            outRGBA[i * 4 + 2] = pixels[i].b;
            outRGBA[i * 4 + 3] = pixels[i].a;
        }
        return true;
    }

    bool DecodeSurfaceToRGBA8(DecodeFormat format,
                              uint32_t width,
                              uint32_t height,
                              const uint8_t* srcBlocks,
                              size_t srcSize,
                              std::vector<uint8_t>& outRGBA8) {
        outRGBA8.clear();
        if (!srcBlocks || width == 0 || height == 0) return false;

        const size_t blockBytes = (format == DecodeFormat::BC1 || format == DecodeFormat::BC4) ? 8u : 16u;
        const uint32_t blocksX = (width + 3u) / 4u;
        const uint32_t blocksY = (height + 3u) / 4u;
        const size_t expectedSize = static_cast<size_t>(blocksX) * blocksY * blockBytes;
        if (srcSize < expectedSize) return false;

        outRGBA8.resize(static_cast<size_t>(width) * height * 4u, 0);
        uint8_t blockRGBA[64]{};

        for (uint32_t by = 0; by < blocksY; ++by) {
            for (uint32_t bx = 0; bx < blocksX; ++bx) {
                const uint8_t* blk = srcBlocks + (static_cast<size_t>(by) * blocksX + bx) * blockBytes;
                bool ok = false;
                switch (format) {
                    case DecodeFormat::BC1: ok = DecodeBC1Block(blk, blockRGBA); break;
                    case DecodeFormat::BC3: ok = DecodeBC3Block(blk, blockRGBA); break;
                    case DecodeFormat::BC4: ok = DecodeBC4Block(blk, blockRGBA); break;
                    case DecodeFormat::BC5: ok = DecodeBC5Block(blk, blockRGBA); break;
                    case DecodeFormat::BC7: ok = DecodeBC7Block(blk, blockRGBA); break;
                }
                if (!ok) {
                    outRGBA8.clear();
                    return false;
                }

                const uint32_t maxY = (std::min)(4u, height - by * 4u);
                const uint32_t maxX = (std::min)(4u, width - bx * 4u);
                for (uint32_t py = 0; py < maxY; ++py) {
                    const uint32_t dstY = by * 4u + py;
                    const uint8_t* srcRow = blockRGBA + static_cast<size_t>(py) * 4u * 4u;
                    uint8_t* dstRow = outRGBA8.data() + (static_cast<size_t>(dstY) * width + bx * 4u) * 4u;
                    std::memcpy(dstRow, srcRow, static_cast<size_t>(maxX) * 4u);
                }
            }
        }
        return true;
    }

} // namespace Axle::BCn
