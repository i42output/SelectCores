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

#include "app/topology.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <functional>
#include <map>
#include <set>

#include <windows.h>

namespace selectcores
{
    bool topology::multithreaded() const
    {
        return std::any_of(cores.begin(), cores.end(), [](const core& c) { return std::popcount(c.processors) > 1; });
    }

    std::uint64_t topology::processors(std::uint64_t aCores, bool aAllThreads) const
    {
        std::uint64_t result = 0;
        for (std::size_t i = 0; i < cores.size(); ++i)
            if (aCores & (1ull << i))
                result |= cores[i].used(aAllThreads);
        return result;
    }

    topology query_topology()
    {
        DWORD size = 0;
        GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
        std::vector<std::byte> buffer(size);
        if (size == 0 || !GetLogicalProcessorInformationEx(RelationProcessorCore,
                reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()), &size))
            return {};

        struct found_core { std::uint64_t processors; BYTE efficiencyClass; };
        std::map<std::uint16_t, std::vector<found_core>> groups;
        std::size_t total = 0;
        for (DWORD i = 0; i < size;)
        {
            auto const& info = *reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + i);
            // A core is never split between groups, so it has exactly one mask.
            auto const& affinity = info.Processor.GroupMask[0];
            groups[affinity.Group].push_back({ affinity.Mask, info.Processor.EfficiencyClass });
            ++total;
            i += info.Size;
        }

        // Windows only lets a job's affinity cover one group of (up to) 64 logical processors, so on
        // machines with more than that, offer the group with the most cores.
        auto const largest = std::max_element(groups.begin(), groups.end(),
            [](auto const& a, auto const& b) { return a.second.size() < b.second.size(); });
        if (largest == groups.end())
            return {};

        auto& found = largest->second;
        std::stable_sort(found.begin(), found.end(),
            [](const found_core& a, const found_core& b) { return a.efficiencyClass > b.efficiencyClass; });

        // A higher efficiency class is a faster, less efficient core.
        std::set<BYTE, std::greater<BYTE>> classes;
        for (auto const& g : groups)
            for (auto const& c : g.second)
                classes.insert(c.efficiencyClass);
        auto const type = [&](BYTE aClass)
        {
            if (classes.size() == 1)
                return core_type::Standard;
            if (aClass == *classes.begin())
                return core_type::Performance;
            if (classes.size() > 2 && aClass == *classes.rbegin())
                return core_type::LowPower;
            return core_type::Efficient;
        };

        topology result;
        result.group = largest->first;
        result.hiddenByGroup = static_cast<std::uint32_t>(total - found.size());
        for (auto const& c : found)
            result.cores.push_back({ c.processors, type(c.efficiencyClass) });
        return result;
    }

    const wchar_t* short_name(core_type aType)
    {
        switch (aType)
        {
        case core_type::Performance: return L"P-core";
        case core_type::Efficient:   return L"E-core";
        case core_type::LowPower:    return L"LP-E";
        default:                     return L"Core";
        }
    }

    const wchar_t* long_name(core_type aType)
    {
        switch (aType)
        {
        case core_type::Performance: return L"High performance";
        case core_type::Efficient:   return L"Efficient";
        case core_type::LowPower:    return L"Low power";
        default:                     return L"Standard";
        }
    }
}
