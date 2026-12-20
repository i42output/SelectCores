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

#include "common/inject.hpp"

#include <detours.h>

namespace selectcores
{
    namespace
    {
        constexpr int OwnBits = sizeof(void*) * 8;

        bool exists(const std::wstring& aPath)
        {
            return GetFileAttributesW(aPath.c_str()) != INVALID_FILE_ATTRIBUTES;
        }

        // DLL names in an import table are in the ANSI code page. Empty if the path can't be expressed.
        std::string to_ansi(const std::wstring& aPath)
        {
            char buffer[MAX_PATH];
            BOOL lossy = FALSE;
            int const length = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, aPath.c_str(), -1, buffer, MAX_PATH, nullptr, &lossy);
            return length > 0 && !lossy ? std::string{ buffer } : std::string{};
        }

        std::string ansi_shim_path(const std::wstring& aDirectory)
        {
            std::wstring const name = L"\\SelectCores" + std::to_wstring(OwnBits) + L".dll";
            std::string result = to_ansi(aDirectory + name);
            if (result.empty())
            {
                wchar_t shortDirectory[MAX_PATH];
                DWORD const length = GetShortPathNameW(aDirectory.c_str(), shortDirectory, MAX_PATH);
                if (length > 0 && length < MAX_PATH)
                    result = to_ansi(shortDirectory + name);
            }
            return result;
        }
    }

    inject_result inject_shim(HANDLE aProcess, DWORD aProcessId, const std::wstring& aDirectory, create_process_function aCreateProcess)
    {
        BOOL wow64 = FALSE;
        if (!IsWow64Process(aProcess, &wow64))
            return inject_result::Failed;
        int const targetBits = wow64 ? 32 : 64;

        // Check first: if the other bitness's DLL is missing, rundll32 (see below) would show an error box.
        if (!exists(aDirectory + L"\\SelectCores" + std::to_wstring(targetBits) + L".dll"))
            return inject_result::ShimMissing;

        std::string const shim = ansi_shim_path(aDirectory);
        if (shim.empty())
            return inject_result::Failed;
        const char* const name = shim.c_str();

        // Detours does the cross-bitness case by running rundll32 of the other bitness, having swapped
        // "64.dll" for "32.dll" (or vice versa) in the name it was given.
        bool const ok = targetBits == OwnBits ?
            DetourUpdateProcessWithDll(aProcess, const_cast<LPCSTR*>(&name), 1) != FALSE :
            DetourProcessViaHelperW(aProcessId, name, aCreateProcess) != FALSE;
        return ok ? inject_result::Ok : inject_result::Failed;
    }
}
