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

#include <cstdint>
#include <string>
#include <vector>

namespace selectcores
{
    enum class core_type
    {
        Standard,    // every core in the machine is the same
        Performance,
        Efficient,
        LowPower     // the slowest kind, on machines with three kinds
    };

    struct core
    {
        std::uint64_t processors; // the logical processors (hardware threads) of this core, within the group
        core_type type;

        // The ones to use: all of them, or just the first.
        std::uint64_t used(bool aAllThreads) const { return aAllThreads ? processors : processors & (~processors + 1); }
    };

    // The cores that can be selected, best first: choosing a range of n cores means the first n of these.
    struct topology
    {
        std::uint16_t group = 0; // the processor group they are all in
        std::uint32_t hiddenByGroup = 0; // cores that can't be offered because they are in another group
        std::vector<core> cores;

        bool multithreaded() const;
        // The logical processors to use for some of the cores. Bit n of aCores is cores[n].
        std::uint64_t processors(std::uint64_t aCores, bool aAllThreads) const;
    };

    topology query_topology();

    const wchar_t* short_name(core_type aType); // as drawn on the chip
    const wchar_t* long_name(core_type aType);
}
