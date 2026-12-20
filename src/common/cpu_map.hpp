/*
    Copyright (C) 2026 Leigh Johnston

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.
*/

#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace selectcores
{
    // The processors a program is allowed to see. It sees them as processors 0..count-1 of processor
    // group 0 ("virtual"), whatever they really are ("real"), because programs routinely use the
    // current processor number to index an array with one element per processor.
    struct cpu_map
    {
        std::uint16_t group = 0;
        std::uint64_t realMask = 0;
        std::uint32_t count = 0;
        std::array<std::uint8_t, 64> toReal = {};

        cpu_map() = default;
        cpu_map(std::uint16_t aGroup, std::uint64_t aRealMask) :
            group{ aGroup }, realMask{ aRealMask }
        {
            for (std::uint32_t real = 0; real < 64; ++real)
                if (aRealMask & (1ull << real))
                    toReal[count++] = static_cast<std::uint8_t>(real);
        }

        std::uint64_t virtual_mask() const
        {
            return count == 64 ? ~0ull : (1ull << count) - 1ull;
        }

        bool visible(std::uint32_t aReal) const
        {
            return aReal < 64 && (realMask & (1ull << aReal)) != 0;
        }

        // Precondition for a meaningful result: visible(aReal).
        std::uint32_t to_virtual(std::uint32_t aReal) const
        {
            return visible(aReal) ? static_cast<std::uint32_t>(std::popcount(realMask & ((1ull << aReal) - 1ull))) : 0u;
        }

        // Hidden processors are dropped.
        std::uint64_t to_virtual_mask(std::uint64_t aReal) const
        {
            std::uint64_t result = 0;
            for (std::uint32_t v = 0; v < count; ++v)
                if (aReal & (1ull << toReal[v]))
                    result |= 1ull << v;
            return result;
        }

        std::uint64_t to_real_mask(std::uint64_t aVirtual) const
        {
            std::uint64_t result = 0;
            for (std::uint32_t v = 0; v < count; ++v)
                if (aVirtual & (1ull << v))
                    result |= 1ull << toReal[v];
            return result;
        }
    };
}
