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

// Start this through SelectCores (drop it, or a shortcut to it, on the window) to check both halves of
// the job: what the program is told, and where its threads really run.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <windows.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif

namespace
{
    // The processor's own hardware ID, straight from the processor: this can't be hooked.
    std::uint32_t hardware_id()
    {
#ifdef _MSC_VER
        int r[4];
        __cpuid(r, 0);
        if (r[0] >= 0xB)
        {
            __cpuidex(r, 0xB, 0);
            if (r[1] != 0)
                return static_cast<std::uint32_t>(r[3]);
        }
        __cpuid(r, 1);
        return static_cast<std::uint32_t>(r[1]) >> 24;
#else
        unsigned a, b, c, d;
        if (__get_cpuid_count(0xB, 0, &a, &b, &c, &d) && b != 0)
            return d;
        __cpuid(1, a, b, c, d);
        return b >> 24;
#endif
    }

    std::size_t cores_reported()
    {
        DWORD size = 0;
        GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
        std::vector<std::uint64_t> buffer(size / 8 + 1);
        auto const data = reinterpret_cast<const char*>(buffer.data());
        if (!GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()), &size))
            return 0;
        std::size_t count = 0;
        for (DWORD i = 0; i < size; ++count)
        {
            DWORD recordSize;
            std::memcpy(&recordSize, data + i + 4, sizeof(recordSize));
            i += recordSize;
        }
        return count;
    }
}

int main(int argc, char** argv)
{
    bool interactive = true;
    bool child = false;
    for (int i = 1; i < argc; ++i)
    {
        interactive = interactive && std::strcmp(argv[i], "--no-wait") != 0;
        child = child || std::strcmp(argv[i], "--child") == 0;
    }

    SYSTEM_INFO info;
    GetSystemInfo(&info);
    DWORD_PTR processMask = 0;
    DWORD_PTR systemMask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &processMask, &systemMask);
    const char* const variable = std::getenv("NUMBER_OF_PROCESSORS");

    std::printf("%s, %d-bit\n\nWhat this program is told:\n", child ? "Child process" : "CoreProbe", static_cast<int>(sizeof(void*) * 8));
    std::printf("  GetSystemInfo                      %lu\n", info.dwNumberOfProcessors);
    std::printf("  GetActiveProcessorCount            %lu\n", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    std::printf("  GetLogicalProcessorInformationEx   %u\n", static_cast<unsigned>(cores_reported()));
    std::printf("  std::thread::hardware_concurrency  %u\n", std::thread::hardware_concurrency());
    std::printf("  NUMBER_OF_PROCESSORS               %s\n", variable != nullptr ? variable : "(not set)");
    std::printf("  GetProcessAffinityMask             process %llx, system %llx\n",
        static_cast<unsigned long long>(processMask), static_cast<unsigned long long>(systemMask));

    // Now try to get onto as many processors as possible: more threads than there can be processors,
    // all busy, each trying to pin itself to every processor there might be.
    SetProcessAffinityMask(GetCurrentProcess(), ~static_cast<DWORD_PTR>(0));
    std::mutex mutex;
    std::set<std::uint32_t> used;
    std::set<DWORD> numbers;
    std::atomic<int> pinned{ 0 };
    std::vector<std::thread> threads;
    for (int t = 0; t < 64; ++t)
        threads.emplace_back([&]
        {
            std::set<std::uint32_t> mine;
            std::set<DWORD> myNumbers;
            int myPinned = 0;
            for (unsigned bit = 0; bit < sizeof(DWORD_PTR) * 8; ++bit)
            {
                if (SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(1) << bit) != 0)
                    ++myPinned;
                for (int i = 0; i < 50; ++i)
                {
                    mine.insert(hardware_id());
                    myNumbers.insert(GetCurrentProcessorNumber());
                    if (i % 25 == 0)
                        SwitchToThread();
                }
            }
            std::lock_guard<std::mutex> const lock{ mutex };
            used.insert(mine.begin(), mine.end());
            numbers.insert(myNumbers.begin(), myNumbers.end());
            pinned = std::max(pinned.load(), myPinned);
        });
    for (auto& t : threads)
        t.join();

    std::printf("\nWhere 64 busy threads really ran:\n  %u hardware processor(s), ID", static_cast<unsigned>(used.size()));
    for (auto const id : used)
        std::printf(" %u", id);
    std::printf("\n  Could pin themselves to %d\n  GetCurrentProcessorNumber went up to %lu\n", pinned.load(), *numbers.rbegin());

    bool const ok = used.size() <= info.dwNumberOfProcessors && *numbers.rbegin() < info.dwNumberOfProcessors;
    std::printf("\n%s: processors used %u, processors reported %lu\n",
        ok ? "OK" : "FAILED", static_cast<unsigned>(used.size()), info.dwNumberOfProcessors);
    std::fflush(stdout);

    int result = ok ? 0 : 1;
    if (!child)
    {
        std::printf("\n----------------------------------------\n");
        std::fflush(stdout);
        char path[MAX_PATH];
        GetModuleFileNameA(nullptr, path, MAX_PATH);
        char commandLine[] = "CoreProbe --child --no-wait";
        STARTUPINFOA startupInfo = {};
        startupInfo.cb = sizeof(startupInfo);
        PROCESS_INFORMATION processInfo = {};
        if (CreateProcessA(path, commandLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startupInfo, &processInfo))
        {
            WaitForSingleObject(processInfo.hProcess, INFINITE);
            DWORD exitCode = 1;
            GetExitCodeProcess(processInfo.hProcess, &exitCode);
            result |= static_cast<int>(exitCode);
            CloseHandle(processInfo.hThread);
            CloseHandle(processInfo.hProcess);
        }
    }
    if (interactive && !child)
    {
        std::printf("\nPress Enter to close.");
        std::fflush(stdout);
        std::getchar();
    }
    return result;
}
