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

// Runs the topology filters over made-up machines.

#include <cstdio>
#include <cstring>
#include <type_traits>

#include "common/processor_info.hpp"

using namespace selectcores;

namespace
{
    int sFailures = 0;

    void check(bool aCondition, const char* aWhat)
    {
        if (!aCondition)
        {
            std::printf("FAILED: %s\n", aWhat);
            ++sFailures;
        }
    }

    template <typename T>
    T at(const byte_buffer& aBuffer, std::size_t aOffset)
    {
        T result = {};
        if (aOffset + sizeof(T) <= aBuffer.size())
            std::memcpy(&result, aBuffer.data() + aOffset, sizeof(T));
        else
            check(false, "read past the end");
        return result;
    }

    template <typename T>
    void put(byte_buffer& aBuffer, std::size_t aOffset, std::type_identity_t<T> aValue)
    {
        std::memcpy(aBuffer.data() + aOffset, &aValue, sizeof(T));
    }

    // masksOffset is within the record; the group count is just before it.
    void add_record(byte_buffer& aBuffer, DWORD aRelationship, std::size_t aMasksOffset, WORD aGroupCount, std::initializer_list<GROUP_AFFINITY> aMasks, BYTE aFirst = 0, BYTE aSecond = 0)
    {
        std::size_t const start = aBuffer.size();
        std::size_t const size = aMasksOffset + aMasks.size() * sizeof(GROUP_AFFINITY);
        aBuffer.resize(start + size);
        put<DWORD>(aBuffer, start, aRelationship);
        put<DWORD>(aBuffer, start + 4, static_cast<DWORD>(size));
        put<BYTE>(aBuffer, start + 8, aFirst);
        put<BYTE>(aBuffer, start + 9, aSecond);
        put<WORD>(aBuffer, start + aMasksOffset - 2, aGroupCount);
        std::size_t offset = start + aMasksOffset;
        for (auto const& mask : aMasks)
        {
            put<GROUP_AFFINITY>(aBuffer, offset, mask);
            offset += sizeof(GROUP_AFFINITY);
        }
    }

    GROUP_AFFINITY affinity(KAFFINITY aMask, WORD aGroup = 0)
    {
        GROUP_AFFINITY result = {};
        result.Mask = aMask;
        result.Group = aGroup;
        return result;
    }

    constexpr std::size_t MasksOffset = 32;
    constexpr std::size_t CacheMasksOffset = 40;

    void test_map()
    {
        cpu_map const map{ 0, 0b01010101 };
        check(map.count == 4, "count");
        check(map.virtual_mask() == 0b1111, "virtual mask");
        check(map.to_virtual(4) == 2 && map.toReal[2] == 4, "processor 4 is the third");
        check(!map.visible(5), "processor 5 is hidden");
        check(map.to_virtual_mask(0b00001111) == 0b0011, "to virtual");
        check(map.to_real_mask(0b1010) == 0b01000100, "to real");
        check(map.to_real_mask(map.virtual_mask()) == map.realMask, "round trip");

        cpu_map const all{ 0, ~0ull };
        check(all.count == 64 && all.virtual_mask() == ~0ull && all.to_virtual(63) == 63, "all 64");
        cpu_map const last{ 0, 1ull << 63 };
        check(last.count == 1 && last.to_virtual(63) == 0 && last.to_real_mask(1) == 1ull << 63, "only the 64th");
    }

    // 4 cores with 2 threads each; cores 0, 1 and 2 selected, with one thread each.
    void test_one_thread_per_core()
    {
        cpu_map const map{ 0, 0b00010101 };
        byte_buffer info;
        for (int i = 0; i < 4; ++i)
            add_record(info, RelationProcessorCore, MasksOffset, 1, { affinity(static_cast<KAFFINITY>(3) << (i * 2)) }, LTP_PC_SMT, 1);
        for (int i = 0; i < 2; ++i) // each cache shared by two cores; no group count, as before Windows 10 20H2
            add_record(info, RelationCache, CacheMasksOffset, 0, { affinity(static_cast<KAFFINITY>(15) << (i * 4)) }, 3);
        add_record(info, RelationProcessorPackage, MasksOffset, 1, { affinity(0xFF) });

        auto const result = filter_processor_info_ex(map, info);
        std::size_t const coreSize = MasksOffset + sizeof(GROUP_AFFINITY);
        std::size_t const cacheSize = CacheMasksOffset + sizeof(GROUP_AFFINITY);
        check(result.size() == 3 * coreSize + 2 * cacheSize + coreSize, "hidden core dropped, the rest kept");
        for (std::size_t i = 0; i < 3; ++i)
        {
            check(at<GROUP_AFFINITY>(result, i * coreSize + MasksOffset).Mask == static_cast<KAFFINITY>(1) << i, "cores are numbered 0, 1, 2");
            check(at<BYTE>(result, i * coreSize + 8) == 0, "no longer multithreaded");
            check(at<BYTE>(result, i * coreSize + 9) == 1, "efficiency class kept");
        }
        check(at<GROUP_AFFINITY>(result, 3 * coreSize + CacheMasksOffset).Mask == 0b011, "first cache has two cores");
        check(at<WORD>(result, 3 * coreSize + CacheMasksOffset - 2) == 0, "old cache record keeps its missing count");
        check(at<GROUP_AFFINITY>(result, 3 * coreSize + cacheSize + CacheMasksOffset).Mask == 0b100, "second cache has one");
        check(at<GROUP_AFFINITY>(result, 3 * coreSize + 2 * cacheSize + MasksOffset).Mask == 0b111, "package has three");
        check(filter_processor_info_ex(map, result).size() > 0, "output can be parsed");
    }

