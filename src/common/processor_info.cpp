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

#include "common/processor_info.hpp"

#include <algorithm>
#include <cstring>

namespace selectcores
{
    namespace
    {
        // Every SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX record is { Relationship, Size, payload }. The
        // payloads that carry affinities all end with { WORD GroupCount; GROUP_AFFINITY masks[]; }, but
        // older SDK headers spell that differently, so the offsets are given here rather than taken
        // from whichever headers happen to be installed.
        constexpr std::size_t HeaderSize = 8;

        constexpr DWORD RelationCore = 0;
        constexpr DWORD RelationNuma = 1;
        constexpr DWORD RelationCacheLevel = 2;
        constexpr DWORD RelationPackage = 3;
        constexpr DWORD RelationGroups = 4;
        constexpr DWORD RelationDie = 5;
        constexpr DWORD RelationNumaEx = 6;
        constexpr DWORD RelationModule = 7;

        template <typename T>
        T read(const std::byte* aFrom)
        {
            T result;
            std::memcpy(&result, aFrom, sizeof(T));
            return result;
        }

        template <typename T>
        void write(std::byte* aTo, const T& aValue)
        {
            std::memcpy(aTo, &aValue, sizeof(T));
        }

        void append(byte_buffer& aTo, const std::byte* aFrom, std::size_t aSize)
        {
            aTo.insert(aTo.end(), aFrom, aFrom + aSize);
        }

        std::size_t masks_offset(DWORD aRelationship)
        {
            switch (aRelationship)
            {
            case RelationCore:
            case RelationPackage:
            case RelationDie:
            case RelationModule:
            case RelationNuma:
            case RelationNumaEx:
                return HeaderSize + 24;
            case RelationCacheLevel:
                return HeaderSize + 32;
            default:
                return 0;
            }
        }

        void filter_masks(const cpu_map& aMap, const std::byte* aRecord, std::size_t aSize, std::size_t aMasksOffset, byte_buffer& aResult)
        {
            // Zero means one: before Windows 10 20H2 the cache and NUMA records had no count.
            std::size_t const groups = std::max<std::size_t>(1u, read<WORD>(aRecord + aMasksOffset - sizeof(WORD)));
            std::uint64_t visible = 0;
            for (std::size_t i = 0; i < groups && aMasksOffset + (i + 1) * sizeof(GROUP_AFFINITY) <= aSize; ++i)
            {
                auto const affinity = read<GROUP_AFFINITY>(aRecord + aMasksOffset + i * sizeof(GROUP_AFFINITY));
                if (affinity.Group == aMap.group)
                    visible |= aMap.to_virtual_mask(affinity.Mask);
            }
            if (visible == 0)
                return;

            std::size_t const start = aResult.size();
            std::size_t const size = aMasksOffset + sizeof(GROUP_AFFINITY);
            append(aResult, aRecord, size);
            std::byte* const out = aResult.data() + start;
            GROUP_AFFINITY affinity = {};
            affinity.Mask = static_cast<KAFFINITY>(visible);
            write(out + 4, static_cast<DWORD>(size));
            if (read<WORD>(out + aMasksOffset - sizeof(WORD)) != 0)
                write(out + aMasksOffset - sizeof(WORD), WORD{ 1 });
            write(out + aMasksOffset, affinity);
            if (read<DWORD>(out) == RelationCore)
                write(out + HeaderSize, static_cast<BYTE>(std::popcount(visible) > 1 ? LTP_PC_SMT : 0));
        }

        void append_group(const cpu_map& aMap, byte_buffer& aResult)
        {
            PROCESSOR_GROUP_INFO group = {};
            group.MaximumProcessorCount = static_cast<BYTE>(aMap.count);
            group.ActiveProcessorCount = static_cast<BYTE>(aMap.count);
            group.ActiveProcessorMask = static_cast<KAFFINITY>(aMap.virtual_mask());

            std::size_t const start = aResult.size();
            std::size_t const size = HeaderSize + 24 + sizeof(group);
            aResult.resize(start + size);
            std::byte* const out = aResult.data() + start;
            write(out, RelationGroups);
            write(out + 4, static_cast<DWORD>(size));
            write(out + HeaderSize, WORD{ 1 });     // MaximumGroupCount
            write(out + HeaderSize + 2, WORD{ 1 }); // ActiveGroupCount
            write(out + HeaderSize + 24, group);
        }
    }

