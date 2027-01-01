// station.exe: a one-job operator station, to try the library the way an app uses it.
//
//   station.exe [--config <station.ini>]
//   --enable <ms>, --clear <ms>      press that button after this long (for checking the UI)
//   --screenshot <out.bmp> [--delay <ms>]
//                                    save the window after the delay and quit
//
// One thread. Each pass takes the window's messages, gives the station one tick, and draws only
// if something changed.
#include "log.hpp"
#include "screenshot.hpp"
#include "station.hpp"
#include "utf8.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <windows.h>
#include <d3d11.h>
#include <shellapi.h>

#include <cstdio>
#include <cstdlib>
#include <string>

constexpr int WINDOW_WIDTH = 1280;
constexpr int WINDOW_HEIGHT = 800;
constexpr const wchar_t* WINDOW_CLASS = L"RoyalPizza.Station";
constexpr DWORD PASS_MS = 10;
constexpr UINT_PTR DRAG_TIMER = 1;
constexpr int FRAMES_AFTER_CHANGE = 3; // Dear ImGui takes a frame or two to settle
constexpr UINT SWAP_CHAIN_BUFFERS = 2;
constexpr int DEFAULT_SCREENSHOT_DELAY_MS = 2000;
constexpr const char* FONT_FILE = "segoeui.ttf";

// Sizes at 100%.
constexpr float BASE_FONT = 20.0f;
constexpr float PROBLEM_FONT = 26.0f;
constexpr float TITLE_FONT = 34.0f;
constexpr float MESSAGE_FONT = 64.0f;
constexpr float NUMBER_FONT = 260.0f;
constexpr float BUTTON_FONT = 32.0f;
constexpr float CLEAR_FONT = 56.0f;
constexpr float MARGIN = 28.0f;
constexpr float TOP_HEIGHT = 110.0f;
constexpr float STATUS_HEIGHT = 48.0f;
constexpr float ENABLE_WIDTH = 220.0f;
constexpr float ENABLE_HEIGHT = 70.0f;
constexpr float CLEAR_WIDTH = 520.0f;
constexpr float CLEAR_HEIGHT = 130.0f;
constexpr float ROUNDING = 8.0f;
constexpr float STATUS_DOT = 7.0f;

// Matsuri (dev-standards themes/matsuri.md).
constexpr ImU32 COLOR_TITLE_BAR = IM_COL32(0x16, 0x1A, 0x2B, 255);
constexpr ImU32 COLOR_NAVY = IM_COL32(0x1E, 0x22, 0x35, 255);
constexpr ImU32 COLOR_FRAME = IM_COL32(0x32, 0x38, 0x56, 255);
constexpr ImU32 COLOR_FRAME_HOVER = IM_COL32(0x3D, 0x44, 0x66, 255);
constexpr ImU32 COLOR_TEXT = IM_COL32(0xF6, 0xEE, 0xDF, 255);
constexpr ImU32 COLOR_TEXT_DISABLED = IM_COL32(0x8D, 0x93, 0xB0, 255);
constexpr ImU32 COLOR_ACCENT = IM_COL32(0xFF, 0x5A, 0x3C, 255);
constexpr ImU32 COLOR_WARNING = IM_COL32(0xFF, 0xB6, 0x27, 255);
constexpr ImU32 COLOR_OK = IM_COL32(0x6B, 0xD6, 0x8A, 255);
constexpr ImU32 COLOR_OK_HOVER = IM_COL32(0x8A, 0xE4, 0xA4, 255);

struct Gui
{
    HWND hwnd = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap_chain = nullptr;
    ID3D11RenderTargetView* render_target = nullptr;
    UINT resize_width = 0;
    UINT resize_height = 0;
    float scale = 1.0f;
    int frames_to_draw = FRAMES_AFTER_CHANGE;
    bool quit = false;

    std::string config_path;
    StationView view;
    int64_t enable_at_ms = 0;
    int64_t clear_at_ms = 0;
    int64_t screenshot_at_ms = 0;
    std::string screenshot_path;
};

