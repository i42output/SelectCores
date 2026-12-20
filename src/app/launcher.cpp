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

#include "app/launcher.hpp"

#include <algorithm>
#include <bit>
#include <memory>

#include <windows.h>
#include <shellapi.h>

#include "app/shortcut.hpp"
#include "common/inject.hpp"

namespace selectcores
{
    namespace
    {
        struct handle_closer
        {
            using pointer = HANDLE;
            void operator()(HANDLE aHandle) const { CloseHandle(aHandle); }
        };
        using unique_handle = std::unique_ptr<HANDLE, handle_closer>;

        std::wstring system_message(DWORD aError)
        {
            wchar_t* text = nullptr;
            DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, aError, 0, reinterpret_cast<LPWSTR>(&text), 0, nullptr);
            while (length > 0 && (text[length - 1] == L'\n' || text[length - 1] == L'\r'))
                --length;
            std::wstring const result = length > 0 ? std::wstring(text, length) : L"Error " + std::to_wstring(aError) + L".";
            LocalFree(text);
            return result;
        }

        std::wstring executable_path()
        {
            std::wstring result(32768, L'\0');
            result.resize(GetModuleFileNameW(nullptr, result.data(), static_cast<DWORD>(result.size())));
            return result;
        }

        bool elevated()
        {
            HANDLE token = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
                return false;
            unique_handle const owner{ token };
            TOKEN_ELEVATION elevation = {};
            DWORD size = 0;
            return GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
        }