    byte_buffer filter_processor_info(const cpu_map& aMap, const byte_buffer& aInfo)
    {
        using record_type = SYSTEM_LOGICAL_PROCESSOR_INFORMATION;
        byte_buffer result;
        for (std::size_t i = 0; i + sizeof(record_type) <= aInfo.size(); i += sizeof(record_type))
        {
            auto record = read<record_type>(aInfo.data() + i);
            std::uint64_t const visible = aMap.to_virtual_mask(record.ProcessorMask);
            if (visible == 0)
                continue;
            record.ProcessorMask = static_cast<ULONG_PTR>(visible);
            if (record.Relationship == RelationProcessorCore)
                record.ProcessorCore.Flags = std::popcount(visible) > 1 ? 1 : 0;
            append(result, reinterpret_cast<const std::byte*>(&record), sizeof(record));
        }
        return result;
    }

    byte_buffer filter_processor_info_ex(const cpu_map& aMap, const byte_buffer& aInfo)
    {
        byte_buffer result;
        for (std::size_t i = 0; i + HeaderSize <= aInfo.size();)
        {
            const std::byte* const record = aInfo.data() + i;
            DWORD const relationship = read<DWORD>(record);
            std::size_t const size = read<DWORD>(record + 4);
            if (size < HeaderSize || size > aInfo.size() - i)
                break;
            std::size_t const masksOffset = masks_offset(relationship);
            if (relationship == RelationGroups)
                append_group(aMap, result);
            else if (masksOffset != 0 && masksOffset + sizeof(GROUP_AFFINITY) <= size)
                filter_masks(aMap, record, size, masksOffset, result);
            else
                append(result, record, size);
            i += size;
        }
        return result;
    }

    byte_buffer filter_cpu_sets(const cpu_map& aMap, const byte_buffer& aInfo)
    {
        using record_type = SYSTEM_CPU_SET_INFORMATION;

        byte_buffer result;
        // CoreIndex and LastLevelCacheIndex are the index of the first processor sharing that core or
        // cache. That processor may be hidden, so use the first visible one that shares it.
        std::array<int, 256> firstInCore;
        std::array<int, 256> firstInCache;
        firstInCore.fill(-1);
        firstInCache.fill(-1);
        for (std::size_t i = 0; i + HeaderSize <= aInfo.size();)
        {
            std::size_t const size = read<DWORD>(aInfo.data() + i);
            if (size < HeaderSize || size > aInfo.size() - i)
                break;
            if (size >= sizeof(record_type))
            {
                auto record = read<record_type>(aInfo.data() + i);
                auto& cpu = record.CpuSet;
                if (cpu.Group == aMap.group && aMap.visible(cpu.LogicalProcessorIndex))
                {
                    int const index = static_cast<int>(aMap.to_virtual(cpu.LogicalProcessorIndex));
                    int& core = firstInCore[cpu.CoreIndex];
                    int& cache = firstInCache[cpu.LastLevelCacheIndex];
                    if (core < 0)
                        core = index;
                    if (cache < 0)
                        cache = index;
                    cpu.Group = 0;
                    cpu.LogicalProcessorIndex = static_cast<BYTE>(index);
                    cpu.CoreIndex = static_cast<BYTE>(core);
                    cpu.LastLevelCacheIndex = static_cast<BYTE>(cache);
                    std::size_t const start = result.size();
                    append(result, aInfo.data() + i, size);
                    write(result.data() + start, record);
                }
            }
            i += size;
        }
        return result;
    }
}
