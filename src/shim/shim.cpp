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

// Loaded into the launched program before any of its own code runs. Replaces the Win32 functions that
// describe processors, so that the program sees a machine with only the selected cores, numbered from 0.
//
// This is what makes the other cores invisible; it is not what stops them being used. That is done by
// the job object that the launcher puts the program in, which the kernel enforces on every thread.
//
// PEB.NumberOfProcessors is deliberately left alone: ntdll sizes its own heap and thread pool tables
// from it, and indexes those with real processor numbers.

#include <cstring>
#include <string>
#include <type_traits>

#include <windows.h>
#include <detours.h>

#include "common/cpu_map.hpp"
#include "common/inject.hpp"
#include "common/processor_info.hpp"

namespace
{
    using selectcores::byte_buffer;

    selectcores::cpu_map sMap;
    std::wstring sDirectory;

    // How many hooks this thread is inside. Not thread_local: that needs storage which some threads don't
    // have yet, or any more (loader threads, and any thread that is starting or exiting). A TlsAlloc slot is
    // part of the thread itself.
    DWORD sDepthSlot = TLS_OUT_OF_INDEXES;

    // Some of these functions are implemented in terms of others. Only the outermost call translates.
    class scoped_hook
    {
    public:
        scoped_hook()
        {
            DWORD const error = GetLastError(); // which TlsGetValue resets
            iOuterDepth = reinterpret_cast<ULONG_PTR>(TlsGetValue(sDepthSlot));
            set_depth(iOuterDepth + 1);
            SetLastError(error);
        }
        ~scoped_hook()
        {
            DWORD const error = GetLastError();
            set_depth(iOuterDepth);
            SetLastError(error);
        }
        scoped_hook(const scoped_hook&) = delete;
        scoped_hook& operator=(const scoped_hook&) = delete;
        bool nested() const { return iOuterDepth > 0; }

    private:
        static void set_depth(ULONG_PTR aDepth) { TlsSetValue(sDepthSlot, reinterpret_cast<void*>(aDepth)); }

        ULONG_PTR iOuterDepth;
    };

    KAFFINITY to_virtual(KAFFINITY aRealMask)
    {
        return static_cast<KAFFINITY>(sMap.to_virtual_mask(aRealMask));
    }

    KAFFINITY to_real(KAFFINITY aVirtualMask)
    {
        return static_cast<KAFFINITY>(sMap.to_real_mask(aVirtualMask));
    }

    KAFFINITY all_visible()
    {
        return static_cast<KAFFINITY>(sMap.virtual_mask());
    }

    bool valid_affinity(KAFFINITY aVirtualMask)
    {
        return aVirtualMask != 0 && (aVirtualMask & ~all_visible()) == 0;
    }

    bool valid_affinity(const GROUP_AFFINITY& aAffinity)
    {
        return aAffinity.Group == 0 && valid_affinity(aAffinity.Mask);
    }

    GROUP_AFFINITY to_virtual(const GROUP_AFFINITY& aReal)
    {
        GROUP_AFFINITY result = {};
        if (aReal.Group == sMap.group)
            result.Mask = to_virtual(aReal.Mask);
        return result;
    }

    GROUP_AFFINITY to_real(const GROUP_AFFINITY& aVirtual)
    {
        GROUP_AFFINITY result = {};
        result.Group = sMap.group;
        result.Mask = to_real(aVirtual.Mask);
        return result;
    }

    PROCESSOR_NUMBER to_virtual(const PROCESSOR_NUMBER& aReal)
    {
        PROCESSOR_NUMBER result = {};
        if (aReal.Group == sMap.group)
            result.Number = static_cast<BYTE>(sMap.to_virtual(aReal.Number));
        return result;
    }

    bool valid_processor(const PROCESSOR_NUMBER& aVirtual)
    {
        return aVirtual.Group == 0 && aVirtual.Number < sMap.count;
    }

    PROCESSOR_NUMBER to_real(const PROCESSOR_NUMBER& aVirtual)
    {
        PROCESSOR_NUMBER result = {};
        result.Group = sMap.group;
        result.Number = sMap.toReal[aVirtual.Number];
        return result;
    }

    template <typename Result>
    Result fail(DWORD aError, Result aResult)
    {
        SetLastError(aError);
        return aResult;
    }