    // Two processor groups; the selection is in the second.
    void test_groups()
    {
        cpu_map const map{ 1, 0b1100 };
        byte_buffer info;
        add_record(info, RelationProcessorCore, MasksOffset, 1, { affinity(0b1100, 0) });
        add_record(info, RelationProcessorCore, MasksOffset, 1, { affinity(0b1100, 1) });
        add_record(info, RelationProcessorPackage, MasksOffset, 2, { affinity(0xFF, 0), affinity(0xFF, 1) });
        std::size_t const start = info.size();
        std::size_t const groupSize = MasksOffset + 2 * sizeof(PROCESSOR_GROUP_INFO);
        info.resize(start + groupSize);
        put<DWORD>(info, start, RelationGroup);
        put<DWORD>(info, start + 4, static_cast<DWORD>(groupSize));

        auto const result = filter_processor_info_ex(map, info);
        std::size_t const size = MasksOffset + sizeof(GROUP_AFFINITY);
        check(result.size() == 2 * size + MasksOffset + sizeof(PROCESSOR_GROUP_INFO), "one core, one package, one group");
        check(at<GROUP_AFFINITY>(result, MasksOffset).Mask == 0b11 && at<GROUP_AFFINITY>(result, MasksOffset).Group == 0, "core is in group 0 now");
        check(at<BYTE>(result, 8) == LTP_PC_SMT, "still multithreaded");
        check(at<WORD>(result, size + MasksOffset - 2) == 1, "package is in one group");
        check(at<WORD>(result, 2 * size + 8) == 1, "there is one group");
        auto const group = at<PROCESSOR_GROUP_INFO>(result, 2 * size + MasksOffset);
        check(group.ActiveProcessorCount == 2 && group.MaximumProcessorCount == 2 && group.ActiveProcessorMask == 0b11, "with two processors");
    }

    void test_cpu_sets()
    {
        cpu_map const map{ 0, 0b11001000 }; // 3, 6 and 7
        byte_buffer info;
        for (BYTE i = 0; i < 8; ++i)
        {
            SYSTEM_CPU_SET_INFORMATION record = {};
            record.Size = sizeof(record);
            record.CpuSet.Id = 0x100u + i;
            record.CpuSet.LogicalProcessorIndex = i;
            record.CpuSet.CoreIndex = i & 0xFE;
            record.CpuSet.LastLevelCacheIndex = i & 0xFC;
            info.resize(info.size() + sizeof(record));
            std::memcpy(info.data() + info.size() - sizeof(record), &record, sizeof(record));
        }
        auto const result = filter_cpu_sets(map, info);
        check(result.size() == 3 * sizeof(SYSTEM_CPU_SET_INFORMATION), "three CPU sets");
        auto const get = [&](std::size_t i) { return at<SYSTEM_CPU_SET_INFORMATION>(result, i * sizeof(SYSTEM_CPU_SET_INFORMATION)).CpuSet; };
        check(get(0).Id == 0x103 && get(0).LogicalProcessorIndex == 0 && get(0).CoreIndex == 0 && get(0).LastLevelCacheIndex == 0, "processor 3");
        check(get(1).Id == 0x106 && get(1).LogicalProcessorIndex == 1 && get(1).CoreIndex == 1 && get(1).LastLevelCacheIndex == 1, "processor 6");
        check(get(2).Id == 0x107 && get(2).LogicalProcessorIndex == 2 && get(2).CoreIndex == 1 && get(2).LastLevelCacheIndex == 1, "processor 7 shares its core");
    }

    void test_old_style()
    {
        cpu_map const map{ 0, 0b0101 };
        byte_buffer info(3 * sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
        for (std::size_t i = 0; i < 3; ++i)
        {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION record = {};
            record.Relationship = RelationProcessorCore;
            record.ProcessorMask = static_cast<ULONG_PTR>(3) << (i * 2);
            record.ProcessorCore.Flags = 1;
            std::memcpy(info.data() + i * sizeof(record), &record, sizeof(record));
        }
        auto const result = filter_processor_info(map, info);
        check(result.size() == 2 * sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION), "two cores");
        auto const second = at<SYSTEM_LOGICAL_PROCESSOR_INFORMATION>(result, sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
        check(second.ProcessorMask == 0b10 && second.ProcessorCore.Flags == 0, "second core is processor 1");
    }

    void test_malformed()
    {
        cpu_map const map{ 0, 1 };
        byte_buffer info;
        add_record(info, RelationProcessorCore, MasksOffset, 1, { affinity(1) });
        std::size_t const good = info.size();
        info.resize(good + 12);
        put<DWORD>(info, good + 4, 0); // a record of size zero would loop for ever
        check(filter_processor_info_ex(map, info).size() == good, "stops at a zero-sized record");
        put<DWORD>(info, good + 4, 1000);
        check(filter_processor_info_ex(map, info).size() == good, "stops at a truncated record");
    }
}

int main()
{
    test_map();
    test_one_thread_per_core();
    test_groups();
    test_cpu_sets();
    test_old_style();
    test_malformed();
    std::printf(sFailures == 0 ? "All passed\n" : "%d failed\n", sFailures);
    return sFailures == 0 ? 0 : 1;
}
