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

#include <bit>
#include <string>

#include "app/topology.hpp"

namespace selectcores
{
    struct selection
    {
        std::uint32_t range = 1;     // the first so many cores...
        bool allThreads = false;     // all of each core's hardware threads, rather than one per core
        bool individual = false;     // ...or, if this is set, the ones picked below
        std::uint64_t picked = 0;    // bit n is topology::cores[n]

        // In the same form as `picked`.
        std::uint64_t cores() const
        {
            return individual ? picked : range >= 64 ? ~0ull : (1ull << range) - 1ull;
        }
        bool includes(std::size_t aCore) const { return (cores() & (1ull << aCore)) != 0; }
        std::uint32_t count() const { return static_cast<std::uint32_t>(std::popcount(cores())); }
    };

    // The message is a sentence for the user.
    struct launch_error
    {
        std::wstring message;
    };

    struct launch_result
    {
        std::wstring message;
        bool warning = false;
    };

    // Starts the program behind a dropped file so that it, and everything it starts, is confined to the
    // selected cores and sees only those. Throws launch_error.
    launch_result launch(const std::wstring& aFile, const topology& aTopology, const selection& aSelection);

    std::wstring count_of(std::uint32_t aCount, const wchar_t* aSingular); // "1 core", "2 cores"
}
