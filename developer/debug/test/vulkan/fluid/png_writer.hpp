#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <zlib.h>

namespace png_writer {

inline uint32_t crc32_chunk(const char type[4], const uint8_t* data, size_t len) {
    uint32_t crc = static_cast<uint32_t>(::crc32(0L, Z_NULL, 0));
    crc = static_cast<uint32_t>(::crc32(crc, reinterpret_cast<const Bytef*>(type), 4));
    if (len > 0 && data != nullptr) {
        crc = static_cast<uint32_t>(::crc32(crc, data, static_cast<uInt>(len)));
    }
    return crc;
}

inline void write_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

inline void append_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    write_be32(out, static_cast<uint32_t>(len));
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data != nullptr) {
        out.insert(out.end(), data, data + len);
    }
    write_be32(out, crc32_chunk(type, data, len));
}

// Writes an 8-bit RGBA image (row-major, top-to-bottom) to a PNG file.
inline bool write_rgba_png(const std::string& path, uint32_t width, uint32_t height,
                           const uint8_t* rgba, bool bgra_input = false) {
    if (width == 0 || height == 0 || rgba == nullptr) return false;

    const size_t row_bytes = static_cast<size_t>(width) * 4;
    std::vector<uint8_t> raw(static_cast<size_t>(height) * (row_bytes + 1));

    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* dst = raw.data() + static_cast<size_t>(y) * (row_bytes + 1);
        const uint8_t* src = rgba + static_cast<size_t>(y) * row_bytes;
        dst[0] = 0; // Filter type 0 (None)
        if (!bgra_input) {
            std::memcpy(dst + 1, src, row_bytes);
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                dst[1 + x * 4 + 0] = src[x * 4 + 2];
                dst[1 + x * 4 + 1] = src[x * 4 + 1];
                dst[1 + x * 4 + 2] = src[x * 4 + 0];
                dst[1 + x * 4 + 3] = 255;
            }
        }
    }

    uLongf comp_bound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> compressed(comp_bound);
    int zres = compress2(compressed.data(), &comp_bound, raw.data(),
                         static_cast<uLong>(raw.size()), 1); // fast zlib level 1
    if (zres != Z_OK) return false;
    compressed.resize(comp_bound);

    std::vector<uint8_t> png;
    png.reserve(compressed.size() + 64);

    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    ihdr.reserve(13);
    write_be32(ihdr, width);
    write_be32(ihdr, height);
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // color type RGBA
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    append_chunk(png, "IHDR", ihdr.data(), ihdr.size());

    append_chunk(png, "IDAT", compressed.data(), compressed.size());
    append_chunk(png, "IEND", nullptr, 0);

    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const size_t written = std::fwrite(png.data(), 1, png.size(), fp);
    std::fclose(fp);
    return written == png.size();
}

} // namespace png_writer