        // An elevated window can't have things dropped on it from Explorer, so rather than asking the
        // user to run this as administrator, start an elevated copy that does this one launch and exits.
        launch_result launch_elevated(const std::wstring& aFile, const std::wstring& aName, const topology& aTopology, const selection& aSelection)
        {
            std::wstring const path = executable_path();
            std::wstring cores;
            if (aSelection.individual)
            {
                for (std::size_t i = 0; i < aTopology.cores.size(); ++i)
                    if (aSelection.includes(i))
                        cores += (cores.empty() ? L"--cpus " : L",") + std::to_wstring(std::countr_zero(aTopology.cores[i].processors));
            }
            else
                cores = L"--cores " + std::to_wstring(aSelection.range);
            std::wstring const parameters = cores +
                (aSelection.allThreads ? L" --all-threads \"" : L" --one-thread \"") + aFile + L"\"";
            SHELLEXECUTEINFOW info = {};
            info.cbSize = sizeof(info);
            info.lpVerb = L"runas";
            info.lpFile = path.c_str();
            info.lpParameters = parameters.c_str();
            info.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&info))
                throw launch_error{ GetLastError() == ERROR_CANCELLED ?
                    aName + L" needs administrator rights, so it wasn\u2019t started." :
                    L"Couldn\u2019t start " + aName + L": " + system_message(GetLastError()) };
            return { L"Starting " + aName + L" as administrator on " + count_of(aSelection.count(), L"core") + L"." };
        }

        unique_handle create_job(const topology& aTopology, std::uint64_t aProcessors)
        {
            unique_handle job{ CreateJobObjectW(nullptr, nullptr) };
            bool ok = job != nullptr;
            if (ok && GetActiveProcessorGroupCount() > 1)
            {
                USHORT group = aTopology.group;
                ok = SetInformationJobObject(job.get(), JobObjectGroupInformation, &group, sizeof(group));
            }
            if (ok)
            {
                // Neither breakaway flag is set, so child processes can't leave the job.
                JOBOBJECT_BASIC_LIMIT_INFORMATION limits = {};
                limits.LimitFlags = JOB_OBJECT_LIMIT_AFFINITY;
                limits.Affinity = aProcessors;
                ok = SetInformationJobObject(job.get(), JobObjectBasicLimitInformation, &limits, sizeof(limits));
            }
            if (!ok)
                throw launch_error{ L"Windows refused to set the core limit: " + system_message(GetLastError()) };
            return job;
        }

        bool confined(HANDLE aProcess, const topology& aTopology, std::uint64_t aProcessors)
        {
            USHORT groupCount = 1;
            USHORT group = 0;
            DWORD_PTR processMask = 0;
            DWORD_PTR systemMask = 0;
            return GetProcessGroupAffinity(aProcess, &groupCount, &group) && group == aTopology.group &&
                GetProcessAffinityMask(aProcess, &processMask, &systemMask) && processMask == aProcessors;
        }

        // Restores the variable afterwards; the child inherits whatever is set when it is created.
        class scoped_environment_variable
        {
        public:
            scoped_environment_variable(const wchar_t* aName, const std::wstring& aValue) :
                iName{ aName }
            {
                wchar_t buffer[64];
                DWORD const length = GetEnvironmentVariableW(aName, buffer, 64);
                iHadValue = length > 0 && length < 64;
                if (iHadValue)
                    iOldValue = buffer;
                SetEnvironmentVariableW(aName, aValue.c_str());
            }
            ~scoped_environment_variable()
            {
                SetEnvironmentVariableW(iName, iHadValue ? iOldValue.c_str() : nullptr);
            }
            scoped_environment_variable(const scoped_environment_variable&) = delete;
            scoped_environment_variable& operator=(const scoped_environment_variable&) = delete;

        private:
            const wchar_t* iName;
            std::wstring iOldValue;
            bool iHadValue;
        };
    }

    std::wstring count_of(std::uint32_t aCount, const wchar_t* aSingular)
    {
        return std::to_wstring(aCount) + L" " + aSingular + (aCount == 1 ? L"" : L"s");
    }

    launch_result launch(const std::wstring& aFile, const topology& aTopology, const selection& aSelection)
    {
        program const target = resolve(aFile);
        if (target.runAsAdministrator && !elevated())
            return launch_elevated(aFile, target.name, aTopology, aSelection);

        std::uint64_t processors = aTopology.processors(aSelection.cores(), aSelection.allThreads);
        // 32-bit programs have 32-bit affinity masks, so they can't be told about processors beyond 31.
        DWORD binaryType = 0;
        if (GetBinaryTypeW(target.path.c_str(), &binaryType) && binaryType == SCS_32BIT_BINARY)
            processors &= 0xFFFFFFFFull;
        if (processors == 0)
            throw launch_error{ L"None of the selected cores can be used by a 32-bit program." };

        unique_handle const job = create_job(aTopology, processors);

        std::wstring commandLine = L"\"" + target.path + L"\"";
        if (!target.arguments.empty())
            commandLine += L" " + target.arguments;
        STARTUPINFOW startupInfo = {};
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESHOWWINDOW;
        startupInfo.wShowWindow = static_cast<WORD>(target.showCommand);
        PROCESS_INFORMATION processInfo = {};
        {
            // Plenty of programs and scripts ask this rather than Windows.
            scoped_environment_variable const count{ L"NUMBER_OF_PROCESSORS", std::to_wstring(std::popcount(processors)) };
            if (!CreateProcessW(target.path.c_str(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
                    nullptr, target.workingDirectory.c_str(), &startupInfo, &processInfo))
            {
                DWORD const error = GetLastError();
                if (error == ERROR_ELEVATION_REQUIRED)
                    return launch_elevated(aFile, target.name, aTopology, aSelection);
                throw launch_error{ L"Couldn\u2019t start " + target.name + L": " + system_message(error) };
            }
        }
        unique_handle const process{ processInfo.hProcess };
        unique_handle const thread{ processInfo.hThread };

        // The program hasn't run any code yet. If it can't be confined, it never will.
        if (!AssignProcessToJobObject(job.get(), process.get()) || !confined(process.get(), aTopology, processors))
        {
            TerminateProcess(process.get(), 1);
            throw launch_error{ L"Couldn\u2019t limit " + target.name + L" to the selected cores, so it wasn\u2019t started." };
        }

        std::wstring const self = executable_path();
        inject_result const injected = inject_shim(process.get(), processInfo.dwProcessId, self.substr(0, self.find_last_of(L'\\')), &CreateProcessW);

        AllowSetForegroundWindow(processInfo.dwProcessId);
        ResumeThread(thread.get());
        // Closing our handle to the job doesn't lift the limit: it lasts as long as the processes in it.

        // Fewer than were selected, if it's a 32-bit program and some are out of its reach.
        std::wstring const cores = count_of(static_cast<std::uint32_t>(std::count_if(aTopology.cores.begin(), aTopology.cores.end(),
            [processors](const core& c) { return (c.processors & processors) != 0; })), L"core");
        switch (injected)
        {
        case inject_result::Ok:
            return { L"Started " + target.name + L" on " + cores + L"." };
        case inject_result::ShimMissing:
            return { target.name + L" is limited to " + cores + L", but can still see the others, because "
                L"SelectCores32.dll or SelectCores64.dll is missing.", true };
        default:
            return { target.name + L" is limited to " + cores + L", but can still see the others.", true };
        }
    }
}