static Gui gui;
static Station station;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static std::string exe_folder();
static void read_command_line();
static bool create_device();
static void destroy_device();
static void recreate_device();
static void create_render_target();
static void setup_imgui();
static void set_scale(float scale);
static void tick();
static void run_frame();
static void draw_top(ImVec2 size);
static void draw_middle(ImVec2 size);
static void draw_clear(ImVec2 size);
static void draw_status(ImVec2 size);
static void draw_centered(const char* text, float font_size, ImU32 color, float y, float width);

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::string folder = exe_folder();
    log_open_file((folder + "station.log").c_str());
    gui.config_path = folder + "station.ini";
    read_command_line();

    StationConfig config;
    if (!station_config_load(gui.config_path, config))
    {
        std::wstring text = utf8_to_wide(("Can't use " + gui.config_path +
                                          ".\nThe reason is in station.log.").c_str());
        MessageBoxW(nullptr, text.c_str(), L"Station", MB_ICONERROR);
        return 1;
    }

    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&window_class);
    float scale = (float)GetDpiForSystem() / (float)USER_DEFAULT_SCREEN_DPI;
    gui.hwnd = CreateWindowW(WINDOW_CLASS, L"Station", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, (int)((float)WINDOW_WIDTH * scale),
                             (int)((float)WINDOW_HEIGHT * scale), nullptr, nullptr, instance,
                             nullptr);
    if (gui.hwnd == nullptr || !create_device())
    {
        log_error("can't create the window or the Direct3D 11 device");
        return 1;
    }
    setup_imgui();
    set_scale((float)GetDpiForWindow(gui.hwnd) / (float)USER_DEFAULT_SCREEN_DPI);
    ShowWindow(gui.hwnd, show);

    station_init(station, config);
    while (!gui.quit)
    {
        MsgWaitForMultipleObjectsEx(0, nullptr, PASS_MS, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            gui.frames_to_draw = FRAMES_AFTER_CHANGE;
            gui.quit = gui.quit || msg.message == WM_QUIT;
        }
        tick();
        if (gui.frames_to_draw > 0 && !IsIconic(gui.hwnd) && !gui.quit)
        {
            gui.frames_to_draw--;
            run_frame();
        }
    }

    ShowWindow(gui.hwnd, SW_HIDE); // saying goodbye to the PLC can take a moment
    station_close(station);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(gui.hwnd);
    UnregisterClassW(WINDOW_CLASS, instance);
    return 0;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
    {
        return 1;
    }

    switch (msg)
    {
        // While the window is dragged or its menu is open, Windows runs its own loop and ours
        // stands still. The heartbeat must not.
        case WM_ENTERSIZEMOVE:
        case WM_ENTERMENULOOP:
            SetTimer(hwnd, DRAG_TIMER, PASS_MS, nullptr);
            break;

        case WM_EXITSIZEMOVE:
        case WM_EXITMENULOOP:
            KillTimer(hwnd, DRAG_TIMER);
            break;

        case WM_TIMER:
            if (wparam == DRAG_TIMER)
            {
                tick();
                return 0;
            }
            break;

        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED)
            {
                gui.resize_width = LOWORD(lparam);
                gui.resize_height = HIWORD(lparam);
            }
            return 0;

        case WM_DPICHANGED:
        {
            const RECT* suggested = (const RECT*)lparam;
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            set_scale((float)HIWORD(wparam) / (float)USER_DEFAULT_SCREEN_DPI);
            return 0;
        }

        case WM_CLOSE: // the window goes after the PLC has been told
            gui.quit = true;
            return 0;

        case WM_ENDSESSION:
            if (wparam)
            {
                station_close(station);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static std::string exe_folder()
{
    wchar_t path[MAX_PATH_CHARS];
    GetModuleFileNameW(nullptr, path, MAX_PATH_CHARS);
    std::string text = utf8_from_wide(path);
    return text.substr(0, text.find_last_of('\\') + 1);
}

static void read_command_line()
{
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (arguments == nullptr)
    {
        return;
    }
    int64_t now_ms = plc_monotonic_ms();
    int delay_ms = DEFAULT_SCREENSHOT_DELAY_MS;
    for (int i = 1; i + 1 < count; i += 2)
    {
        std::string option = utf8_from_wide(arguments[i]);
        std::string value = utf8_from_wide(arguments[i + 1]);
        if (option == "--config")
        {
            gui.config_path = value;
        }
        else if (option == "--enable")
        {
            gui.enable_at_ms = now_ms + atoi(value.c_str());
        }
        else if (option == "--clear")
        {
            gui.clear_at_ms = now_ms + atoi(value.c_str());
        }
        else if (option == "--screenshot")
        {
            gui.screenshot_path = value;
        }
        else if (option == "--delay")
        {
            delay_ms = atoi(value.c_str());
        }
        else
        {
            log_error("unknown option %s", option.c_str());
        }
    }
    gui.screenshot_at_ms = now_ms + delay_ms;
    LocalFree(arguments);
}

static bool create_device()
{
    DXGI_SWAP_CHAIN_DESC description = {};
    description.BufferCount = SWAP_CHAIN_BUFFERS;
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = gui.hwnd;
    description.SampleDesc.Count = 1;
    description.Windowed = TRUE;
    description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    // No usable GPU is common on plant PCs: then Windows' software rasterizer.
    const D3D_DRIVER_TYPE drivers[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    for (D3D_DRIVER_TYPE driver : drivers)
    {
        D3D_FEATURE_LEVEL level;
        if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(
                nullptr, driver, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &description,
                &gui.swap_chain, &gui.device, &level, &gui.context)))
        {
            create_render_target();
            return true;
        }
    }
    return false;
}

