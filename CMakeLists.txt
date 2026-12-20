# Copyright (C) 2026 Leigh Johnston
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

cmake_minimum_required(VERSION 3.21)

# The version is in res/SelectCores.rc as well.
project(SelectCores VERSION 1.0.0 LANGUAGES CXX RC)

if(NOT WIN32)
    message(FATAL_ERROR "SelectCores is a Windows utility.")
endif()

if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM")
    message(FATAL_ERROR "SelectCores supports x64 (and, for the shim, x86) only. Configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: the shim is loaded into other people's processes, so it must not drag in a runtime DLL.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(SELECTCORES_BITS 64)
else()
    set(SELECTCORES_BITS 32)
endif()

# Everything lands in one directory: SelectCores.exe expects to find its shim DLLs next to it.
set(SELECTCORES_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin" CACHE PATH "Where the binaries are written")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${SELECTCORES_OUTPUT_DIR}/$<CONFIG>")

# ---------------------------------------------------------------------------------------------------
# Microsoft Detours (MIT). It has no CMake build of its own, so compile the sources directly.

include(FetchContent)
FetchContent_Declare(detours
    GIT_REPOSITORY https://github.com/microsoft/Detours.git
    GIT_TAG        8ec477064c39a260fb6d9916c3e602168e63c0a4)
FetchContent_MakeAvailable(detours)

add_library(detours STATIC
    ${detours_SOURCE_DIR}/src/creatwth.cpp
    ${detours_SOURCE_DIR}/src/detours.cpp
    ${detours_SOURCE_DIR}/src/disasm.cpp
    ${detours_SOURCE_DIR}/src/image.cpp
    ${detours_SOURCE_DIR}/src/modules.cpp)
# Not C++20, which turns on MSVC's strict conformance mode; Detours isn't written for that.
set_target_properties(detours PROPERTIES CXX_STANDARD 14)
target_include_directories(detours SYSTEM PUBLIC ${detours_SOURCE_DIR}/src)
target_compile_definitions(detours PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
if(SELECTCORES_BITS EQUAL 64)
    target_compile_definitions(detours PRIVATE DETOURS_X64 DETOURS_64BIT)
else()
    target_compile_definitions(detours PRIVATE DETOURS_X86)
endif()
if(NOT MSVC)
    target_compile_options(detours PRIVATE -fpermissive -w)
endif()

# ---------------------------------------------------------------------------------------------------

add_library(selectcores_options INTERFACE)
target_compile_definitions(selectcores_options INTERFACE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_include_directories(selectcores_options INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(selectcores_options INTERFACE /W4 /utf-8 /permissive- /EHsc)
else()
    target_compile_options(selectcores_options INTERFACE -Wall -Wextra -Wno-cast-function-type)
    target_link_options(selectcores_options INTERFACE -static)
endif()

# The DLL that is loaded into the launched program and makes the hidden cores disappear.
add_library(selectcores_shim SHARED
    src/common/cpu_map.hpp
    src/common/inject.hpp
    src/common/inject.cpp
    src/common/processor_info.hpp
    src/common/processor_info.cpp
    src/shim/shim.cpp
    src/shim/shim.def)
target_link_libraries(selectcores_shim PRIVATE selectcores_options detours)
set_target_properties(selectcores_shim PROPERTIES OUTPUT_NAME "SelectCores${SELECTCORES_BITS}" PREFIX "")

# Reports what a program sees, and which cores its threads really ran on.
add_executable(core_probe tests/core_probe.cpp)
target_link_libraries(core_probe PRIVATE selectcores_options)
target_compile_definitions(core_probe PRIVATE _CRT_SECURE_NO_WARNINGS)
set_target_properties(core_probe PROPERTIES OUTPUT_NAME "CoreProbe${SELECTCORES_BITS}")

if(SELECTCORES_BITS EQUAL 64)
    add_executable(SelectCores WIN32
        src/app/launcher.cpp
        src/app/launcher.hpp
        src/app/main.cpp
        src/app/shortcut.cpp
        src/app/shortcut.hpp
        src/app/topology.cpp
        src/app/topology.hpp
        src/app/window.cpp
        src/app/window.hpp
        src/common/inject.cpp
        src/common/inject.hpp
        res/SelectCores.rc)
    if(MSVC)
        # The manifest comes from the .rc file.
        target_link_options(SelectCores PRIVATE /MANIFEST:NO)
    else()
        target_link_options(SelectCores PRIVATE -municode)
    endif()
    target_link_libraries(SelectCores PRIVATE
        selectcores_options detours gdiplus dwmapi shell32 ole32 uuid advapi32 msi shlwapi)
    add_dependencies(SelectCores selectcores_shim)
endif()

if(SELECTCORES_BITS EQUAL 64)
    # All in one directory, as SelectCores.exe looks for its shims next to itself.
    install(TARGETS SelectCores selectcores_shim RUNTIME DESTINATION .)
    # Built by a separate pass (see below), so it isn't a target here.
    install(FILES "${SELECTCORES_OUTPUT_DIR}/$<CONFIG>/SelectCores32.dll" DESTINATION . OPTIONAL)
    install(FILES LICENSE README.md DESTINATION .)
    install(FILES ${detours_SOURCE_DIR}/LICENSE DESTINATION . RENAME LICENSE-Detours.txt)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(processor_info_test tests/processor_info_test.cpp src/common/processor_info.cpp)
    target_link_libraries(processor_info_test PRIVATE selectcores_options)
    set_target_properties(processor_info_test PROPERTIES OUTPUT_NAME "processor_info_test${SELECTCORES_BITS}")
    add_test(NAME processor_info COMMAND processor_info_test)
endif()

# ---------------------------------------------------------------------------------------------------
# 32-bit programs need a 32-bit shim, and one CMake build tree can only target one architecture, so
# build this same project a second time for Win32. (The 32-bit pass builds only the shim and tests.)

if(SELECTCORES_BITS EQUAL 64)
    if(CMAKE_GENERATOR MATCHES "Visual Studio")
        option(SELECTCORES_BUILD_32BIT "Also build the shim for 32-bit programs" ON)
        if(SELECTCORES_BUILD_32BIT)
            include(ExternalProject)
            ExternalProject_Add(selectcores_32bit
                SOURCE_DIR               ${CMAKE_CURRENT_SOURCE_DIR}
                BINARY_DIR               ${CMAKE_BINARY_DIR}/win32
                CMAKE_GENERATOR          ${CMAKE_GENERATOR}
                CMAKE_GENERATOR_PLATFORM Win32
                CMAKE_GENERATOR_TOOLSET  "${CMAKE_GENERATOR_TOOLSET}"
                CMAKE_GENERATOR_INSTANCE "${CMAKE_GENERATOR_INSTANCE}"
                CMAKE_ARGS
                    -DBUILD_TESTING=${BUILD_TESTING}
                    -DSELECTCORES_OUTPUT_DIR=${SELECTCORES_OUTPUT_DIR}
                    -DFETCHCONTENT_SOURCE_DIR_DETOURS=${detours_SOURCE_DIR}
                BUILD_COMMAND            ${CMAKE_COMMAND} --build <BINARY_DIR> --config $<CONFIG>
                INSTALL_COMMAND          ""
                BUILD_ALWAYS             ON)
            add_dependencies(SelectCores selectcores_32bit)
        endif()
    else()
        message(STATUS
            "SelectCores: this generator builds one architecture at a time. For 32-bit programs, configure "
            "a second build with a 32-bit compiler and -DSELECTCORES_OUTPUT_DIR=${SELECTCORES_OUTPUT_DIR}")
    endif()
endif()

# ---------------------------------------------------------------------------------------------------
# The installer: build the "package" target (PACKAGE in Visual Studio). Needs NSIS, https://nsis.sourceforge.io
# It installs whatever the install() rules above do.

if(SELECTCORES_BITS EQUAL 64)
    set(CPACK_VERBATIM_VARIABLES TRUE)
    set(CPACK_GENERATOR NSIS)
    set(CPACK_PACKAGE_NAME SelectCores)
    set(CPACK_PACKAGE_VENDOR "i42 Software")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Choose how many CPU cores a program can see and use")
    set(CPACK_PACKAGE_FILE_NAME "SelectCores-${PROJECT_VERSION}-setup")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    # No version in these, so that a new version replaces the old one.
    set(CPACK_PACKAGE_INSTALL_DIRECTORY SelectCores)
    set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY SelectCores)

    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/res/installer.nsh" SELECTCORES_INSTALLER_NSH)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/res/SelectCores.ico" SELECTCORES_INSTALLER_ICON)
    set(CPACK_NSIS_PACKAGE_NAME SelectCores)
    set(CPACK_NSIS_DISPLAY_NAME SelectCores)
    set(CPACK_NSIS_INSTALLED_ICON_NAME SelectCores.exe)
    set(CPACK_NSIS_MUI_ICON "${SELECTCORES_INSTALLER_ICON}")
    set(CPACK_NSIS_MUI_UNIICON "${SELECTCORES_INSTALLER_ICON}")
    set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)
    set(CPACK_NSIS_DEFINES "!include \"${SELECTCORES_INSTALLER_NSH}\"")
    set(CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS "!insertmacro SelectCoresWaitUntilUnused")
    set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS "!insertmacro SelectCoresWaitUntilUnused")
    set(CPACK_NSIS_CREATE_ICONS_EXTRA
        "CreateShortCut \"$SMPROGRAMS\\$STARTMENU_FOLDER\\SelectCores.lnk\" \"$INSTDIR\\SelectCores.exe\"")
    set(CPACK_NSIS_DELETE_ICONS_EXTRA "Delete \"$SMPROGRAMS\\$MUI_TEMP\\SelectCores.lnk\"")
    include(CPack)
endif()
