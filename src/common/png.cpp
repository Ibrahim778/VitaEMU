#include "common/png.h"

#include <algorithm>
#include <stdexcept>

namespace vitaemu {

namespace {

void put32(Bytes& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>(v >> shift));
}

void chunk(Bytes& file, const char* type, const Bytes& body) {
    put32(file, static_cast<std::uint32_t>(body.size()));
    const std::size_t from = file.size();
    file.insert(file.end(), type, type + 4);
    file.insert(file.end(), body.begin(), body.end());
    std::uint32_t crc = ~0u;
    for (std::size_t i = from; i < file.size(); i++) {
        crc ^= file[i];
        for (int bit = 0; bit < 8; bit++)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    put32(file, ~crc);
}

}  // namespace

Bytes png_file(unsigned width, unsigned height, std::span<const std::uint32_t> pixels) {
    if (!width || !height || pixels.size() != std::size_t{width} * height)
        throw std::invalid_argument("png: the size does not fit the pixels");
    Bytes rows;
    rows.reserve((std::size_t{width} * 3 + 1) * height);
    for (unsigned y = 0; y < height; y++) {
        rows.push_back(0);  // no filter
        for (const std::uint32_t p : pixels.subspan(std::size_t{y} * width, width)) {
            for (int shift : {0, 8, 16})
                rows.push_back(static_cast<std::uint8_t>(p >> shift));
        }
    }
    Bytes data = {0x78, 0x01};  // zlib, with blocks that are stored
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const std::uint8_t v : rows) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    for (std::size_t at = 0; at < rows.size();) {
        const std::size_t n = std::min<std::size_t>(rows.size() - at, 0xFFFF);
        data.push_back(at + n == rows.size());
        for (const std::size_t v : {n, n ^ 0xFFFF}) {
            data.push_back(static_cast<std::uint8_t>(v));
            data.push_back(static_cast<std::uint8_t>(v >> 8));
        }
        data.insert(data.end(), rows.begin() + static_cast<std::ptrdiff_t>(at),
                    rows.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
    }
    put32(data, b << 16 | a);

    Bytes header;
    put32(header, width);
    put32(header, height);
    header.insert(header.end(), {8, 2, 0, 0, 0});  // 8 bits each of red, green and blue
    Bytes file = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    chunk(file, "IHDR", header);
    chunk(file, "IDAT", data);
    chunk(file, "IEND", {});
    return file;
}

}  // namespace vitaemu