static void destroy_device()
{
    if (gui.render_target != nullptr)
    {
        gui.render_target->Release();
        gui.render_target = nullptr;
    }
    if (gui.swap_chain != nullptr)
    {
        gui.swap_chain->Release();
        gui.swap_chain = nullptr;
    }
    if (gui.context != nullptr)
    {
        gui.context->Release();
        gui.context = nullptr;
    }
    if (gui.device != nullptr)
    {
        gui.device->Release();
        gui.device = nullptr;
    }
}

// The graphics driver was updated or reset. A station runs for weeks, so it has to survive that.
static void recreate_device()
{
    log_error("the graphics device was lost; making a new one");
    ImGui_ImplDX11_Shutdown();
    destroy_device();
    if (!create_device())
    {
        log_error("can't make a new graphics device");
        gui.quit = true;
    }
    if (gui.device != nullptr)
    {
        ImGui_ImplDX11_Init(gui.device, gui.context);
    }
    gui.frames_to_draw = FRAMES_AFTER_CHANGE;
}

static void create_render_target()
{
    ID3D11Texture2D* back_buffer = nullptr;
    if (SUCCEEDED(gui.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
    {
        gui.device->CreateRenderTargetView(back_buffer, nullptr, &gui.render_target);
        back_buffer->Release();
    }
}

static void setup_imgui()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    wchar_t windows_folder[MAX_PATH];
    GetWindowsDirectoryW(windows_folder, MAX_PATH);
    std::string font = utf8_from_wide(windows_folder) + "\\Fonts\\" + FONT_FILE;
    if (GetFileAttributesW(utf8_to_wide(font.c_str()).c_str()) == INVALID_FILE_ATTRIBUTES ||
        io.Fonts->AddFontFromFileTTF(font.c_str()) == nullptr)
    {
        io.Fonts->AddFontDefault();
    }
    ImGui_ImplWin32_Init(gui.hwnd);
    ImGui_ImplDX11_Init(gui.device, gui.context);
}

static void set_scale(float scale)
{
    gui.scale = scale;
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    style.FrameRounding = ROUNDING * scale;
    style.WindowBorderSize = 0.0f;
    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FontSizeBase = BASE_FONT;
    style.FontScaleDpi = scale;
    style.DisabledAlpha = 1.0f; // disabled buttons get their own colours
    style.Colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(COLOR_NAVY);
    style.Colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(COLOR_TEXT);
    gui.frames_to_draw = FRAMES_AFTER_CHANGE;
}

static void tick()
{
    int64_t now_ms = plc_monotonic_ms();
    if (gui.enable_at_ms != 0 && now_ms >= gui.enable_at_ms)
    {
        gui.enable_at_ms = 0;
        station_press_enable(station, !gui.view.enabled);
    }
    if (gui.clear_at_ms != 0 && now_ms >= gui.clear_at_ms)
    {
        gui.clear_at_ms = 0;
        station_press_clear(station);
    }

    station_tick(station);
    StationView view = station_view(station);
    if (!station_view_same(view, gui.view))
    {
        gui.view = view;
        gui.frames_to_draw = FRAMES_AFTER_CHANGE;
    }
    if (!gui.screenshot_path.empty() && now_ms >= gui.screenshot_at_ms)
    {
        gui.frames_to_draw = FRAMES_AFTER_CHANGE;
    }
}

static void run_frame()
{
    if (gui.resize_width != 0 && gui.resize_height != 0)
    {
        if (gui.render_target != nullptr)
        {
            gui.render_target->Release();
            gui.render_target = nullptr;
        }
        gui.swap_chain->ResizeBuffers(0, gui.resize_width, gui.resize_height, DXGI_FORMAT_UNKNOWN,
                                      0);
        gui.resize_width = 0;
        gui.resize_height = 0;
        create_render_target();
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("station", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    draw_top(size);
    draw_middle(size);
    draw_clear(size);
    draw_status(size);
    ImGui::End();
    ImGui::Render();

    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    gui.context->OMSetRenderTargets(1, &gui.render_target, nullptr);
    gui.context->ClearRenderTargetView(gui.render_target, black);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    if (!gui.screenshot_path.empty() && plc_monotonic_ms() >= gui.screenshot_at_ms)
    {
        screenshot_save(gui.device, gui.context, gui.swap_chain, gui.screenshot_path.c_str());
        gui.quit = true;
    }
    HRESULT result = gui.swap_chain->Present(1, 0);
    if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET)
    {
        recreate_device();
    }
}

static bool big_button(const char* label, ImVec2 position, ImVec2 size, float font_size,
                       ImU32 color, ImU32 hover, ImU32 text, bool on)
{
    ImGui::PushStyleColor(ImGuiCol_Button, color);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? hover : color);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, color);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushFont(nullptr, font_size);
    ImGui::SetCursorPos(position);
    ImGui::BeginDisabled(!on);
    bool pressed = ImGui::Button(label, size);
    ImGui::EndDisabled();
    ImGui::PopFont();
    ImGui::PopStyleColor(4);
    return pressed;
}

