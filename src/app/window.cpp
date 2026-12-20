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

#include "app/window.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <objidl.h>
#include <shellapi.h>

namespace Gdiplus // whose headers need these, and we define NOMINMAX
{
    using std::max;
    using std::min;
}
#include <gdiplus.h>

namespace selectcores
{
    namespace
    {
        constexpr const wchar_t* ClassName = L"SelectCoresWindow";
        constexpr const wchar_t* SettingsKey = L"Software\\SelectCores";

        // All in units of 1/96 inch.
        constexpr int Margin = 16;
        constexpr int Gap = 6;
        constexpr int ToolbarHeight = 30;
        constexpr int LegendHeight = 18;
        constexpr int CheckboxHeight = 24;
        constexpr int HeadlineHeight = 24;
        constexpr int StatusHeight = 70;
        constexpr int MinimumWidth = 296;

        constexpr float UnusedOpacity = 0.5f;

        struct palette
        {
            Gdiplus::Color background;
            Gdiplus::Color text;
            Gdiplus::Color quietText;
            Gdiplus::Color warningText;
            Gdiplus::Color outline;
            Gdiplus::Color accent;
            Gdiplus::Color chipBody;
            Gdiplus::Color chipPins;
        };

        const palette LightPalette = {
            { 0xF7, 0xF8, 0xFA }, { 0x1B, 0x1F, 0x27 }, { 0x5A, 0x62, 0x70 }, { 0xB4, 0x23, 0x18 },
            { 0x8A, 0x92, 0xA0 }, { 0x1F, 0x5F, 0xD6 }, { 0x2A, 0x2F, 0x3A }, { 0x9A, 0x84, 0x4C } };

        const palette DarkPalette = {
            { 0x1C, 0x1F, 0x26 }, { 0xF1, 0xF3, 0xF6 }, { 0xA6, 0xAE, 0xBC }, { 0xFF, 0x9A, 0x8F },
            { 0x7B, 0x84, 0x94 }, { 0x7F, 0xB0, 0xFF }, { 0x3A, 0x41, 0x4F }, { 0xD3, 0xB8, 0x72 } };

        // The face of the chip. Dark enough for white lettering in either theme.
        Gdiplus::Color color_of(core_type aType)
        {
            switch (aType)
            {
            case core_type::Performance: return { 0xC2, 0x41, 0x0C };
            case core_type::Efficient:   return { 0x15, 0x7A, 0x3C };
            case core_type::LowPower:    return { 0x0B, 0x6E, 0x8A };
            default:                     return { 0x2B, 0x5F, 0xC7 };
            }
        }

        bool dark_mode()
        {
            DWORD light = 1;
            DWORD size = sizeof(light);
            RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
            return light == 0;
        }

