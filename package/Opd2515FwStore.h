// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stddef.h>
#include <stdint.h>

// Device mappings reject DC ZVA and unaligned stores. A null source clears the BSS tail.
static inline void storeFwBytes(volatile uint8_t *dst, const uint8_t *src, size_t len) {
    while (len && (reinterpret_cast<uintptr_t>(dst) & 7u)) {
        *dst++ = src ? *src++ : 0;
        --len;
    }
    while (len >= sizeof(uint64_t)) {
        uint64_t word = 0;
        if (src) {
            __builtin_memcpy(&word, src, sizeof(word));
            src += sizeof(word);
        }
        *reinterpret_cast<volatile uint64_t *>(dst) = word;
        dst += sizeof(word);
        len -= sizeof(word);
    }
    while (len) {
        *dst++ = src ? *src++ : 0;
        --len;
    }
}