static void draw_top(ImVec2 size)
{
    float s = gui.scale;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(size.x, TOP_HEIGHT * s),
                                              COLOR_TITLE_BAR);
    ImGui::PushFont(nullptr, TITLE_FONT);
    ImGui::SetCursorPos(ImVec2(MARGIN * s, (TOP_HEIGHT * s - ImGui::GetTextLineHeight()) / 2.0f));
    ImGui::TextUnformatted(station.config.tag.c_str());

    const char* operator_text = gui.view.enabled ? "Enabled" : "Disabled";
    float button_x = size.x - (MARGIN + ENABLE_WIDTH) * s;
    float text_width = ImGui::CalcTextSize(operator_text).x;
    ImGui::SetCursorPos(ImVec2(button_x - text_width - MARGIN * s,
                               (TOP_HEIGHT * s - ImGui::GetTextLineHeight()) / 2.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, gui.view.enabled ? COLOR_OK : COLOR_TEXT_DISABLED);
    ImGui::TextUnformatted(operator_text);
    ImGui::PopStyleColor();
    ImGui::PopFont();

    ImVec2 position(button_x, (TOP_HEIGHT - ENABLE_HEIGHT) / 2.0f * s);
    ImVec2 button_size(ENABLE_WIDTH * s, ENABLE_HEIGHT * s);
    const char* label = gui.view.enabled ? "Disable" : "Enable";
    if (big_button(label, position, button_size, BUTTON_FONT, COLOR_FRAME, COLOR_FRAME_HOVER,
                   COLOR_TEXT, true))
    {
        station_press_enable(station, !gui.view.enabled);
    }
}