    // Calls one of the "tell me how big a buffer I need" functions until it fits.
    template <typename Query>
    bool query(Query aQuery, byte_buffer& aResult)
    {
        DWORD size = 0;
        while (!aQuery(static_cast<void*>(aResult.data()), size))
        {
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size <= aResult.size())
                return false;
            aResult.resize(size);
        }
        aResult.resize(size);
        return true;
    }

    // And the other side of the same protocol. aSize is in/out.
    BOOL reply(const byte_buffer& aFrom, void* aTo, DWORD& aSize)
    {
        DWORD const available = aSize;
        aSize = static_cast<DWORD>(aFrom.size());
        if (aTo == nullptr || available < aSize)
            return fail(ERROR_INSUFFICIENT_BUFFER, FALSE);
        std::memcpy(aTo, aFrom.data(), aFrom.size());
        return TRUE;
    }

    // -------------------------------------------------------------------------------------------------
    // How many processors are there?

    decltype(&GetSystemInfo) realGetSystemInfo;
    decltype(&GetNativeSystemInfo) realGetNativeSystemInfo;
    decltype(&GetActiveProcessorCount) realGetActiveProcessorCount;
    decltype(&GetMaximumProcessorCount) realGetMaximumProcessorCount;
    decltype(&GetActiveProcessorGroupCount) realGetActiveProcessorGroupCount;
    decltype(&GetMaximumProcessorGroupCount) realGetMaximumProcessorGroupCount;

    void WINAPI hookGetSystemInfo(LPSYSTEM_INFO aInfo)
    {
        scoped_hook hook;
        realGetSystemInfo(aInfo);
        if (hook.nested())
            return;
        aInfo->dwNumberOfProcessors = sMap.count;
        aInfo->dwActiveProcessorMask = all_visible();
    }

    void WINAPI hookGetNativeSystemInfo(LPSYSTEM_INFO aInfo)
    {
        scoped_hook hook;
        realGetNativeSystemInfo(aInfo);
        if (hook.nested())
            return;
        aInfo->dwNumberOfProcessors = sMap.count;
        aInfo->dwActiveProcessorMask = all_visible();
    }

    DWORD WINAPI hookGetActiveProcessorCount(WORD aGroup)
    {
        scoped_hook hook;
        if (hook.nested())
            return realGetActiveProcessorCount(aGroup);
        return aGroup == 0 || aGroup == ALL_PROCESSOR_GROUPS ? sMap.count : fail<DWORD>(ERROR_INVALID_PARAMETER, 0);
    }

    DWORD WINAPI hookGetMaximumProcessorCount(WORD aGroup)
    {
        scoped_hook hook;
        if (hook.nested())
            return realGetMaximumProcessorCount(aGroup);
        return aGroup == 0 || aGroup == ALL_PROCESSOR_GROUPS ? sMap.count : fail<DWORD>(ERROR_INVALID_PARAMETER, 0);
    }

    WORD WINAPI hookGetActiveProcessorGroupCount()
    {
        scoped_hook hook;
        return hook.nested() ? realGetActiveProcessorGroupCount() : WORD{ 1 };
    }

    WORD WINAPI hookGetMaximumProcessorGroupCount()
    {
        scoped_hook hook;
        return hook.nested() ? realGetMaximumProcessorGroupCount() : WORD{ 1 };
    }

    // -------------------------------------------------------------------------------------------------
    // What are they like?

    // Not declared by every SDK.
    using get_system_cpu_set_information = BOOL(WINAPI*)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);

    decltype(&GetLogicalProcessorInformation) realGetLogicalProcessorInformation;
    decltype(&GetLogicalProcessorInformationEx) realGetLogicalProcessorInformationEx;
    get_system_cpu_set_information realGetSystemCpuSetInformation;
    decltype(&GetNumaNodeProcessorMask) realGetNumaNodeProcessorMask;
    decltype(&GetNumaNodeProcessorMaskEx) realGetNumaNodeProcessorMaskEx;
    decltype(&GetNumaProcessorNode) realGetNumaProcessorNode;
    decltype(&GetNumaProcessorNodeEx) realGetNumaProcessorNodeEx;

    BOOL WINAPI hookGetLogicalProcessorInformation(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION aBuffer, PDWORD aLength)
    {
        scoped_hook hook;
        if (hook.nested() || aLength == nullptr)
            return realGetLogicalProcessorInformation(aBuffer, aLength);
        byte_buffer info;
        if (!query([](void* aTo, DWORD& aSize) {
                return realGetLogicalProcessorInformation(static_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION>(aTo), &aSize); }, info))
            return FALSE;
        return reply(selectcores::filter_processor_info(sMap, info), aBuffer, *aLength);
    }

    BOOL WINAPI hookGetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP aRelationship, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX aBuffer, PDWORD aLength)
    {
        scoped_hook hook;
        if (hook.nested() || aLength == nullptr)
            return realGetLogicalProcessorInformationEx(aRelationship, aBuffer, aLength);
        byte_buffer info;
        if (!query([&](void* aTo, DWORD& aSize) {
                return realGetLogicalProcessorInformationEx(aRelationship, static_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(aTo), &aSize); }, info))
            return FALSE;
        return reply(selectcores::filter_processor_info_ex(sMap, info), aBuffer, *aLength);
    }

    BOOL WINAPI hookGetSystemCpuSetInformation(PSYSTEM_CPU_SET_INFORMATION aBuffer, ULONG aLength, PULONG aReturnedLength, HANDLE aProcess, ULONG aFlags)
    {
        scoped_hook hook;
        if (hook.nested() || aReturnedLength == nullptr)
            return realGetSystemCpuSetInformation(aBuffer, aLength, aReturnedLength, aProcess, aFlags);
        byte_buffer info;
        if (!query([&](void* aTo, DWORD& aSize) {
                return realGetSystemCpuSetInformation(static_cast<PSYSTEM_CPU_SET_INFORMATION>(aTo), aSize, &aSize, aProcess, aFlags); }, info))
            return FALSE;
        DWORD length = aLength;
        BOOL const result = reply(selectcores::filter_cpu_sets(sMap, info), aBuffer, length);
        *aReturnedLength = length;
        return result;
    }

    BOOL WINAPI hookGetNumaNodeProcessorMask(UCHAR aNode, PULONGLONG aMask)
    {
        scoped_hook hook;
        BOOL const result = realGetNumaNodeProcessorMask(aNode, aMask);
        if (result && !hook.nested())
            *aMask = sMap.to_virtual_mask(*aMask);
        return result;
    }

    BOOL WINAPI hookGetNumaNodeProcessorMaskEx(USHORT aNode, PGROUP_AFFINITY aMask)
    {
        scoped_hook hook;
        BOOL const result = realGetNumaNodeProcessorMaskEx(aNode, aMask);
        if (result && !hook.nested())
            *aMask = to_virtual(*aMask);
        return result;
    }

    BOOL WINAPI hookGetNumaProcessorNode(UCHAR aProcessor, PUCHAR aNode)
    {
        scoped_hook hook;
        if (hook.nested())
            return realGetNumaProcessorNode(aProcessor, aNode);
        if (aProcessor >= sMap.count)
        {
            *aNode = 0xFF;
            return fail(ERROR_INVALID_PARAMETER, FALSE);
        }
        return realGetNumaProcessorNode(sMap.toReal[aProcessor], aNode);
    }

    BOOL WINAPI hookGetNumaProcessorNodeEx(PPROCESSOR_NUMBER aProcessor, PUSHORT aNode)
    {
        scoped_hook hook;
        if (hook.nested())
            return realGetNumaProcessorNodeEx(aProcessor, aNode);
        if (!valid_processor(*aProcessor))
        {
            *aNode = 0xFFFF;
            return fail(ERROR_INVALID_PARAMETER, FALSE);
        }
        PROCESSOR_NUMBER real = to_real(*aProcessor);
        return realGetNumaProcessorNodeEx(&real, aNode);
    }

    // -------------------------------------------------------------------------------------------------
    // Which one is this thread on? (Kept as light as possible: these may be called
    // very often, and at any point in a thread's life.)

    decltype(&GetCurrentProcessorNumber) realGetCurrentProcessorNumber;
    decltype(&GetCurrentProcessorNumberEx) realGetCurrentProcessorNumberEx;

    DWORD WINAPI hookGetCurrentProcessorNumber()
    {
        return sMap.to_virtual(realGetCurrentProcessorNumber());
    }

    void WINAPI hookGetCurrentProcessorNumberEx(PPROCESSOR_NUMBER aProcessor)
    {
        realGetCurrentProcessorNumberEx(aProcessor);
        *aProcessor = to_virtual(*aProcessor);
    }

    // -------------------------------------------------------------------------------------------------
    // Run on these ones, please.

    decltype(&GetProcessAffinityMask) realGetProcessAffinityMask;
    decltype(&SetProcessAffinityMask) realSetProcessAffinityMask;
    decltype(&GetProcessGroupAffinity) realGetProcessGroupAffinity;
    decltype(&SetThreadAffinityMask) realSetThreadAffinityMask;
    decltype(&GetThreadGroupAffinity) realGetThreadGroupAffinity;
    decltype(&SetThreadGroupAffinity) realSetThreadGroupAffinity;
    decltype(&SetThreadIdealProcessor) realSetThreadIdealProcessor;
    decltype(&GetThreadIdealProcessorEx) realGetThreadIdealProcessorEx;
    decltype(&SetThreadIdealProcessorEx) realSetThreadIdealProcessorEx;

    BOOL WINAPI hookGetProcessAffinityMask(HANDLE aProcess, PDWORD_PTR aProcessMask, PDWORD_PTR aSystemMask)
    {
        scoped_hook hook;
        BOOL const result = realGetProcessAffinityMask(aProcess, aProcessMask, aSystemMask);
        if (result && !hook.nested())
        {
            *aProcessMask = to_virtual(*aProcessMask);
            *aSystemMask = all_visible();
        }
        return result;
    }

    BOOL WINAPI hookSetProcessAffinityMask(HANDLE aProcess, DWORD_PTR aMask)
    {
        scoped_hook hook;
        if (hook.nested())
            return realSetProcessAffinityMask(aProcess, aMask);
        if (!valid_affinity(aMask))
            return fail(ERROR_INVALID_PARAMETER, FALSE);
        return realSetProcessAffinityMask(aProcess, to_real(aMask));
    }

    BOOL WINAPI hookGetProcessGroupAffinity(HANDLE aProcess, PUSHORT aGroupCount, PUSHORT aGroups)
    {
        scoped_hook hook;
        if (hook.nested())
            return realGetProcessGroupAffinity(aProcess, aGroupCount, aGroups);
        USHORT const available = *aGroupCount;
        *aGroupCount = 1;
        if (aGroups == nullptr || available < 1)
            return fail(ERROR_INSUFFICIENT_BUFFER, FALSE);
        aGroups[0] = 0;
        return TRUE;
    }

    DWORD_PTR WINAPI hookSetThreadAffinityMask(HANDLE aThread, DWORD_PTR aMask)
    {
        scoped_hook hook;
        if (hook.nested())
            return realSetThreadAffinityMask(aThread, aMask);
        if (!valid_affinity(aMask))
            return fail<DWORD_PTR>(ERROR_INVALID_PARAMETER, 0);
        return to_virtual(realSetThreadAffinityMask(aThread, to_real(aMask)));
    }

    BOOL WINAPI hookGetThreadGroupAffinity(HANDLE aThread, PGROUP_AFFINITY aAffinity)
    {
        scoped_hook hook;
        BOOL const result = realGetThreadGroupAffinity(aThread, aAffinity);
        if (result && !hook.nested())
            *aAffinity = to_virtual(*aAffinity);
        return result;
    }

    BOOL WINAPI hookSetThreadGroupAffinity(HANDLE aThread, const GROUP_AFFINITY* aAffinity, PGROUP_AFFINITY aPrevious)
    {
        scoped_hook hook;
        if (hook.nested())
            return realSetThreadGroupAffinity(aThread, aAffinity, aPrevious);
        if (!valid_affinity(*aAffinity))
            return fail(ERROR_INVALID_PARAMETER, FALSE);
        GROUP_AFFINITY const real = to_real(*aAffinity);
        BOOL const result = realSetThreadGroupAffinity(aThread, &real, aPrevious);
        if (result && aPrevious != nullptr)
            *aPrevious = to_virtual(*aPrevious);
        return result;
    }

    DWORD WINAPI hookSetThreadIdealProcessor(HANDLE aThread, DWORD aProcessor)
    {
        scoped_hook hook;
        if (hook.nested())
            return realSetThreadIdealProcessor(aThread, aProcessor);
        // MAXIMUM_PROCESSORS asks for the current ideal processor without changing it.
        if (aProcessor != MAXIMUM_PROCESSORS && aProcessor >= sMap.count)
            return fail(ERROR_INVALID_PARAMETER, static_cast<DWORD>(-1));
        DWORD const previous = realSetThreadIdealProcessor(aThread,
            aProcessor == MAXIMUM_PROCESSORS ? aProcessor : sMap.toReal[aProcessor]);
        return previous == static_cast<DWORD>(-1) ? previous : sMap.to_virtual(previous);
    }

    BOOL WINAPI hookGetThreadIdealProcessorEx(HANDLE aThread, PPROCESSOR_NUMBER aProcessor)
    {
        scoped_hook hook;
        BOOL const result = realGetThreadIdealProcessorEx(aThread, aProcessor);
        if (result && !hook.nested())
            *aProcessor = to_virtual(*aProcessor);
        return result;
    }

    BOOL WINAPI hookSetThreadIdealProcessorEx(HANDLE aThread, PPROCESSOR_NUMBER aProcessor, PPROCESSOR_NUMBER aPrevious)
    {
        scoped_hook hook;
        if (hook.nested())
            return realSetThreadIdealProcessorEx(aThread, aProcessor, aPrevious);
        if (!valid_processor(*aProcessor))
            return fail(ERROR_INVALID_PARAMETER, FALSE);
        PROCESSOR_NUMBER real = to_real(*aProcessor);
        BOOL const result = realSetThreadIdealProcessorEx(aThread, &real, aPrevious);
        if (result && aPrevious != nullptr)
            *aPrevious = to_virtual(*aPrevious);
        return result;
    }

    // -------------------------------------------------------------------------------------------------
    // Child processes. They are in the same job, so they are limited to the same cores whatever happens
    // here; this is so that they see the same cores too.

    decltype(&CreateProcessA) realCreateProcessA;
    decltype(&CreateProcessW) realCreateProcessW;

    template <typename Create>
    BOOL create_process(DWORD aFlags, LPPROCESS_INFORMATION aProcessInfo, Create aCreate)
    {
        // Our job doesn't allow children to leave it, and asking to would make the call fail.
        aFlags &= ~static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB);
        // Programs that use extended startup information are usually setting up a sandbox (browsers, for
        // instance), in which the child may not be allowed to load the shim, and would fail to start.
        if (aFlags & EXTENDED_STARTUPINFO_PRESENT)
            return aCreate(aFlags);
        if (!aCreate(aFlags | CREATE_SUSPENDED))
            return FALSE;
        selectcores::inject_shim(aProcessInfo->hProcess, aProcessInfo->dwProcessId, sDirectory, realCreateProcessW);
        if (!(aFlags & CREATE_SUSPENDED))
            ResumeThread(aProcessInfo->hThread);
        return TRUE;
    }

    BOOL WINAPI hookCreateProcessA(LPCSTR aApplication, LPSTR aCommandLine, LPSECURITY_ATTRIBUTES aProcessAttributes, LPSECURITY_ATTRIBUTES aThreadAttributes,
        BOOL aInheritHandles, DWORD aFlags, LPVOID aEnvironment, LPCSTR aDirectory, LPSTARTUPINFOA aStartupInfo, LPPROCESS_INFORMATION aProcessInfo)
    {
        scoped_hook hook;
        auto const create = [&](DWORD aActualFlags) {
            return realCreateProcessA(aApplication, aCommandLine, aProcessAttributes, aThreadAttributes,
                aInheritHandles, aActualFlags, aEnvironment, aDirectory, aStartupInfo, aProcessInfo); };
        return hook.nested() ? create(aFlags) : create_process(aFlags, aProcessInfo, create);
    }

    BOOL WINAPI hookCreateProcessW(LPCWSTR aApplication, LPWSTR aCommandLine, LPSECURITY_ATTRIBUTES aProcessAttributes, LPSECURITY_ATTRIBUTES aThreadAttributes,
        BOOL aInheritHandles, DWORD aFlags, LPVOID aEnvironment, LPCWSTR aDirectory, LPSTARTUPINFOW aStartupInfo, LPPROCESS_INFORMATION aProcessInfo)
    {
        scoped_hook hook;
        auto const create = [&](DWORD aActualFlags) {
            return realCreateProcessW(aApplication, aCommandLine, aProcessAttributes, aThreadAttributes,
                aInheritHandles, aActualFlags, aEnvironment, aDirectory, aStartupInfo, aProcessInfo); };
        return hook.nested() ? create(aFlags) : create_process(aFlags, aProcessInfo, create);
    }

    // -------------------------------------------------------------------------------------------------

    template <typename Function>
    void attach(const char* aName, Function& aReal, std::type_identity_t<Function> aHook)
    {
        FARPROC target = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), aName);
        if (target == nullptr)
            target = GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), aName);
        if (target == nullptr)
            return;
        aReal = reinterpret_cast<Function>(reinterpret_cast<void*>(target));
        // One transaction each, because one failure would roll back everything in the same transaction.
        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        DetourAttach(reinterpret_cast<void**>(&aReal), reinterpret_cast<void*>(aHook));
        if (DetourTransactionCommit() != NO_ERROR)
            OutputDebugStringA((std::string{ "SelectCores: could not hook " } + aName + "\n").c_str());
    }

    // The cores this process is limited to: what the job says, or failing that, its affinity.
    selectcores::cpu_map find_visible_cores()
    {
        USHORT groupCount = 1;
        USHORT group = 0;
        if (!GetProcessGroupAffinity(GetCurrentProcess(), &groupCount, &group))
            return {};
        JOBOBJECT_BASIC_LIMIT_INFORMATION limits = {};
        if (QueryInformationJobObject(nullptr, JobObjectBasicLimitInformation, &limits, sizeof(limits), nullptr) &&
            (limits.LimitFlags & JOB_OBJECT_LIMIT_AFFINITY) && limits.Affinity != 0)
            return { group, limits.Affinity };
        DWORD_PTR processMask = 0;
        DWORD_PTR systemMask = 0;
        if (!GetProcessAffinityMask(GetCurrentProcess(), &processMask, &systemMask))
            return {};
        return { group, processMask };
    }

    void install(HMODULE aModule)
    {
        sMap = find_visible_cores();
        sDepthSlot = TlsAlloc();
        if (sMap.count == 0 || sDepthSlot == TLS_OUT_OF_INDEXES)
            return;

        wchar_t path[MAX_PATH];
        DWORD const length = GetModuleFileNameW(aModule, path, MAX_PATH);
        if (length > 0 && length < MAX_PATH)
        {
            sDirectory = path;
            sDirectory.resize(sDirectory.find_last_of(L'\\'));
        }

#define SELECTCORES_HOOK(name) attach(#name, real##name, &hook##name)
        SELECTCORES_HOOK(GetSystemInfo);
        SELECTCORES_HOOK(GetNativeSystemInfo);
        SELECTCORES_HOOK(GetActiveProcessorCount);
        SELECTCORES_HOOK(GetMaximumProcessorCount);
        SELECTCORES_HOOK(GetActiveProcessorGroupCount);
        SELECTCORES_HOOK(GetMaximumProcessorGroupCount);
        SELECTCORES_HOOK(GetLogicalProcessorInformation);
        SELECTCORES_HOOK(GetLogicalProcessorInformationEx);
        SELECTCORES_HOOK(GetSystemCpuSetInformation);
        SELECTCORES_HOOK(GetNumaNodeProcessorMask);
        SELECTCORES_HOOK(GetNumaNodeProcessorMaskEx);
        SELECTCORES_HOOK(GetNumaProcessorNode);
        SELECTCORES_HOOK(GetNumaProcessorNodeEx);
        SELECTCORES_HOOK(GetCurrentProcessorNumber);
        SELECTCORES_HOOK(GetCurrentProcessorNumberEx);
        SELECTCORES_HOOK(GetProcessAffinityMask);
        SELECTCORES_HOOK(SetProcessAffinityMask);
        SELECTCORES_HOOK(GetProcessGroupAffinity);
        SELECTCORES_HOOK(SetThreadAffinityMask);
        SELECTCORES_HOOK(GetThreadGroupAffinity);
        SELECTCORES_HOOK(SetThreadGroupAffinity);
        SELECTCORES_HOOK(SetThreadIdealProcessor);
        SELECTCORES_HOOK(GetThreadIdealProcessorEx);
        SELECTCORES_HOOK(SetThreadIdealProcessorEx);
        SELECTCORES_HOOK(CreateProcessA);
        SELECTCORES_HOOK(CreateProcessW);
#undef SELECTCORES_HOOK
    }
}

BOOL WINAPI DllMain(HINSTANCE aModule, DWORD aReason, LPVOID)
{
    if (DetourIsHelperProcess())
        return TRUE;
    if (aReason == DLL_PROCESS_ATTACH)
    {
        DetourRestoreAfterWith();
        install(aModule);
    }
    return TRUE;
}
