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

#include <algorithm>
#include <cwchar>
#include <string>

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include "app/launcher.hpp"
#include "app/window.hpp"

namespace
{
    // The cores that have any of the CPUs in a list like "0,2,4".
    std::uint64_t cores_with(const wchar_t* aCpus, const selectcores::topology& aTopology)
    {
        std::uint64_t processors = 0;
        while (*aCpus != L'\0')
        {
            wchar_t* end = nullptr;
            unsigned long const cpu = std::wcstoul(aCpus, &end, 10);
            if (end != aCpus && cpu < 64)
                processors |= 1ull << cpu;
            aCpus = end != aCpus ? end : aCpus + 1; // skip the comma
        }
        std::uint64_t result = 0;
        for (std::size_t i = 0; i < aTopology.cores.size(); ++i)
            if (aTopology.cores[i].processors & processors)
                result |= 1ull << i;
        return result;
    }

    // With a file, starts it straight away and exits. Nothing to say unless something went wrong.
    int launch_and_exit(const std::wstring& aFile, const selectcores::topology& aTopology, const selectcores::selection& aSelection)
    {
        try
        {
            auto const result = selectcores::launch(aFile, aTopology, aSelection);
            if (result.warning)
                MessageBoxW(nullptr, result.message.c_str(), L"SelectCores", MB_OK | MB_ICONWARNING);
            return 0;
        }
        catch (const selectcores::launch_error& error)
        {
            MessageBoxW(nullptr, error.message.c_str(), L"SelectCores", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return 1;

    auto const topology = selectcores::query_topology();
    if (topology.cores.empty())
    {
        MessageBoxW(nullptr, L"Windows didn\u2019t report any processor cores.", L"SelectCores", MB_OK | MB_ICONERROR);
        return 1;
    }

    auto selection = selectcores::load_selection(topology);
    std::wstring file;
    int count = 0;
    wchar_t** const arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; i < count; ++i)
    {
        std::wstring const argument = arguments[i];
        if (argument == L"--cores" && i + 1 < count)
        {
            selection.individual = false;
            selection.range = std::clamp<std::uint32_t>(std::wcstoul(arguments[++i], nullptr, 10), 1u,
                static_cast<std::uint32_t>(topology.cores.size()));
        }
        else if (argument == L"--cpus" && i + 1 < count)
        {
            selection.individual = true;
            selection.picked = cores_with(arguments[++i], topology);
        }
        else if (argument == L"--all-threads")
            selection.allThreads = true;
        else if (argument == L"--one-thread")
            selection.allThreads = false;
        else
        {
            file.resize(32768);
            file.resize(GetFullPathNameW(argument.c_str(), static_cast<DWORD>(file.size()), file.data(), nullptr));
        }
    }
    LocalFree(arguments);

    if (selection.cores() == 0)
    {
        MessageBoxW(nullptr, L"There are no such CPUs. --cpus takes Task Manager\u2019s numbers, like this: --cpus 0,2,4",
            L"SelectCores", MB_OK | MB_ICONERROR);
        return 1;
    }

    int const result = file.empty() ? selectcores::run_window(topology) : launch_and_exit(file, topology, selection);
    CoUninitialize();
    return result;
}