static void draw_middle(ImVec2 size)
{
    float s = gui.scale;
    float top = TOP_HEIGHT * s;
    float bottom = size.y - (STATUS_HEIGHT + CLEAR_HEIGHT + 2.0f * MARGIN) * s;
    float middle = (top + bottom) / 2.0f;
    switch (gui.view.screen)
    {
        case StationScreen::NOT_CONNECTED:
            draw_centered("Not connected to the PLC", MESSAGE_FONT, COLOR_ACCENT, middle, size.x);
            break;

        case StationScreen::BAD_TAG:
            draw_centered("Can't read the tags", MESSAGE_FONT, COLOR_ACCENT, middle, size.x);
            break;

        case StationScreen::NOTHING:
            draw_centered("Station disabled", MESSAGE_FONT, COLOR_TEXT_DISABLED, middle, size.x);
            break;

        case StationScreen::WAITING:
            draw_centered("Waiting on data", MESSAGE_FONT, COLOR_TEXT, middle, size.x);
            break;

        case StationScreen::NUMBER:
        {
            char number[16];
            snprintf(number, sizeof(number), "%d", gui.view.number);
            draw_centered(number, NUMBER_FONT,
                          gui.view.enabled ? COLOR_TEXT : COLOR_TEXT_DISABLED, middle, size.x);
            break;
        }
    }
    if (!gui.view.problem.empty())
    {
        float y = bottom + MARGIN / 2.0f * s;
        draw_centered(gui.view.problem.c_str(), PROBLEM_FONT, COLOR_WARNING, y, size.x);
    }
}

static void draw_clear(ImVec2 size)
{
    if (gui.view.screen != StationScreen::NUMBER || !gui.view.enabled)
    {
        return;
    }
    float s = gui.scale;
    ImVec2 position((size.x - CLEAR_WIDTH * s) / 2.0f,
                    size.y - (STATUS_HEIGHT + MARGIN + CLEAR_HEIGHT) * s);
    ImVec2 button_size(CLEAR_WIDTH * s, CLEAR_HEIGHT * s);
    bool on = gui.view.can_clear;
    if (big_button(gui.view.clearing ? "Clearing..." : "Clear", position, button_size, CLEAR_FONT,
                   on ? COLOR_OK : COLOR_FRAME, COLOR_OK_HOVER,
                   on ? COLOR_NAVY : COLOR_TEXT_DISABLED, on))
    {
        station_press_clear(station);
    }
}

static void draw_status(ImVec2 size)
{
    float s = gui.scale;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    float top = size.y - STATUS_HEIGHT * s;
    draw->AddRectFilled(ImVec2(0.0f, top), size, COLOR_TITLE_BAR);

    bool connected = gui.view.screen != StationScreen::NOT_CONNECTED;
    std::string connection = connected ? "Connected to " + station.config.address
                                       : "Looking for " + station.config.address;
    const char* beat = gui.view.beating ? "Heartbeat running" : "No heartbeat";
    const char* texts[] = { connection.c_str(), beat };
    const bool good[] = { connected, gui.view.beating };
    float x = MARGIN * s;
    float middle = top + STATUS_HEIGHT * s / 2.0f;
    for (int i = 0; i < 2; i++)
    {
        draw->AddCircleFilled(ImVec2(x + STATUS_DOT * s, middle), STATUS_DOT * s,
                              good[i] ? COLOR_OK : COLOR_ACCENT);
        x += 3.0f * STATUS_DOT * s;
        draw->AddText(ImVec2(x, middle - ImGui::GetTextLineHeight() / 2.0f), COLOR_TEXT,
                      texts[i]);
        x += ImGui::CalcTextSize(texts[i]).x + 2.0f * MARGIN * s;
    }
}

// Shrinks the text if the window is too narrow for it.
static void draw_centered(const char* text, float font_size, ImU32 color, float y, float width)
{
    float room = width - 2.0f * MARGIN * gui.scale;
    ImGui::PushFont(nullptr, font_size);
    float text_width = ImGui::CalcTextSize(text).x;
    ImGui::PopFont();
    if (text_width > room)
    {
        font_size *= room / text_width;
    }
    ImGui::PushFont(nullptr, font_size);
    ImVec2 text_size = ImGui::CalcTextSize(text);
    ImVec2 position((width - text_size.x) / 2.0f, y - text_size.y / 2.0f);
    ImGui::GetWindowDrawList()->AddText(position, color, text);
    ImGui::PopFont();
}