        void save_selection(const selection& aSelection)
        {
            DWORD const cores = aSelection.range;
            DWORD const allThreads = aSelection.allThreads ? 1 : 0;
            DWORD const individual = aSelection.individual ? 1 : 0;
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"Cores", REG_DWORD, &cores, sizeof(cores));
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"AllThreads", REG_DWORD, &allThreads, sizeof(allThreads));
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"Individual", REG_DWORD, &individual, sizeof(individual));
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"Picked", REG_QWORD, &aSelection.picked, sizeof(aSelection.picked));
        }

        void save_position(const POINT& aPosition)
        {
            RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, L"Position", REG_BINARY, &aPosition, sizeof(aPosition));
        }

        bool load_position(POINT& aPosition)
        {
            DWORD size = sizeof(aPosition);
            return RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"Position", RRF_RT_REG_BINARY, nullptr, &aPosition, &size) == ERROR_SUCCESS &&
                size == sizeof(aPosition);
        }

        void add_rounded_rectangle(Gdiplus::GraphicsPath& aPath, const Gdiplus::RectF& aRect, float aRadius)
        {
            float const d = aRadius * 2.0f;
            aPath.AddArc(aRect.X, aRect.Y, d, d, 180.0f, 90.0f);
            aPath.AddArc(aRect.GetRight() - d, aRect.Y, d, d, 270.0f, 90.0f);
            aPath.AddArc(aRect.GetRight() - d, aRect.GetBottom() - d, d, d, 0.0f, 90.0f);
            aPath.AddArc(aRect.X, aRect.GetBottom() - d, d, d, 90.0f, 90.0f);
            aPath.CloseFigure();
        }

        void fill_rounded_rectangle(Gdiplus::Graphics& aGraphics, const Gdiplus::RectF& aRect, float aRadius, const Gdiplus::Color& aColor)
        {
            Gdiplus::GraphicsPath path;
            add_rounded_rectangle(path, aRect, aRadius);
            Gdiplus::SolidBrush const brush{ aColor };
            aGraphics.FillPath(&brush, &path);
        }

        void draw_text(Gdiplus::Graphics& aGraphics, const std::wstring& aText, const Gdiplus::RectF& aRect, float aPixels, int aStyle,
            const Gdiplus::Color& aColor, Gdiplus::StringAlignment aHorizontal, Gdiplus::StringAlignment aVertical, bool aWrap = false)
        {
            Gdiplus::Font const font{ L"Segoe UI", aPixels, aStyle, Gdiplus::UnitPixel };
            Gdiplus::SolidBrush const brush{ aColor };
            Gdiplus::StringFormat format{ Gdiplus::StringFormat::GenericTypographic() };
            format.SetAlignment(aHorizontal);
            format.SetLineAlignment(aVertical);
            format.SetTrimming(aWrap ? Gdiplus::StringTrimmingEllipsisWord : Gdiplus::StringTrimmingNone);
            format.SetFormatFlags(aWrap ? Gdiplus::StringFormatFlagsLineLimit : Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
            aGraphics.DrawString(aText.c_str(), -1, &font, aRect, &format, &brush);
        }

        // Task Manager's numbers for the logical processors in the mask: "0", "0-1" (with an en dash) or "0, 8".
        std::wstring cpu_numbers(std::uint64_t aProcessors)
        {
            int const first = std::countr_zero(aProcessors);
            int const last = 63 - std::countl_zero(aProcessors);
            int const count = std::popcount(aProcessors);
            if (count > 1 && last - first + 1 == count)
                return std::to_wstring(first) + L"\u2013" + std::to_wstring(last);
            std::wstring result;
            for (int i = first; i <= last; ++i)
                if (aProcessors & (1ull << i))
                    result += (result.empty() ? L"" : L", ") + std::to_wstring(i);
            return result;
        }

        void draw_chip(Gdiplus::Graphics& aGraphics, float aSize, const std::wstring& aNumber, core_type aType, const palette& aPalette)
        {
            float const unit = aSize / 64.0f;
            Gdiplus::RectF const body{ 7.0f * unit, 7.0f * unit, 50.0f * unit, 50.0f * unit };
            Gdiplus::RectF const face{ 11.0f * unit, 11.0f * unit, 42.0f * unit, 42.0f * unit };

            Gdiplus::SolidBrush const pins{ aPalette.chipPins };
            for (int i = 0; i < 5; ++i)
            {
                float const along = (14.0f + 8.25f * i) * unit;
                float const wide = 3.0f * unit;
                float const length = 6.0f * unit;
                aGraphics.FillRectangle(&pins, along, 2.0f * unit, wide, length);
                aGraphics.FillRectangle(&pins, along, 56.0f * unit, wide, length);
                aGraphics.FillRectangle(&pins, 2.0f * unit, along, length, wide);
                aGraphics.FillRectangle(&pins, 56.0f * unit, along, length, wide);
            }
            fill_rounded_rectangle(aGraphics, body, 5.0f * unit, aPalette.chipBody);
            fill_rounded_rectangle(aGraphics, face, 3.0f * unit, color_of(aType));

            // The dot that marks pin 1.
            Gdiplus::SolidBrush const dot{ Gdiplus::Color{ 170, 255, 255, 255 } };
            aGraphics.FillEllipse(&dot, 13.5f * unit, 13.5f * unit, 3.5f * unit, 3.5f * unit);

            Gdiplus::Color const white{ 255, 255, 255 };
            float const numberSize = aNumber.size() <= 2 ? 22.0f : aNumber.size() <= 3 ? 18.0f : 13.0f;
            draw_text(aGraphics, aNumber, { face.X, 14.0f * unit, face.Width, 24.0f * unit }, numberSize * unit,
                Gdiplus::FontStyleBold, white, Gdiplus::StringAlignmentCenter, Gdiplus::StringAlignmentCenter);
            draw_text(aGraphics, short_name(aType), { face.X, 37.5f * unit, face.Width, 13.0f * unit }, 10.5f * unit,
                Gdiplus::FontStyleRegular, white, Gdiplus::StringAlignmentCenter, Gdiplus::StringAlignmentCenter);
        }

        class window
        {
            // The two icons above the grid.
            enum class mode
            {
                None,
                Range,
                Individual
            };

        public:
            explicit window(const topology& aTopology) :
                iTopology{ aTopology }, iSelection{ load_selection(aTopology) }, iDark{ dark_mode() }
            {
                int const count = static_cast<int>(aTopology.cores.size());
                iColumns = count <= 16 ? 4 : count <= 36 ? 6 : 8;
                iCell = count <= 36 ? 64 : 52;
                iRows = (count + iColumns - 1) / iColumns;
                for (auto const& c : aTopology.cores)
                    if (std::find(iTypes.begin(), iTypes.end(), c.type) == iTypes.end())
                        iTypes.push_back(c.type);
            }

            bool create()
            {
                HINSTANCE const instance = GetModuleHandleW(nullptr);
                WNDCLASSEXW windowClass = {};
                windowClass.cbSize = sizeof(windowClass);
                windowClass.lpfnWndProc = &window::procedure;
                windowClass.hInstance = instance;
                windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
                windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                windowClass.lpszClassName = ClassName;
                RegisterClassExW(&windowClass);

                CreateWindowExW(WS_EX_ACCEPTFILES, ClassName, L"SelectCores", Style,
                    CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr, nullptr, instance, this);
                if (iHandle == nullptr)
                    return false;

                // Explorer runs unelevated, so if we are elevated its drops would otherwise be discarded.
                constexpr UINT CopyGlobalData = 0x0049;
                for (UINT const message : { static_cast<UINT>(WM_DROPFILES), static_cast<UINT>(WM_COPYDATA), CopyGlobalData })
                    ChangeWindowMessageFilterEx(iHandle, message, MSGFLT_ALLOW, nullptr);

                // Move first: the size depends on the DPI of the monitor that it ends up on.
                POINT position;
                if (load_position(position) && reachable(position))
                    SetWindowPos(iHandle, nullptr, position.x, position.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                iDpi = GetDpiForWindow(iHandle);
                SIZE const size = outer_size(iDpi);
                SetWindowPos(iHandle, nullptr, 0, 0, size.cx, size.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                apply_theme();
                ShowWindow(iHandle, SW_SHOWNORMAL);
                return true;
            }

        private:
            static constexpr DWORD Style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

            static LRESULT CALLBACK procedure(HWND aHandle, UINT aMessage, WPARAM aWparam, LPARAM aLparam)
            {
                if (aMessage == WM_NCCREATE)
                {
                    auto const self = static_cast<window*>(reinterpret_cast<CREATESTRUCTW*>(aLparam)->lpCreateParams);
                    self->iHandle = aHandle;
                    SetWindowLongPtrW(aHandle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
                }
                auto const self = reinterpret_cast<window*>(GetWindowLongPtrW(aHandle, GWLP_USERDATA));
                return self != nullptr ? self->handle(aMessage, aWparam, aLparam) : DefWindowProcW(aHandle, aMessage, aWparam, aLparam);
            }

            LRESULT handle(UINT aMessage, WPARAM aWparam, LPARAM aLparam)
            {
                switch (aMessage)
                {
                case WM_PAINT:
                    paint();
                    return 0;
                case WM_ERASEBKGND:
                    return 1;
                case WM_MOUSEMOVE:
                    track_mouse();
                    hover(core_at(GET_X_LPARAM(aLparam), GET_Y_LPARAM(aLparam)), mode_at(GET_X_LPARAM(aLparam), GET_Y_LPARAM(aLparam)));
                    return 0;
                case WM_MOUSELEAVE:
                    iTracking = false;
                    hover(0, mode::None);
                    return 0;
                case WM_MOVE:
                    if (!IsIconic(iHandle)) // a minimized window is moved out of sight
                    {
                        RECT r;
                        GetWindowRect(iHandle, &r);
                        iPosition = { r.left, r.top };
                    }
                    return 0;
                case WM_ENDSESSION: // Windows is shutting down, and won't destroy the window
                    if (aWparam)
                        save_position(iPosition);
                    return 0;
                case WM_LBUTTONDOWN:
                    click(GET_X_LPARAM(aLparam), GET_Y_LPARAM(aLparam));
                    return 0;
                case WM_KEYDOWN:
                    key(aWparam);
                    return 0;
                case WM_DROPFILES:
                    drop(reinterpret_cast<HDROP>(aWparam));
                    return 0;
                case WM_DPICHANGED:
                {
                    iDpi = HIWORD(aWparam);
                    auto const& r = *reinterpret_cast<const RECT*>(aLparam);
                    SetWindowPos(iHandle, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                    InvalidateRect(iHandle, nullptr, FALSE);
                    return 0;
                }
                case WM_SETTINGCHANGE:
                    if (dark_mode() != iDark)
                    {
                        iDark = !iDark;
                        apply_theme();
                    }
                    return 0;
                case WM_DESTROY:
                    save_position(iPosition);
                    PostQuitMessage(0);
                    return 0;
                default:
                    return DefWindowProcW(iHandle, aMessage, aWparam, aLparam);
                }
            }

            // Whether enough of the title bar would be on a monitor to take hold of. Monitors come and go.
            bool reachable(const POINT& aPosition) const
            {
                POINT const title = { aPosition.x + outer_size(96).cx / 2, aPosition.y + GetSystemMetrics(SM_CYCAPTION) / 2 };
                return MonitorFromPoint(title, MONITOR_DEFAULTTONULL) != nullptr;
            }

            // Layout ------------------------------------------------------------------------------------

            float scaled(int aUnits) const
            {
                return static_cast<float>(aUnits) * static_cast<float>(iDpi) / 96.0f;
            }

            int grid_width() const { return iColumns * iCell + (iColumns - 1) * Gap; }
            int grid_height() const { return iRows * iCell + (iRows - 1) * Gap; }
            int width() const { return std::max(grid_width() + 2 * Margin, MinimumWidth); }
            int grid_top() const { return Margin + ToolbarHeight + 10; }
            int legend_top() const { return grid_top() + grid_height() + 10; }
            int checkbox_top() const { return legend_top() + LegendHeight * static_cast<int>(iTypes.size()) + 6; }
            int headline_top() const { return checkbox_top() + (iTopology.multithreaded() ? CheckboxHeight + 6 : 0); }
            int height() const { return headline_top() + HeadlineHeight + StatusHeight + Margin / 2; }

            SIZE outer_size(UINT aDpi) const
            {
                RECT r = { 0, 0, MulDiv(width(), aDpi, 96), MulDiv(height(), aDpi, 96) };
                AdjustWindowRectExForDpi(&r, Style, FALSE, WS_EX_ACCEPTFILES, aDpi);
                return { r.right - r.left, r.bottom - r.top };
            }

            Gdiplus::RectF chip_rectangle(std::uint32_t aNumber) const
            {
                int const index = static_cast<int>(aNumber) - 1;
                int const left = (width() - grid_width()) / 2;
                return { scaled(left + (index % iColumns) * (iCell + Gap)), scaled(grid_top() + (index / iColumns) * (iCell + Gap)),
                    scaled(iCell), scaled(iCell) };
            }

            Gdiplus::RectF checkbox_rectangle() const
            {
                return { scaled(Margin), scaled(checkbox_top()), scaled(width() - 2 * Margin), scaled(CheckboxHeight) };
            }

            Gdiplus::RectF mode_rectangle(mode aMode) const
            {
                return { scaled(Margin + (aMode == mode::Individual ? ToolbarHeight + 4 : 0)), scaled(Margin), scaled(ToolbarHeight), scaled(ToolbarHeight) };
            }

            mode mode_at(int aX, int aY) const
            {
                for (mode const m : { mode::Range, mode::Individual })
                    if (mode_rectangle(m).Contains(static_cast<float>(aX), static_cast<float>(aY)))
                        return m;
                return mode::None;
            }

            // Cores are counted from one here: in a range, choosing the nth chip chooses n cores. Zero if there's no core
            // there. What's written on the chip is Task Manager's numbering, which is something else.
            std::uint32_t core_at(int aX, int aY) const
            {
                for (std::uint32_t n = 1; n <= core_count(); ++n)
                    if (chip_rectangle(n).Contains(static_cast<float>(aX), static_cast<float>(aY)))
                        return n;
                return 0;
            }

            std::uint32_t core_count() const { return static_cast<std::uint32_t>(iTopology.cores.size()); }

            // Input -------------------------------------------------------------------------------------

            void track_mouse()
            {
                if (iTracking)
                    return;
                TRACKMOUSEEVENT event = { sizeof(event), TME_LEAVE, iHandle, 0 };
                iTracking = TrackMouseEvent(&event) != FALSE;
            }

            void hover(std::uint32_t aCore, mode aMode)
            {
                if (aCore == iHovered && aMode == iHoveredMode)
                    return;
                iHovered = aCore;
                iHoveredMode = aMode;
                InvalidateRect(iHandle, nullptr, FALSE);
            }

            void click(int aX, int aY)
            {
                iCursor = 0;
                if (mode const m = mode_at(aX, aY); m != mode::None)
                    set_mode(m);
                else if (std::uint32_t const n = core_at(aX, aY))
                {
                    if (iSelection.individual)
                        toggle_core(n);
                    else
                        select(n);
                }
                else if (iTopology.multithreaded() && checkbox_rectangle().Contains(static_cast<float>(aX), static_cast<float>(aY)))
                    toggle_threads();
            }

            void key(WPARAM aKey)
            {
                // The arrow keys change the end of the range, or which core Space would pick.
                int const current = static_cast<int>(iSelection.individual ? iCursor : iSelection.range);
                auto const go = [this](int aCore)
                {
                    if (!iSelection.individual)
                        return select(aCore);
                    iCursor = clamped(aCore);
                    InvalidateRect(iHandle, nullptr, FALSE);
                };
                switch (aKey)
                {
                case VK_LEFT:  go(current - 1); break;
                case VK_RIGHT: go(current + 1); break;
                case VK_UP:    go(current - iColumns); break;
                case VK_DOWN:  go(current + iColumns); break;
                case VK_HOME:  go(1); break;
                case VK_END:   go(static_cast<int>(core_count())); break;
                case VK_SPACE:
                    if (iSelection.individual && iCursor != 0)
                        toggle_core(iCursor);
                    break;
                case 'R':      set_mode(mode::Range); break;
                case 'I':      set_mode(mode::Individual); break;
                case 'T':
                    if (iTopology.multithreaded())
                        toggle_threads();
                    break;
                }
            }

            std::uint32_t clamped(int aCore) const
            {
                return static_cast<std::uint32_t>(std::clamp(aCore, 1, static_cast<int>(core_count())));
            }

            void set_mode(mode aMode)
            {
                bool const individual = aMode == mode::Individual;
                if (individual == iSelection.individual)
                    return;
                if (individual && iSelection.picked == 0)
                    iSelection.picked = iSelection.cores(); // the first time, start from the range
                iSelection.individual = individual;
                iCursor = 0;
                selection_changed();
            }

            void select(int aCount)
            {
                iSelection.range = clamped(aCount);
                selection_changed();
            }

            void toggle_core(std::uint32_t aNumber)
            {
                std::uint64_t const picked = iSelection.picked ^ (1ull << (aNumber - 1));
                if (picked != 0) // a program has to run somewhere
                    iSelection.picked = picked;
                selection_changed();
                if (picked == 0)
                {
                    iHovered = 0;
                    iStatus = { L"At least one core has to stay selected.", true };
                }
            }

            void toggle_threads()
            {
                iSelection.allThreads = !iSelection.allThreads;
                selection_changed();
            }

            void selection_changed()
            {
                save_selection(iSelection);
                iStatus = {};
                InvalidateRect(iHandle, nullptr, FALSE);
            }

            void drop(HDROP aDrop)
            {
                std::vector<std::wstring> files(DragQueryFileW(aDrop, 0xFFFFFFFF, nullptr, 0));
                for (UINT i = 0; i < files.size(); ++i)
                {
                    files[i].resize(DragQueryFileW(aDrop, i, nullptr, 0) + 1);
                    files[i].resize(DragQueryFileW(aDrop, i, files[i].data(), static_cast<UINT>(files[i].size())));
                }
                DragFinish(aDrop);

                SetForegroundWindow(iHandle); // so that we can hand the foreground on to the program
                HCURSOR const oldCursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                for (auto const& file : files)
                {
                    try
                    {
                        iStatus = launch(file, iTopology, iSelection);
                    }
                    catch (const launch_error& error)
                    {
                        iStatus = { error.message, true };
                    }
                    if (iStatus.warning)
                        break; // leave it on show
                }
                SetCursor(oldCursor);
                iHoveredMode = mode::None;
                iHovered = 0; // the pointer is over a chip now, but the result matters more
                InvalidateRect(iHandle, nullptr, FALSE);
            }

            // Drawing -----------------------------------------------------------------------------------

            const palette& colors() const { return iDark ? DarkPalette : LightPalette; }

            void apply_theme()
            {
                constexpr DWORD UseImmersiveDarkMode = 20;
                BOOL const dark = iDark;
                DwmSetWindowAttribute(iHandle, UseImmersiveDarkMode, &dark, sizeof(dark));
                InvalidateRect(iHandle, nullptr, FALSE);
            }

            void paint()
            {
                PAINTSTRUCT ps;
                HDC const dc = BeginPaint(iHandle, &ps);
                RECT client;
                GetClientRect(iHandle, &client);
                if (client.right > 0 && client.bottom > 0)
                {
                    Gdiplus::Bitmap buffer{ client.right, client.bottom, PixelFormat32bppPARGB };
                    {
                        Gdiplus::Graphics graphics{ &buffer };
                        draw(graphics);
                    }
                    Gdiplus::Graphics{ dc }.DrawImage(&buffer, 0, 0, client.right, client.bottom);
                }
                EndPaint(iHandle, &ps);
            }

            static void prepare(Gdiplus::Graphics& aGraphics)
            {
                aGraphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                aGraphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                aGraphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
            }

            void draw(Gdiplus::Graphics& aGraphics)
            {
                prepare(aGraphics);
                aGraphics.Clear(colors().background);
                draw_toolbar(aGraphics);
                for (std::uint32_t n = 1; n <= core_count(); ++n)
                    draw_core(aGraphics, n);
                draw_legend(aGraphics);
                if (iTopology.multithreaded())
                    draw_checkbox(aGraphics);
                draw_status(aGraphics);
            }

            void draw_toolbar(Gdiplus::Graphics& aGraphics)
            {
                for (mode const m : { mode::Range, mode::Individual })
                {
                    bool const chosen = (m == mode::Individual) == iSelection.individual;
                    Gdiplus::RectF const button = mode_rectangle(m);
                    if (chosen)
                        fill_rounded_rectangle(aGraphics, button, scaled(5), colors().accent);
                    else
                    {
                        Gdiplus::GraphicsPath path;
                        add_rounded_rectangle(path, button, scaled(5));
                        Gdiplus::Pen const pen{ m == iHoveredMode ? colors().text : colors().outline, scaled(1) };
                        aGraphics.DrawPath(&pen, &path);
                    }

                    // A small grid of cores: the first few of them, or some here and there.
                    constexpr unsigned RangePattern = 0b000011111;
                    constexpr unsigned IndividualPattern = 0b010100001;
                    unsigned const pattern = m == mode::Range ? RangePattern : IndividualPattern;
                    Gdiplus::Color const ink = chosen ? colors().background : colors().text;
                    Gdiplus::Color const faint{ 80, ink.GetR(), ink.GetG(), ink.GetB() };
                    for (int i = 0; i < 9; ++i)
                    {
                        Gdiplus::SolidBrush const brush{ pattern & (1u << i) ? ink : faint };
                        aGraphics.FillRectangle(&brush, button.X + scaled(7 + i % 3 * 6), button.Y + scaled(7 + i / 3 * 6), scaled(4), scaled(4));
                    }
                }
                Gdiplus::RectF const last = mode_rectangle(mode::Individual);
                float const left = last.GetRight() + scaled(10);
                draw_text(aGraphics, iSelection.individual ? L"Individual cores" : L"Range of cores",
                    { left, last.Y, scaled(width() - Margin) - left, last.Height }, scaled(13), Gdiplus::FontStyleRegular,
                    colors().text, Gdiplus::StringAlignmentNear, Gdiplus::StringAlignmentCenter);
            }

            void draw_core(Gdiplus::Graphics& aGraphics, std::uint32_t aNumber)
            {
                core const& c = iTopology.cores[aNumber - 1];
                // Draw the chip on its own first, so that its opacity applies to it as a whole.
                Gdiplus::RectF const place = chip_rectangle(aNumber);
                int const size = static_cast<int>(std::lround(place.Width));
                Gdiplus::Bitmap chip{ size, size, PixelFormat32bppPARGB };
                {
                    Gdiplus::Graphics graphics{ &chip };
                    prepare(graphics);
                    draw_chip(graphics, static_cast<float>(size), cpu_numbers(c.used(iSelection.allThreads)), c.type, colors());
                }
                Gdiplus::ColorMatrix const opacity = { {
                    { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
                    { 0.0f, 1.0f, 0.0f, 0.0f, 0.0f },
                    { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f },
                    { 0.0f, 0.0f, 0.0f, iSelection.includes(aNumber - 1) ? 1.0f : UnusedOpacity, 0.0f },
                    { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f } } };
                Gdiplus::ImageAttributes attributes;
                attributes.SetColorMatrix(&opacity);
                Gdiplus::Rect const target{ static_cast<int>(std::lround(place.X)), static_cast<int>(std::lround(place.Y)), size, size };
                aGraphics.DrawImage(&chip, target, 0, 0, size, size, Gdiplus::UnitPixel, &attributes);

                // The end of the range or, if cores are being picked with the keyboard, where that has got to.
                bool const selected = aNumber == (iSelection.individual ? iCursor : iSelection.range);
                if (selected || aNumber == iHovered)
                {
                    Gdiplus::RectF ring{ static_cast<float>(target.X), static_cast<float>(target.Y), static_cast<float>(size), static_cast<float>(size) };
                    ring.Inflate(scaled(1), scaled(1));
                    Gdiplus::GraphicsPath path;
                    add_rounded_rectangle(path, ring, scaled(6));
                    Gdiplus::Pen const pen{ selected ? colors().accent : colors().outline, scaled(selected ? 2 : 1) };
                    aGraphics.DrawPath(&pen, &path);
                }
            }

            void draw_legend(Gdiplus::Graphics& aGraphics)
            {
                int top = legend_top();
                for (core_type const type : iTypes)
                {
                    auto const count = static_cast<std::uint32_t>(std::count_if(iTopology.cores.begin(), iTopology.cores.end(),
                        [type](const core& c) { return c.type == type; }));
                    fill_rounded_rectangle(aGraphics, { scaled(Margin + 1), scaled(top + 4), scaled(10), scaled(10) }, scaled(2), color_of(type));
                    std::wstring const text = type == core_type::Standard ?
                        std::wstring{ L"Standard (all cores are the same type)" } :
                        std::wstring{ short_name(type) } + L": " + long_name(type) + L" (" + std::to_wstring(count) + L")";
                    draw_text(aGraphics, text, { scaled(Margin + 18), scaled(top), scaled(width() - 2 * Margin - 18), scaled(LegendHeight) },
                        scaled(12), Gdiplus::FontStyleRegular, colors().quietText, Gdiplus::StringAlignmentNear, Gdiplus::StringAlignmentCenter);
                    top += LegendHeight;
                }
            }

            void draw_checkbox(Gdiplus::Graphics& aGraphics)
            {
                Gdiplus::RectF const row = checkbox_rectangle();
                float const side = scaled(14);
                Gdiplus::RectF const box{ row.X, row.Y + (row.Height - side) / 2.0f, side, side };
                if (iSelection.allThreads)
                {
                    fill_rounded_rectangle(aGraphics, box, scaled(3), colors().accent);
                    Gdiplus::Pen pen{ colors().background, scaled(2) };
                    Gdiplus::PointF const tick[] = {
                        { box.X + side * 0.22f, box.Y + side * 0.52f }, { box.X + side * 0.42f, box.Y + side * 0.72f }, { box.X + side * 0.78f, box.Y + side * 0.30f } };
                    aGraphics.DrawLines(&pen, tick, 3);
                }
                else
                {
                    Gdiplus::GraphicsPath path;
                    add_rounded_rectangle(path, box, scaled(3));
                    Gdiplus::Pen const pen{ colors().outline, scaled(1) };
                    aGraphics.DrawPath(&pen, &path);
                }
                draw_text(aGraphics, L"Use both hardware threads of each core", { row.X + scaled(22), row.Y, row.Width - scaled(22), row.Height },
                    scaled(13), Gdiplus::FontStyleRegular, colors().text, Gdiplus::StringAlignmentNear, Gdiplus::StringAlignmentCenter);
            }

            void draw_status(Gdiplus::Graphics& aGraphics)
            {
                std::wstring headline = std::to_wstring(iSelection.count()) + L" of " + count_of(core_count(), L"core");
                if (iTopology.multithreaded())
                    headline += L", " + count_of(static_cast<std::uint32_t>(
                        std::popcount(iTopology.processors(iSelection.cores(), iSelection.allThreads))), L"CPU");
                float const textWidth = scaled(width() - 2 * Margin);
                draw_text(aGraphics, headline, { scaled(Margin), scaled(headline_top()), textWidth, scaled(HeadlineHeight) },
                    scaled(15), Gdiplus::FontStyleBold, colors().text, Gdiplus::StringAlignmentNear, Gdiplus::StringAlignmentCenter);

                std::wstring message;
                bool warning = false;
                if (iHovered != 0)
                    message = describe(iHovered);
                else if (iHoveredMode == mode::Range)
                    message = L"Select a range: click a core to use that one and all those before it.";
                else if (iHoveredMode == mode::Individual)
                    message = L"Select individual cores: click each core to turn it on or off.";
                else if (!iStatus.message.empty())
                {
                    message = iStatus.message;
                    warning = iStatus.warning;
                }
                else
                {
                    message = L"Drop a shortcut here to start it on " + count_of(iSelection.count(), L"core") + L".";
                    if (iTopology.hiddenByGroup != 0)
                        message += L" Another " + count_of(iTopology.hiddenByGroup, L"core") +
                            L" can\u2019t be offered, being in a different processor group.";
                }
                draw_text(aGraphics, message, { scaled(Margin), scaled(headline_top() + HeadlineHeight), textWidth, scaled(StatusHeight) },
                    scaled(12), Gdiplus::FontStyleRegular, warning ? colors().warningText : colors().quietText,
                    Gdiplus::StringAlignmentNear, Gdiplus::StringAlignmentNear, true);
            }

            std::wstring describe(std::uint32_t aNumber) const
            {
                core const& c = iTopology.cores[aNumber - 1];
                std::uint64_t const used = c.used(iSelection.allThreads);
                std::wstring result = L"CPU " + cpu_numbers(used) + L": " + long_name(c.type) + L" core.";
                if (used != c.processors)
                    result += L" Its other thread, CPU " + cpu_numbers(c.processors & ~used) + L", stays hidden.";
                return result;
            }

            const topology& iTopology;
            selection iSelection;
            HWND iHandle = nullptr;
            UINT iDpi = 96;
            bool iDark;
            int iColumns;
            int iRows;
            int iCell;
            std::vector<core_type> iTypes; // the types present, best first
            std::uint32_t iHovered = 0;
            mode iHoveredMode = mode::None;
            std::uint32_t iCursor = 0; // the core that Space would pick; zero until an arrow key is used
            POINT iPosition = {};
            bool iTracking = false;
            launch_result iStatus; // of the last drop
        };
    }

    selection load_selection(const topology& aTopology)
    {
        auto const read = [](const wchar_t* aName, DWORD aDefault)
        {
            DWORD value = aDefault;
            DWORD size = sizeof(value);
            return RegGetValueW(HKEY_CURRENT_USER, SettingsKey, aName, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : aDefault;
        };
        auto const count = static_cast<DWORD>(aTopology.cores.size());
        selection result;
        result.range = std::clamp<DWORD>(read(L"Cores", count), 1, count);
        result.allThreads = read(L"AllThreads", 0) != 0;
        std::uint64_t picked = 0;
        DWORD size = sizeof(picked);
        if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"Picked", RRF_RT_REG_QWORD, nullptr, &picked, &size) == ERROR_SUCCESS)
            result.picked = count >= 64 ? picked : picked & ((1ull << count) - 1ull); // in case the CPU has changed
        result.individual = result.picked != 0 && read(L"Individual", 0) != 0;
        return result;
    }

    int run_window(const topology& aTopology)
    {
        Gdiplus::GdiplusStartupInput const input;
        ULONG_PTR token = 0;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
            return 1;

        window mainWindow{ aTopology };
        MSG message = {};
        if (mainWindow.create())
        {
            while (GetMessageW(&message, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        Gdiplus::GdiplusShutdown(token);
        return static_cast<int>(message.wParam);
    }
}
