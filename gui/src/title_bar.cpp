#include "title_bar.hpp"

#include "icons.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"

#include <windowsx.h>

#include <math.h>

#define APP_TITLE "\xE9\x81\x93\xE5\x85\xB7\xE7\xAE\xB1" // dougubako, "toolbox"
constexpr float BUTTON_WIDTH = 46.0f;                    // Windows' own size
constexpr float GLYPH_SIZE = 10.0f;
constexpr float RESTORE_SHIFT = 0.4f;
constexpr float RESIZE_BAND = 4.0f; // at the very top, where the title bar used to resize
constexpr int MIN_WIDTH = 1060;     // the toolbar on one line
constexpr int MIN_HEIGHT = 560;
constexpr ImU32 CLOSE_HOVER = IM_COL32(0xC4, 0x2B, 0x1C, 255);
constexpr ImU32 BUTTON_HOVER = IM_COL32(255, 255, 255, 30);

// Where things were in the last frame, for hit tests.
static float row_height;
static float menus_end;
static float buttons_start;
static float button_width;
static WPARAM hovered_button; // HTMINBUTTON, HTMAXBUTTON, HTCLOSE or 0
static WPARAM pressed_button;

static bool is_window_button(WPARAM hit)
{
    return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE;
}

static void press_window_button(HWND hwnd, WPARAM hit)
{
    if (hit == HTMINBUTTON)
    {
        ShowWindow(hwnd, SW_MINIMIZE);
    }
    else if (hit == HTMAXBUTTON)
    {
        ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    }
    else
    {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
}

// The client area covers the title bar; the other borders stay, since they resize. Maximized,
// the frame hangs off the screen, so the top moves down by its thickness.
static LRESULT client_area(HWND hwnd, WPARAM wparam, LPARAM lparam)
{
    if (!wparam)
    {
        return DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    }
    NCCALCSIZE_PARAMS* parameters = (NCCALCSIZE_PARAMS*)lparam;
    LONG top = parameters->rgrc[0].top;
    LRESULT result = DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    if (result != 0)
    {
        return result;
    }
    parameters->rgrc[0].top = top;
    if (IsZoomed(hwnd))
    {
        UINT dpi = GetDpiForWindow(hwnd);
        parameters->rgrc[0].top += GetSystemMetricsForDpi(SM_CYFRAME, dpi) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    }
    return 0;
}

static LRESULT hit_test(HWND hwnd, LPARAM lparam)
{
    LRESULT hit = DefWindowProcW(hwnd, WM_NCHITTEST, 0, lparam);
    if (hit != HTCLIENT)
    {
        return hit;
    }
    POINT point = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
    ScreenToClient(hwnd, &point);
    float x = (float)point.x;
    if ((float)point.y >= row_height)
    {
        return HTCLIENT;
    }
    if (!IsZoomed(hwnd) && (float)point.y < ui_px(RESIZE_BAND))
    {
        return HTTOP;
    }
    if (x >= buttons_start)
    {
        int index = (int)((x - buttons_start) / button_width);
        return index <= 0 ? HTMINBUTTON : index == 1 ? HTMAXBUTTON : HTCLOSE;
    }
    return x < row_height || x >= menus_end ? HTCAPTION : HTCLIENT;
}

bool title_bar_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, LRESULT* result)
{
    *result = 0;
    switch (msg)
    {
        case WM_NCCALCSIZE:
            *result = client_area(hwnd, wparam, lparam);
            return true;

        case WM_NCHITTEST:
            *result = hit_test(hwnd, lparam);
            return true;

        case WM_GETMINMAXINFO:
        {
            UINT dpi = GetDpiForWindow(hwnd);
            MINMAXINFO* info = (MINMAXINFO*)lparam;
            info->ptMinTrackSize.x = MulDiv(MIN_WIDTH, (int)dpi, USER_DEFAULT_SCREEN_DPI);
            info->ptMinTrackSize.y = MulDiv(MIN_HEIGHT, (int)dpi, USER_DEFAULT_SCREEN_DPI);
            return true;
        }

        // Left to Windows, the buttons would get its old-style ones drawn over them.
        case WM_NCMOUSEMOVE:
        {
            hovered_button = is_window_button(wparam) ? wparam : 0;
            if (pressed_button != hovered_button)
            {
                pressed_button = 0;
            }
            TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&track);
            return false;
        }

        case WM_NCMOUSELEAVE:
        case WM_MOUSEMOVE:
            hovered_button = 0;
            pressed_button = 0;
            return false;

        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (!is_window_button(wparam))
            {
                return false;
            }
            pressed_button = wparam;
            return true;

        case WM_NCLBUTTONUP:
            if (!is_window_button(wparam))
            {
                return false;
            }
            if (pressed_button == wparam)
            {
                press_window_button(hwnd, wparam);
            }
            pressed_button = 0;
            return true;
    }
    return false;
}

