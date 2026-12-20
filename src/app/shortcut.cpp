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

#include "app/shortcut.hpp"

#include <cwchar>

#include <windows.h>
#include <msi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include "app/launcher.hpp"

namespace selectcores
{
    namespace
    {
        std::wstring expand(const std::wstring& aText)
        {
            DWORD const size = ExpandEnvironmentStringsW(aText.c_str(), nullptr, 0);
            std::wstring result(size, L'\0');
            result.resize(ExpandEnvironmentStringsW(aText.c_str(), result.data(), size) - 1);
            return result;
        }

        bool has_extension(const std::wstring& aPath, const wchar_t* aExtension)
        {
            return _wcsicmp(PathFindExtensionW(aPath.c_str()), aExtension) == 0;
        }

        std::wstring name_of(const std::wstring& aPath)
        {
            std::wstring const file = PathFindFileNameW(aPath.c_str());
            return file.substr(0, file.find_last_of(L'.'));
        }

        // Shortcuts made by Windows Installer point at a product component rather than at a file.
        std::wstring installer_target(const std::wstring& aShortcut)
        {
            wchar_t product[39] = {};
            wchar_t feature[MAX_FEATURE_CHARS + 1] = {};
            wchar_t component[39] = {};
            if (MsiGetShortcutTargetW(aShortcut.c_str(), product, feature, component) != ERROR_SUCCESS)
                return {};
            wchar_t path[MAX_PATH] = {};
            DWORD length = MAX_PATH;
            return MsiGetComponentPathW(product, component, path, &length) == INSTALLSTATE_LOCAL ? path : std::wstring{};
        }

        std::wstring property(IShellItem2* aItem, const PROPERTYKEY& aKey)
        {
            wchar_t* value = nullptr;
            std::wstring result;
            if (SUCCEEDED(aItem->GetString(aKey, &value)) && value != nullptr)
                result = value;
            CoTaskMemFree(value);
            return result;
        }

        // Shortcuts made by dragging a program out of the Start menu point at its entry in Windows' list of
        // apps (shell:AppsFolder) rather than at a file. For anything but a Store app, that knows the file.
        void resolve_app_entry(IShellLinkW* aLink, program& aResult)
        {
            // System.Link.TargetParsingPath and System.Link.Arguments
            constexpr PROPERTYKEY TargetPath = { { 0xB9B4B3FC, 0x2B51, 0x4A42, { 0xB5, 0xD8, 0x32, 0x41, 0x46, 0xAF, 0xCF, 0x25 } }, 2 };
            constexpr PROPERTYKEY Arguments = { { 0x436F2667, 0x14E2, 0x4FEB, { 0xB3, 0x0A, 0x14, 0x6C, 0x53, 0xB5, 0xB6, 0x74 } }, 100 };

            PIDLIST_ABSOLUTE list = nullptr;
            if (aLink->GetIDList(&list) != S_OK)
                return;
            Microsoft::WRL::ComPtr<IShellItem2> item;
            HRESULT const found = SHCreateItemFromIDList(list, IID_PPV_ARGS(&item));
            CoTaskMemFree(list);
            if (FAILED(found))
                return;
            std::wstring const path = expand(property(item.Get(), TargetPath));
            if (path.empty() || PathIsRelativeW(path.c_str())) // a Store app has an ID here, not a path
                return;
            aResult.path = path;
            if (aResult.arguments.empty())
                aResult.arguments = expand(property(item.Get(), Arguments));
        }

        program resolve_shortcut(const std::wstring& aShortcut)
        {
            using Microsoft::WRL::ComPtr;

            ComPtr<IShellLinkW> link;
            ComPtr<IPersistFile> file;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
                FAILED(link.As(&file)) ||
                FAILED(file->Load(aShortcut.c_str(), STGM_READ)))
                throw launch_error{ L"Couldn\u2019t read the shortcut." };

            program result;
            std::wstring buffer(32768, L'\0');
            result.path = installer_target(aShortcut);
            if (result.path.empty() && link->GetPath(buffer.data(), static_cast<int>(buffer.size()), nullptr, 0) == S_OK)
                result.path = expand(buffer.c_str());
            if (SUCCEEDED(link->GetArguments(buffer.data(), static_cast<int>(buffer.size()))))
                result.arguments = expand(buffer.c_str());
            if (SUCCEEDED(link->GetWorkingDirectory(buffer.data(), static_cast<int>(buffer.size()))))
                result.workingDirectory = expand(buffer.c_str());
            link->GetShowCmd(&result.showCommand);

            ComPtr<IShellLinkDataList> data;
            DWORD flags = 0;
            if (SUCCEEDED(link.As(&data)) && SUCCEEDED(data->GetFlags(&flags)))
                result.runAsAdministrator = (flags & SLDF_RUNAS_USER) != 0;

            if (result.path.empty())
                resolve_app_entry(link.Get(), result);
            if (result.path.empty())
                throw launch_error{ L"That shortcut doesn\u2019t point to a program file. Store apps are started by "
                    L"Windows itself, so they can\u2019t be limited from here." };
            return result;
        }
    }

    program resolve(const std::wstring& aFile)
    {
        if (has_extension(aFile, L".url"))
            throw launch_error{ L"That\u2019s a web or game-library link, which another program opens. "
                L"Drop a shortcut to the program itself." };

        program result;
        if (has_extension(aFile, L".lnk"))
            result = resolve_shortcut(aFile);
        else
            result.path = aFile;
        result.name = name_of(aFile);

        DWORD const attributes = GetFileAttributesW(result.path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
            throw launch_error{ L"Couldn\u2019t find \u201C" + result.path + L"\u201D." };

        bool const batch = has_extension(result.path, L".bat") || has_extension(result.path, L".cmd");
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !(batch || has_extension(result.path, L".exe") || has_extension(result.path, L".com")))
            throw launch_error{ L"\u201C" + result.name + L"\u201D isn\u2019t a program. Drop a shortcut to a program." };

        if (result.workingDirectory.empty() || !PathIsDirectoryW(result.workingDirectory.c_str()))
            result.workingDirectory = result.path.substr(0, result.path.find_last_of(L'\\') + 1);

        if (batch)
        {
            // The outer quotes are for cmd.exe, which strips one pair.
            result.arguments = L"/c \"\"" + result.path + L"\" " + result.arguments + L"\"";
            result.path = expand(L"%SystemRoot%\\System32\\cmd.exe");
        }
        return result;
    }
}
