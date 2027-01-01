// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// One ASCII luminance sample per 3x3 panel pixels fits the 512 KiB USB ring.
struct Opd2515UiShot {
    static constexpr unsigned Width = 560, Height = 840, Scale = 3;
    uint8_t pixels[Height][Width];
    uint8_t scratch[Width * Scale * 4];
    bool ready;

    template <class Source>
    void sample(Source *source, uint32_t width, uint32_t height, uint32_t stride) {
        ready = false;
        if (width != Width * Scale || height != Height * Scale || stride < sizeof(scratch) ||
            uint64_t(height) * stride > source->getLength()) return;
        static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (unsigned y = 0; y < Height; ++y) {
            const uint64_t offset = uint64_t(y * Scale + 1) * stride;
            if (source->readBytes(offset, scratch, sizeof(scratch)) != sizeof(scratch)) return;
            for (unsigned x = 0; x < Width; ++x) {
                const uint8_t *p = scratch + 4 * (x * Scale + 1);
                pixels[y][x] = alphabet[(29u * p[0] + 150u * p[1] + 77u * p[2]) >> 10];
            }
        }
        ready = true;
    }
};

extern "C" void opd2515_ui_snapshot(Opd2515UiShot *);