void title_bar_begin(void)
{
    float size = ImGui::GetFrameHeight();
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImVec2 glyph = ImGui::CalcTextSize(ICON_TOOLBOX);
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(at.x + (size - glyph.x) / 2.0f, at.y + (size - glyph.y) / 2.0f),
        theme_colors().accent, ICON_TOOLBOX);
    ImGui::Dummy(ImVec2(size, size));
}

// Thin line glyphs like Windows' own: a dash, a square (two when maximized), an X.
static void draw_glyph(ImDrawList* draw, WPARAM button, ImVec2 center, bool maximized)
{
    ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    float half = ui_px(GLYPH_SIZE) / 2.0f;
    float thickness = fmaxf(1.0f, ui_px(1.0f));
    float x = floorf(center.x) + 0.5f;
    float y = floorf(center.y) + 0.5f;
    if (button == HTMINBUTTON)
    {
        draw->AddLine(ImVec2(x - half, y), ImVec2(x + half, y), color, thickness);
        return;
    }
    if (button == HTCLOSE)
    {
        draw->AddLine(ImVec2(x - half, y - half), ImVec2(x + half, y + half), color, thickness);
        draw->AddLine(ImVec2(x - half, y + half), ImVec2(x + half, y - half), color, thickness);
        return;
    }
    float shift = maximized ? half * RESTORE_SHIFT : 0.0f;
    draw->AddRect(ImVec2(x - half, y - half + shift), ImVec2(x + half - shift, y + half), color,
                  0.0f, 0, thickness);
    if (maximized)
    {
        draw->AddLine(ImVec2(x - half + shift, y - half), ImVec2(x + half, y - half), color,
                      thickness);
        draw->AddLine(ImVec2(x + half, y - half), ImVec2(x + half, y + half - shift), color,
                      thickness);
    }
}

void title_bar_end(HWND hwnd)
{
    ImVec2 window = ImGui::GetWindowPos();
    float width = ImGui::GetWindowWidth();
    menus_end = ImGui::GetCursorScreenPos().x - window.x;
    row_height = ImGui::GetFrameHeight();
    button_width = ui_px(BUTTON_WIDTH);
    buttons_start = width - 3.0f * button_width;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImVec2 size = ImGui::CalcTextSize(APP_TITLE);
    draw->AddText(
        ImVec2(window.x + (width - size.x) / 2.0f, window.y + (row_height - size.y) / 2.0f),
        theme_colors().accent, APP_TITLE);

    const WPARAM buttons[3] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };
    draw->PushClipRect(window, ImVec2(window.x + width, window.y + row_height), false);
    for (int i = 0; i < 3; i++)
    {
        ImVec2 low(window.x + buttons_start + (float)i * button_width, window.y);
        ImVec2 high(low.x + button_width, low.y + row_height);
        if (hovered_button == buttons[i])
        {
            draw->AddRectFilled(low, high, buttons[i] == HTCLOSE ? CLOSE_HOVER : BUTTON_HOVER);
        }
        draw_glyph(draw, buttons[i], ImVec2((low.x + high.x) / 2.0f, (low.y + high.y) / 2.0f),
                   IsZoomed(hwnd) != 0);
    }
    draw->PopClipRect();
}
