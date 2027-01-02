// enip-scan.exe: reads every EtherNet/IP device in devices.ini once when you press Refresh
// (identity, port counters, ring state, connection counters, rack modules), shows the results
// and saves them as CSV under snapshots\ next to the exe.
//
//   enip-scan.exe [--devices <file>] [--refresh]
//   --devices    the device list (default: devices.ini next to the exe)
//   --refresh    start a refresh straight away
//   --sort <column> [--descending]
//                sort the --page table by that column (0 = Name), as a header click would
//   --test-click <x> <y> <left|right|hover> <ms>
//                a mouse click (or, for hover, only a move) at window pixel x, y, ms after the
//                first results show (repeatable; for checking menus, buttons and tooltips)
//   --screenshot <out.bmp> [--page devices|ports|modules] [--delay <ms>]
//                save the window after the delay and quit (for checking the UI)
//   --test-web <port>
//                after a refresh, open Read Web Pages with every adapter selected and the fake
//                login (enip-scan-sim web) filled in, on that port
//   --test-soak <count> [--snapshots <folder>]
//                refresh count times back to back, showing a different page and opening
//                Details each time, and log memory, handles, threads and CPU after each; then
//                quit (stress testing). --snapshots saves the CSV files there instead
#include "enip.hpp"
#include "file.hpp"
#include "gui/details_view.hpp"
#include "gui/tables.hpp"
#include "gui/theme.hpp"
#include "gui/web_view.hpp"
#include "log.hpp"
#include "probe.hpp"
#include "report.hpp"
#include "scan.hpp"
#include "utf8.hpp"
#include "version.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h" // the menu bar's top offset

#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

constexpr int WINDOW_WIDTH = 1400;
constexpr int WINDOW_HEIGHT = 820;
constexpr float UI_FONT_SIZE = 17.0f;
constexpr const wchar_t* WINDOW_CLASS = L"RoyalPizza.EnipScan";
constexpr const wchar_t* APP_NAME = L"enip-scan";
constexpr const char* DEVICES_FILE_NAME = "devices.ini";
constexpr const char* LOG_FILE_NAME = "enip-scan.log";
constexpr const char* PREVIOUS_LOG_FILE_NAME = "enip-scan.previous.log";
constexpr const char* SNAPSHOTS_FOLDER_NAME = "snapshots\\";
constexpr UINT SCAN_PROGRESS_MESSAGE = WM_APP + 1;
constexpr UINT DETAILS_MESSAGE = WM_APP + 2;
constexpr UINT WEB_MESSAGE = WM_APP + 3;
constexpr int IDLE_FRAMES_BEFORE_WAIT = 3;
// After the last input, frames keep coming this long before the loop sleeps: ImGui's timed
// effects (the header tooltips' hover delay) count frames, and a sleeping loop draws none, so
// a tooltip would wait for the next mouse twitch.
constexpr ULONGLONG AWAKE_AFTER_INPUT_MS = 600;
constexpr UINT_PTR TEST_TIMER_FIRST = 100; // --test-real-sleep: one-shot wake-ups, one per event
constexpr UINT SWAP_CHAIN_BUFFERS = 2;
constexpr DWORD OCCLUDED_SLEEP_MS = 50;
constexpr int DEFAULT_SCREENSHOT_DELAY_MS = 3000;
constexpr int FIND_WAIT_MS = 2500;
constexpr size_t RANGE_BUFFER_SIZE = 128;
constexpr size_t FILTER_BUFFER_SIZE = 128;
constexpr const char* SEGOE_FONT = "segoeui.ttf";
constexpr int RESOURCE_APP_ICON = 1; // app.rc

// The title row, drawn by us over where Windows' title bar was (as Hanko does).
constexpr float WINDOW_BUTTON_WIDTH = 46.0f; // like Windows' caption buttons, at 100%
constexpr float TOP_RESIZE_BAND = 4.0f;      // pixels at the top that resize, at 100%
constexpr float TITLE_TOP_PADDING = 3.0f;    // above the menus, at 100%
constexpr float MIN_WINDOW_HEIGHT = 400.0f;  // at 100%
constexpr float WINDOW_GLYPH_SIZE = 10.0f;   // the window buttons' glyphs, at 100%
constexpr float WINDOW_RESTORE_SHIFT = 0.4f; // restore: offset of the back square, of half
constexpr ImU32 CLOSE_BUTTON_HOVER = IM_COL32(196, 43, 28, 255);
constexpr ImU32 WINDOW_BUTTON_HOVER = IM_COL32(255, 255, 255, 30);

// The logo (same geometry as tools/make_icon.py, which draws the exe's icon): a teal ring of
// six cream nodes, one vermilion (the fault the tool finds). Sizes are of the logo's box.
constexpr float LOGO_RING_RADIUS = 0.30f;
constexpr float LOGO_RING_WIDTH = 0.075f;
constexpr float LOGO_NODE_RADIUS = 0.095f;
constexpr int LOGO_NODE_COUNT = 6;
constexpr int LOGO_FAULT_NODE = 1; // clockwise from the top
constexpr ImU32 LOGO_RING = IM_COL32(0x35, 0xC9, 0xC9, 255);
constexpr ImU32 LOGO_NODE = IM_COL32(0xF6, 0xEE, 0xDF, 255);
constexpr ImU32 LOGO_FAULT = IM_COL32(0xFF, 0x5A, 0x3C, 255);
constexpr float LOGO_PI = 3.14159265f;

enum class Page
{
    DEVICES,
    PORTS,
    MODULES,
};

// A scripted click (--test-click).
struct TestClick
{
    float x = 0.0f;
    float y = 0.0f;
    int button = 0; // ImGuiMouseButton
    bool hover_only = false;
    ULONGLONG after_ms = 0;
    int step = 0; // 0 move there, 1 press, 2 release: a real mouse is over an item before it
                  // presses, and ImGui only presses what was hovered the frame before
    bool done = false;
};

// One Find devices result.
struct FoundDevice
{
    EnipIdentity identity;
    bool in_list = false;
    bool selected = false;
};

// The window, the GPU, the device list, the refresh and the UI state. One window per process.
struct Gui
{
    HWND hwnd = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap_chain = nullptr;
    ID3D11RenderTargetView* render_target = nullptr;
    bool occluded = false;
    UINT resize_width = 0;
    UINT resize_height = 0;
    float dpi_scale = 1.0f;
    float new_dpi_scale = 0.0f;
    int idle_frames = 0;
    ULONGLONG last_input = 0; // tick of the last mouse or keyboard input
    bool test_real_sleep = false; // tests: sleep as in real use, even with test events pending
    bool test_timers_set = false;
    bool quit = false;
    HICON icon_big = nullptr;
    HICON icon_small = nullptr;

    // The title row in client pixels as of the last frame, for WM_NCHITTEST.
    float title_height = 0.0f;
    float title_menus_top = 0.0f;
    float title_menus_end = 0.0f;
    float title_buttons_start = 0.0f;
    float title_button_width = 0.0f;
    WPARAM hovered_button = 0;
    WPARAM pressed_button = 0;
    bool show_about = false;

    std::string app_folder; // the exe's folder: devices.ini, the log and snapshots live here
    std::string devices_path;
    DeviceList list;
    std::vector<std::string> list_errors;
    bool list_found = false;

    Scan scan;
    bool have_results = false;
    // The last finished refresh. It stays on screen while the next one reads, and the tables
    // keep their sort, scroll and column widths, so a refresh only changes the numbers.
    std::vector<DeviceReport> results;
    std::vector<const DeviceReport*> shown; // into results, in device-list order
    bool open_reset_all = false;
    bool open_reset_connections = false;
    std::string reset_connections_ip; // the device the window asks about
    bool reset_connections = false;   // confirmed: the next refresh resets it
    DetailsView details;
    WebView web;
    std::string saved_folder;
    std::string status;
    bool status_is_error = false;

    Page page = Page::DEVICES;
    bool select_page = true;
    TableFilter filter;
    char filter_text[FILTER_BUFFER_SIZE] = {};

    bool open_find = false;
    char find_range[RANGE_BUFFER_SIZE] = {};
    std::vector<FoundDevice> found;
    std::string find_status;

    bool refresh_at_start = false;
    int test_web_port = 0; // --test-web
    std::vector<TestClick> test_clicks;
    ULONGLONG results_at = 0; // when the first results showed, for test clicks
    std::string screenshot_path;
    ULONGLONG screenshot_at = 0;
    int soak_count = 0; // --test-soak: refreshes left to start
    int soak_done = 0;
    bool soak_next = false;
    std::string snapshots_folder; // where the CSV files go (snapshots\ next to the exe)
};

static Gui gui;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static bool read_command_line();
static bool create_device();
static void destroy_device();
static void create_render_target();
static void destroy_render_target();
static void setup_imgui();
static ImFont* add_font_file(const char* name, bool merge, const ImWchar* ranges);
static void load_devices();
static void start_refresh(const std::vector<std::string>& reset_ips);
static void adapter_ips(std::vector<std::string>& out);
static void draw_reset_all_window();
static void draw_reset_connections_window();
static void on_scan_progress();
static void collect_shown();
static void soak_step();
static void log_process_use(const char* when);
static void run_frame();
static void draw_menu();
static void draw_logo(ImDrawList* draw, ImVec2 center, float size);
static void draw_title();
static void draw_window_buttons();
static void draw_about();
static bool is_window_button(WPARAM hit);
static void press_window_button(WPARAM hit);
static LRESULT calculate_client_area(HWND hwnd, WPARAM wparam, LPARAM lparam);
static LRESULT title_hit_test(HWND hwnd, LPARAM lparam);
static void set_window_icons(UINT dpi);
static void draw_toolbar();
static void draw_page_tabs();
static void draw_page();
static void draw_status_bar();
static void draw_find_window();
static void find_devices();
static void add_found_devices();
static void open_path(const std::string& path);
static void save_screenshot();
static bool write_bmp(const std::string& path, const uint8_t* pixels, int width, int height,
                      int pitch);
static std::wstring wide(const std::string& text);

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    gui.app_folder = file_executable_folder();
    log_open_file(gui.app_folder + LOG_FILE_NAME, gui.app_folder + PREVIOUS_LOG_FILE_NAME);
    log_info("enip-scan %s starting", VERSION_TEXT);
    gui.devices_path = gui.app_folder + DEVICES_FILE_NAME;
    gui.snapshots_folder = gui.app_folder + SNAPSHOTS_FOLDER_NAME;
    if (!read_command_line())
    {
        return 1;
    }

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        log_error("can't start Winsock");
        return 1;
    }

    float dpi_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(RESOURCE_APP_ICON));
    window_class.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&window_class);
    gui.hwnd =
        CreateWindowW(WINDOW_CLASS, APP_NAME, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                      (int)(WINDOW_WIDTH * dpi_scale), (int)(WINDOW_HEIGHT * dpi_scale), nullptr,
                      nullptr, instance, nullptr);
    if (gui.hwnd == nullptr || !create_device())
    {
        log_error("can't create the window or the Direct3D 11 device");
        destroy_device();
        UnregisterClassW(WINDOW_CLASS, instance);
        WSACleanup();
        return 1;
    }
    set_window_icons(GetDpiForWindow(gui.hwnd));
    // The frame changes (WM_NCCALCSIZE drops the title bar): recalculated before showing.
    SetWindowPos(gui.hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(gui.hwnd, show);
    UpdateWindow(gui.hwnd);

    gui.dpi_scale = (float)GetDpiForWindow(gui.hwnd) / (float)USER_DEFAULT_SCREEN_DPI;
    setup_imgui();
    load_devices();
    if (gui.refresh_at_start)
    {
        start_refresh({});
    }

    // Main loop: messages, then a frame. Sleeps when nothing changes.
    while (!gui.quit)
    {
        // Pending test events keep the loop awake, unless --test-real-sleep: then it sleeps as in
        // real use and one-shot timers wake it for each event, like real input would.
        bool screenshot_waiting = !gui.screenshot_path.empty() && !gui.test_real_sleep;
        bool settling = GetTickCount64() - gui.last_input < AWAKE_AFTER_INPUT_MS;
        if (gui.idle_frames >= IDLE_FRAMES_BEFORE_WAIT && !screenshot_waiting && !settling)
        {
            WaitMessage();
        }

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            gui.idle_frames = 0;
            bool input = (msg.message >= WM_MOUSEFIRST && msg.message <= WM_MOUSELAST) ||
                         (msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST) ||
                         msg.message == WM_NCMOUSEMOVE || msg.message == WM_MOUSELEAVE;
            if (input)
            {
                gui.last_input = GetTickCount64();
            }
            if (msg.message == WM_QUIT)
            {
                gui.quit = true;
            }
        }
        if (gui.quit)
        {
            break;
        }
        if (IsIconic(gui.hwnd))
        {
            WaitMessage(); // nothing to draw until it is back
            continue;
        }
        if (gui.occluded && gui.swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
        {
            Sleep(OCCLUDED_SLEEP_MS);
            continue;
        }
        gui.occluded = false;

        if (gui.resize_width != 0 && gui.resize_height != 0)
        {
            destroy_render_target();
            gui.swap_chain->ResizeBuffers(0, gui.resize_width, gui.resize_height,
                                          DXGI_FORMAT_UNKNOWN, 0);
            gui.resize_width = 0;
            gui.resize_height = 0;
            create_render_target();
        }
        if (gui.new_dpi_scale > 0.0f)
        {
            theme_apply(gui.new_dpi_scale);
            gui.dpi_scale = gui.new_dpi_scale;
            gui.new_dpi_scale = 0.0f;
        }

        run_frame();
        gui.idle_frames++;
    }

    scan_wait(gui.scan);
    details_view_shutdown(gui.details);
    web_view_shutdown(gui.web);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(gui.hwnd);
    UnregisterClassW(WINDOW_CLASS, instance);
    if (gui.icon_big != nullptr)
    {
        DestroyIcon(gui.icon_big);
    }
    if (gui.icon_small != nullptr)
    {
        DestroyIcon(gui.icon_small);
    }
    WSACleanup();
    log_info("exiting");
    log_close_file();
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
        case WM_NCCALCSIZE:
            return calculate_client_area(hwnd, wparam, lparam);

        case WM_NCHITTEST:
            return title_hit_test(hwnd, lparam);

        // The window buttons' mouse messages are non-client ones: hover and click are handled
        // here (left to DefWindowProc, it would draw old-style buttons over ours).
        case WM_NCMOUSEMOVE:
        {
            gui.hovered_button = is_window_button(wparam) ? wparam : 0;
            if (gui.pressed_button != gui.hovered_button)
            {
                gui.pressed_button = 0;
            }
            TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&track);
            break;
        }

        case WM_NCMOUSELEAVE:
        case WM_MOUSEMOVE:
            gui.hovered_button = 0;
            gui.pressed_button = 0;
            break;

        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (is_window_button(wparam))
            {
                gui.pressed_button = wparam;
                return 0;
            }
            break;

        case WM_NCLBUTTONUP:
            if (is_window_button(wparam))
            {
                if (gui.pressed_button == wparam)
                {
                    press_window_button(wparam);
                }
                gui.pressed_button = 0;
                return 0;
            }
            break;

        case WM_GETMINMAXINFO:
        {
            // Wide enough for the menus and the window buttons side by side.
            MINMAXINFO* info = (MINMAXINFO*)lparam;
            RECT frame = { 0, 0, 0, 0 };
            AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(hwnd));
            LONG width = (LONG)(gui.title_menus_end + 3.0f * gui.title_button_width) +
                         (frame.right - frame.left);
            LONG height = (LONG)(MIN_WINDOW_HEIGHT * gui.dpi_scale);
            info->ptMinTrackSize.x = std::max(info->ptMinTrackSize.x, width);
            info->ptMinTrackSize.y = std::max(info->ptMinTrackSize.y, height);
            return 0;
        }

        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED)
            {
                gui.resize_width = LOWORD(lparam);
                gui.resize_height = HIWORD(lparam);
            }
            return 0;

        case WM_DPICHANGED:
        {
            // Moved to a monitor with another scale: take Windows' suggested size, rescale.
            const RECT* suggested = (const RECT*)lparam;
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            gui.new_dpi_scale = (float)HIWORD(wparam) / (float)USER_DEFAULT_SCREEN_DPI;
            // Until the next frame lays the title row out again, hit tests use it rescaled.
            float ratio = gui.new_dpi_scale / gui.dpi_scale;
            gui.title_height *= ratio;
            gui.title_menus_top *= ratio;
            gui.title_menus_end *= ratio;
            gui.title_button_width *= ratio;
            gui.title_buttons_start =
                (float)(suggested->right - suggested->left) - 3.0f * gui.title_button_width;
            set_window_icons(HIWORD(wparam));
            return 0;
        }

        case SCAN_PROGRESS_MESSAGE:
            on_scan_progress();
            return 0;

        case DETAILS_MESSAGE:
            details_view_on_message(gui.details);
            return 0;

        case WEB_MESSAGE:
            web_view_on_message(gui.web, gui.results);
            return 0;

        case WM_TIMER:
            if (wparam >= TEST_TIMER_FIRST)
            {
                KillTimer(hwnd, wparam); // one-shot: it only wakes the loop
                return 0;
            }
            break;

        case WM_SYSCOMMAND:
            if ((wparam & 0xFFF0) == SC_KEYMENU) // no beep on Alt
            {
                return 0;
            }
            break;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static bool read_command_line()
{
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (arguments == nullptr)
    {
        return false;
    }

    bool ok = true;
    int delay_ms = DEFAULT_SCREENSHOT_DELAY_MS;
    int sort_column = -1;
    bool sort_given = false;
    bool sort_descending = false;
    for (int i = 1; i < count && ok; i++)
    {
        std::string argument;
        std::string next;
        utf8_from_wide(arguments[i], argument);
        bool has_next = i + 1 < count && utf8_from_wide(arguments[i + 1], next);
        if (argument == "--refresh")
        {
            gui.refresh_at_start = true;
        }
        else if (argument == "--devices" && has_next)
        {
            gui.devices_path = next;
            i++;
        }
        else if (argument == "--sort" && has_next)
        {
            sort_column = atoi(next.c_str());
            sort_given = true;
            i++;
        }
        else if (argument == "--test-click" && i + 4 < count)
        {
            std::string values[4];
            for (int j = 0; j < 4; j++)
            {
                utf8_from_wide(arguments[i + 1 + j], values[j]);
            }
            TestClick click;
            click.x = (float)atof(values[0].c_str());
            click.y = (float)atof(values[1].c_str());
            click.button = values[2] == "right" ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
            click.hover_only = values[2] == "hover";
            click.after_ms = (ULONGLONG)atoi(values[3].c_str());
            gui.test_clicks.push_back(click);
            i += 4;
        }
        else if (argument == "--test-web" && has_next)
        {
            gui.test_web_port = atoi(next.c_str());
            i++;
        }
        else if (argument == "--test-real-sleep")
        {
            gui.test_real_sleep = true;
        }
        else if (argument == "--log-tooltips")
        {
            tables_set_log_tooltips(true);
        }
        else if (argument == "--test-soak" && has_next)
        {
            gui.soak_count = atoi(next.c_str());
            gui.refresh_at_start = gui.soak_count > 0;
            i++;
        }
        else if (argument == "--snapshots" && has_next)
        {
            gui.snapshots_folder = next;
            if (gui.snapshots_folder.back() != '\\')
            {
                gui.snapshots_folder += '\\';
            }
            i++;
        }
        else if (argument == "--descending")
        {
            sort_descending = true;
        }
        else if (argument == "--screenshot" && has_next)
        {
            gui.screenshot_path = next;
            i++;
        }
        else if (argument == "--delay" && has_next)
        {
            delay_ms = atoi(next.c_str());
            i++;
        }
        else if (argument == "--page" && has_next)
        {
            gui.page = next == "ports"     ? Page::PORTS
                       : next == "modules" ? Page::MODULES
                                           : Page::DEVICES;
            i++;
        }
        else
        {
            log_error("unknown argument %s", argument.c_str());
            ok = false;
        }
    }
    LocalFree(arguments);
    TableKind kind = gui.page == Page::PORTS     ? TableKind::PORTS
                     : gui.page == Page::MODULES ? TableKind::MODULES
                                                 : TableKind::DEVICES;
    if (sort_given)
    {
        tables_set_sort(kind, sort_column, sort_descending);
    }
    gui.screenshot_at = GetTickCount64() + (ULONGLONG)delay_ms;
    return ok;
}

static bool create_device()
{
    DXGI_SWAP_CHAIN_DESC description = {};
    description.BufferCount = SWAP_CHAIN_BUFFERS;
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferDesc.RefreshRate.Numerator = 60;
    description.BufferDesc.RefreshRate.Denominator = 1;
    description.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = gui.hwnd;
    description.SampleDesc.Count = 1;
    description.Windowed = TRUE;
    description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL level;
    HRESULT result = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &description,
        &gui.swap_chain, &gui.device, &level, &gui.context);
    if (result == DXGI_ERROR_UNSUPPORTED)
    {
        // No usable GPU (common on plant PCs and VMs): Windows' software rasterizer.
        result = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels,
                                               2, D3D11_SDK_VERSION, &description, &gui.swap_chain,
                                               &gui.device, &level, &gui.context);
    }
    if (FAILED(result))
    {
        return false;
    }
    create_render_target();
    return true;
}

static void destroy_device()
{
    destroy_render_target();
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

static void create_render_target()
{
    ID3D11Texture2D* back_buffer = nullptr;
    if (FAILED(gui.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
    {
        return;
    }
    gui.device->CreateRenderTargetView(back_buffer, nullptr, &gui.render_target);
    back_buffer->Release();
}

static void destroy_render_target()
{
    if (gui.render_target != nullptr)
    {
        gui.render_target->Release();
        gui.render_target = nullptr;
    }
}

// Segoe UI from Windows.
static void setup_imgui()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no imgui.ini next to the exe
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    theme_apply(gui.dpi_scale);

    ImFont* font = add_font_file(SEGOE_FONT, false, nullptr);
    if (font == nullptr)
    {
        font = io.Fonts->AddFontDefault();
    }
    io.FontDefault = font;

    ImGui_ImplWin32_Init(gui.hwnd);
    ImGui_ImplDX11_Init(gui.device, gui.context);
}

static ImFont* add_font_file(const char* name, bool merge, const ImWchar* ranges)
{
    std::string folder = file_windows_folder();
    std::string path = folder + "Fonts\\" + name;
    if (folder.empty() || !file_exists(path))
    {
        log_warning("font %s not found", name);
        return nullptr;
    }
    ImFontConfig config;
    config.MergeMode = merge;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), UI_FONT_SIZE, &config, ranges);
}

// Reads devices.ini, creating it with comments the first time.
static void load_devices()
{
    if (!file_exists(gui.devices_path))
    {
        file_write_all(gui.devices_path, scan_default_devices_text());
        log_info("created %s", gui.devices_path.c_str());
    }
    gui.list_found = scan_load_devices(gui.devices_path, gui.list, gui.list_errors);
    for (const std::string& error : gui.list_errors)
    {
        log_warning("%s: %s", gui.devices_path.c_str(), error.c_str());
    }
    snprintf(gui.find_range, sizeof(gui.find_range), "%s", gui.list.find_range.c_str());
}

// Reads every device; the ones in reset_ips get their port counters zeroed just before.
static void start_refresh(const std::vector<std::string>& reset_ips)
{
    if (gui.scan.running)
    {
        return;
    }
    load_devices(); // pick up edits made since the last refresh
    for (DeviceEntry& device : gui.list.devices)
    {
        for (const std::string& ip : reset_ips)
        {
            device.reset_counters = device.reset_counters || device.ip == ip;
        }
        device.reset_connections = gui.reset_connections && device.ip == gui.reset_connections_ip;
    }
    gui.reset_connections = false;
    if (gui.list.devices.empty())
    {
        gui.status = "No devices in devices.ini. Use Find devices, or add [device] sections.";
        gui.status_is_error = true;
        return;
    }
    gui.status_is_error = false;
    if (!scan_start(gui.scan, gui.list, gui.hwnd, SCAN_PROGRESS_MESSAGE))
    {
        gui.status = "Couldn't start the refresh (see enip-scan.log).";
        gui.status_is_error = true;
    }
}

// The new results replace the old ones all at once, when every device is read: tables filled
// row by row would resize their columns on every row.
static void on_scan_progress()
{
    if (!scan_check_finished(gui.scan))
    {
        return;
    }
    if (gui.results_at == 0)
    {
        gui.results_at = GetTickCount64();
    }
    gui.results = std::move(gui.scan.reports);
    gui.scan.reports.clear();
    web_view_apply(gui.web, gui.results);
    collect_shown();
    gui.have_results = true;
    if (gui.test_web_port != 0)
    {
        web_view_test(gui.web, gui.results, gui.test_web_port);
    }
    gui.saved_folder.clear();

    std::string folder;
    bool saved = report_save(gui.snapshots_folder, gui.scan.started_time, gui.results, folder);
    int answered = 0;
    int problems = 0;
    int resets_asked = 0;
    int resets_done = 0;
    std::string not_reset; // "10.1.1.5 (Refused: 0x08 ...), ..." for the status bar
    for (size_t i = 0; i < gui.results.size(); i++)
    {
        const DeviceReport& report = gui.results[i];
        answered += report.result != ProbeResult::NO_ANSWER ? 1 : 0;
        problems += probe_has_problem(report) ? 1 : 0;
        bool asked = gui.scan.devices[i].reset_counters;
        bool cleared = report.counter_reset.rfind("Cleared", 0) == 0;
        resets_asked += asked ? 1 : 0;
        resets_done += cleared ? 1 : 0;
        if (asked && !cleared)
        {
            not_reset += (not_reset.empty() ? "" : ", ") + report.ip + " (" +
                         report.counter_reset + ")";
        }
    }
    char text[320];
    snprintf(text, sizeof(text), "Refreshed %s: %d devices, %d answered, %d with problems, %.1f s.",
             report_time_text(gui.scan.started_time).c_str(), (int)gui.results.size(),
             answered, problems, (double)gui.scan.elapsed_ms / 1000.0);
    gui.status = text;
    if (resets_asked > 0)
    {
        snprintf(text, sizeof(text), " Port counters reset on %d of %d devices.", resets_done,
                 resets_asked);
        gui.status += text;
        if (!not_reset.empty())
        {
            gui.status += " Not reset: " + not_reset + ".";
        }
    }
    bool connections_failed = false;
    for (const DeviceReport& report : gui.results)
    {
        if (!report.connection_reset.empty())
        {
            gui.status += " Connection counters of " + report.ip + ": " + report.connection_reset + ".";
            connections_failed = report.connection_reset.rfind("Cleared", 0) != 0;
        }
    }
    gui.status_is_error = !saved || !not_reset.empty() || connections_failed;
    if (saved)
    {
        gui.saved_folder = folder;
    }
    else
    {
        gui.status += " Saving the CSV files failed (see enip-scan.log).";
    }
    if (gui.soak_count > 0)
    {
        gui.soak_done++;
        char when[64];
        snprintf(when, sizeof(when), "soak refresh %d (%d ms)", gui.soak_done,
                 gui.scan.elapsed_ms);
        log_process_use(when);
        gui.soak_next = true;
    }
}

// --test-soak: the next refresh, on another page and with Details open, until done.
static void soak_step()
{
    if (!gui.soak_next || gui.scan.running)
    {
        return;
    }
    gui.soak_next = false;
    if (gui.soak_done >= gui.soak_count)
    {
        // Let Details finish its read so the last numbers include it, then quit.
        details_view_shutdown(gui.details);
        log_process_use("soak finished");
        gui.quit = true;
        return;
    }
    gui.page = (Page)(gui.soak_done % 3);
    gui.select_page = true;
    if (!gui.results.empty())
    {
        const DeviceReport& report = gui.results[(size_t)gui.soak_done % gui.results.size()];
        details_view_open(gui.details, report, gui.list.probe, gui.hwnd, DETAILS_MESSAGE);
    }
    start_refresh({});
}

// One log line with what the process holds: memory, handles, threads, GDI and USER objects and
// CPU time used so far (stress testing: these must stay flat across refreshes).
static void log_process_use(const char* when)
{
    HANDLE process = GetCurrentProcess();
    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    K32GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS*)&memory, sizeof(memory));
    DWORD handles = 0;
    GetProcessHandleCount(process, &handles);
    DWORD gdi = GetGuiResources(process, GR_GDIOBJECTS);
    DWORD user = GetGuiResources(process, GR_USEROBJECTS);

    int threads = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        THREADENTRY32 entry = {};
        entry.dwSize = sizeof(entry);
        DWORD self = GetCurrentProcessId();
        for (BOOL more = Thread32First(snapshot, &entry); more;
             more = Thread32Next(snapshot, &entry))
        {
            threads += entry.th32OwnerProcessID == self ? 1 : 0;
        }
        CloseHandle(snapshot);
    }

    FILETIME created, exited, kernel, user_time;
    GetProcessTimes(process, &created, &exited, &kernel, &user_time);
    ULARGE_INTEGER k = { { kernel.dwLowDateTime, kernel.dwHighDateTime } };
    ULARGE_INTEGER u = { { user_time.dwLowDateTime, user_time.dwHighDateTime } };
    const double MS_PER_FILETIME_TICK = 0.0001;
    log_info("use: %s: working set %.1f MB, private %.1f MB, peak working set %.1f MB, "
             "handles %lu, threads %d, GDI %lu, USER %lu, CPU %.0f ms",
             when, (double)memory.WorkingSetSize / 1048576.0,
             (double)memory.PrivateUsage / 1048576.0,
             (double)memory.PeakWorkingSetSize / 1048576.0, handles, threads, gdi, user,
             (double)(k.QuadPart + u.QuadPart) * MS_PER_FILETIME_TICK);
}

static void collect_shown()
{
    gui.shown.clear();
    for (const DeviceReport& report : gui.results)
    {
        gui.shown.push_back(&report);
    }
}

// The IPs of every device in the last results whose port counters may be reset.
static void adapter_ips(std::vector<std::string>& out)
{
    out.clear();
    for (const DeviceReport& report : gui.results)
    {
        if (probe_can_reset_counters(report.identity))
        {
            out.push_back(report.ip);
        }
    }
}

static void run_frame()
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // --test-real-sleep: once results show, a one-shot timer per test event and for the
    // screenshot, so the loop wakes for them and otherwise sleeps.
    if (gui.test_real_sleep && gui.results_at != 0 && !gui.test_timers_set)
    {
        gui.test_timers_set = true;
        UINT_PTR id = TEST_TIMER_FIRST;
        for (const TestClick& click : gui.test_clicks)
        {
            SetTimer(gui.hwnd, id++, (UINT)click.after_ms, nullptr);
        }
        ULONGLONG now = GetTickCount64();
        UINT until_shot = gui.screenshot_at > now ? (UINT)(gui.screenshot_at - now) : 1;
        SetTimer(gui.hwnd, id, until_shot, nullptr);
    }

    // --test-click: moved there on one frame, pressed on the next, released on the one after,
    // as a person's click. Counts as input, as a real mouse message does.
    for (TestClick& click : gui.test_clicks)
    {
        if (click.done || gui.results_at == 0 ||
            GetTickCount64() < gui.results_at + click.after_ms)
        {
            continue;
        }
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(click.x, click.y);
        gui.last_input = GetTickCount64();
        gui.idle_frames = 0;
        if (click.step == 0)
        {
            log_info("test: mouse to %.0f, %.0f", click.x, click.y);
        }
        if (click.step > 0 && !click.hover_only)
        {
            io.AddMouseButtonEvent(click.button, click.step == 1);
        }
        click.step++;
        click.done = click.hover_only || click.step > 2;
        break;
    }
    ImGui::NewFrame();

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar |
                             ImGuiWindowFlags_NoBringToFrontOnFocus;
    // Room above the menus (what BeginMainMenuBar does for its safe area).
    ImGuiContext* context = ImGui::GetCurrentContext();
    context->NextWindowData.MenuBarOffsetMinVal = ImVec2(0.0f, TITLE_TOP_PADDING * gui.dpi_scale);
    ImGui::Begin("main", nullptr, flags);
    context->NextWindowData.MenuBarOffsetMinVal = ImVec2(0.0f, 0.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false) && !gui.scan.running)
    {
        start_refresh({});
    }
    theme_draw_pattern(ImGui::GetWindowDrawList(), viewport->WorkPos,
                       ImVec2(viewport->WorkPos.x + viewport->WorkSize.x,
                              viewport->WorkPos.y + viewport->WorkSize.y),
                       gui.dpi_scale);
    soak_step();
    tables_set_busy(gui.scan.running);
    draw_menu();
    draw_toolbar();
    draw_page_tabs();
    draw_page();
    draw_status_bar();
    draw_find_window();
    draw_reset_all_window();
    draw_reset_connections_window();
    draw_about();
    ImGui::End();
    details_view_draw(gui.details, gui.dpi_scale, gui.hwnd, DETAILS_MESSAGE);
    web_view_draw(gui.web, gui.dpi_scale, gui.snapshots_folder, gui.hwnd, WEB_MESSAGE);

    std::string details_ip;
    if (tables_take_details_request(details_ip))
    {
        for (const DeviceReport& report : gui.results)
        {
            if (report.ip == details_ip)
            {
                details_view_open(gui.details, report, gui.list.probe, gui.hwnd,
                                  DETAILS_MESSAGE);
            }
        }
    }

    if (tables_take_connection_reset_request(gui.reset_connections_ip))
    {
        gui.open_reset_connections = true;
    }

    std::string reset_ip;
    if (tables_take_reset_request(reset_ip))
    {
        log_info("port counter reset asked for %s", reset_ip.c_str());
        start_refresh({ reset_ip });
    }

    ImGui::Render();
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    gui.context->OMSetRenderTargets(1, &gui.render_target, nullptr);
    gui.context->ClearRenderTargetView(gui.render_target, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    if (!gui.screenshot_path.empty() && GetTickCount64() >= gui.screenshot_at)
    {
        save_screenshot();
        gui.screenshot_path.clear();
        gui.quit = true;
    }
    HRESULT result = gui.swap_chain->Present(1, 0); // vsync
    gui.occluded = result == DXGI_STATUS_OCCLUDED;
}

// The title row: the logo, the menus, the name in the middle and the window buttons on the
// right. Empty parts of it drag the window (WM_NCHITTEST).
static void draw_menu()
{
    if (!ImGui::BeginMenuBar())
    {
        return;
    }

    float height = ImGui::GetFrameHeight(); // the menus' row, under the top padding
    ImVec2 top_left = ImGui::GetCursorScreenPos();
    draw_logo(ImGui::GetWindowDrawList(),
              ImVec2(top_left.x + height / 2.0f, top_left.y + height / 2.0f), height);
    ImGui::Dummy(ImVec2(height, height));
    gui.title_menus_top = top_left.y - ImGui::GetWindowPos().y;
    gui.title_height = gui.title_menus_top + height; // the whole row, for the window buttons

    if (ImGui::BeginMenu("File"))
    {
        if (ImGui::MenuItem("Refresh", "F5", false, !gui.scan.running))
        {
            start_refresh({});
        }
        if (ImGui::MenuItem("Find Devices...", nullptr, false, !gui.scan.running))
        {
            gui.open_find = true;
        }
        if (ImGui::MenuItem("Edit devices.ini"))
        {
            open_path(gui.devices_path);
        }
        if (ImGui::MenuItem("Open CSV Folder", nullptr, false, !gui.saved_folder.empty()))
        {
            open_path(gui.saved_folder);
        }
        ImGui::Separator();
        std::vector<std::string> resettable;
        adapter_ips(resettable);
        if (ImGui::MenuItem("Reset All Port Counters...", nullptr, false,
                            !gui.scan.running && !resettable.empty()))
        {
            gui.open_reset_all = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Exit"))
        {
            PostMessageW(gui.hwnd, WM_CLOSE, 0, 0);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help"))
    {
        if (ImGui::MenuItem("About enip-scan"))
        {
            gui.show_about = true;
        }
        ImGui::EndMenu();
    }
    gui.title_menus_end = ImGui::GetCursorScreenPos().x;

    draw_title();
    draw_window_buttons();
    ImGui::EndMenuBar();
}

// The ring network logo, the same as the exe's icon (tools/make_icon.py), size pixels across.
static void draw_logo(ImDrawList* draw, ImVec2 center, float size)
{
    float ring = LOGO_RING_RADIUS * size;
    draw->AddCircle(center, ring, LOGO_RING, 0, LOGO_RING_WIDTH * size);
    for (int k = 0; k < LOGO_NODE_COUNT; k++)
    {
        float angle = -LOGO_PI / 2.0f + (float)k * 2.0f * LOGO_PI / (float)LOGO_NODE_COUNT;
        ImVec2 node(center.x + ring * std::cos(angle), center.y + ring * std::sin(angle));
        draw->AddCircleFilled(node, LOGO_NODE_RADIUS * size,
                              k == LOGO_FAULT_NODE ? LOGO_FAULT : LOGO_NODE);
    }
}

// The name in the middle of the title row. Only drawn, so the row still drags the window there.
static void draw_title()
{
    const char* title = APP_NAME_TEXT;
    ImVec2 size = ImGui::CalcTextSize(title);
    float middle = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() / 2.0f;
    float left = std::max(middle - size.x / 2.0f, gui.title_menus_end);
    float top = ImGui::GetWindowPos().y + gui.title_menus_top +
                (ImGui::GetFrameHeight() - size.y) / 2.0f; // in line with the menus
    ImGui::GetWindowDrawList()->AddText(ImVec2(left, top), theme_colors().text, title);
}

// Minimize, maximize (or restore) and close, at the right end of the title row, the size of
// Windows' own. Only drawn here: Windows reports their clicks (see window_proc).
static void draw_window_buttons()
{
    float height = gui.title_height;
    float width = WINDOW_BUTTON_WIDTH * gui.dpi_scale;
    float left = ImGui::GetWindowPos().x;
    float right = left + ImGui::GetWindowWidth();
    float top = ImGui::GetWindowPos().y;
    gui.title_button_width = width;
    gui.title_buttons_start = std::max(right - 3.0f * width, gui.title_menus_end);

    bool maximized = IsZoomed(gui.hwnd) != 0;
    const WPARAM codes[3] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(ImVec2(left, top), ImVec2(right, top + height), false);
    ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    float half = WINDOW_GLYPH_SIZE * gui.dpi_scale / 2.0f;
    float thickness = std::fmax(1.0f, gui.dpi_scale);
    for (int i = 0; i < 3; i++)
    {
        ImVec2 min(gui.title_buttons_start + (float)i * width, top);
        ImVec2 max(min.x + width, top + height);
        if (gui.hovered_button == codes[i])
        {
            draw->AddRectFilled(min, max,
                                codes[i] == HTCLOSE ? CLOSE_BUTTON_HOVER : WINDOW_BUTTON_HOVER);
        }

        // Thin line glyphs like Windows' own: a dash, a square (two when maximized), an X.
        float x = std::floor((min.x + max.x) / 2.0f) + 0.5f;
        float y = std::floor((min.y + max.y) / 2.0f) + 0.5f;
        if (i == 0)
        {
            draw->AddLine(ImVec2(x - half, y), ImVec2(x + half, y), color, thickness);
        }
        else if (i == 1 && !maximized)
        {
            draw->AddRect(ImVec2(x - half, y - half), ImVec2(x + half, y + half), color, 0.0f, 0,
                          thickness);
        }
        else if (i == 1)
        {
            float shift = half * WINDOW_RESTORE_SHIFT;
            draw->AddRect(ImVec2(x - half, y - half + shift), ImVec2(x + half - shift, y + half),
                          color, 0.0f, 0, thickness);
            draw->AddLine(ImVec2(x - half + shift, y - half + shift),
                          ImVec2(x - half + shift, y - half), color, thickness);
            draw->AddLine(ImVec2(x - half + shift, y - half), ImVec2(x + half, y - half), color,
                          thickness);
            draw->AddLine(ImVec2(x + half, y - half), ImVec2(x + half, y + half - shift), color,
                          thickness);
            draw->AddLine(ImVec2(x + half, y + half - shift),
                          ImVec2(x + half - shift, y + half - shift), color, thickness);
        }
        else
        {
            draw->AddLine(ImVec2(x - half, y - half), ImVec2(x + half, y + half), color,
                          thickness);
            draw->AddLine(ImVec2(x - half, y + half), ImVec2(x + half, y - half), color,
                          thickness);
        }
    }
    draw->PopClipRect();
}

static void draw_about()
{
    if (gui.show_about)
    {
        ImGui::OpenPopup("About enip-scan");
        gui.show_about = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("About enip-scan", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }
    float size = ImGui::GetFrameHeight() * 2.0f;
    ImVec2 at = ImGui::GetCursorScreenPos();
    draw_logo(ImGui::GetWindowDrawList(), ImVec2(at.x + size / 2.0f, at.y + size / 2.0f), size);
    ImGui::Dummy(ImVec2(size, size));
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Text("enip-scan %s", VERSION_TEXT);
    ImGui::TextUnformatted("Reads every EtherNet/IP device in devices.ini once and saves CSV.");
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::TextUnformatted("Only reads, except the counter resets you ask for (statistics only).");
    ImGui::TextUnformatted("github.com/RoyalPizza/plc-toolbox");
    ImGui::Spacing();
    if (ImGui::Button("Close"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static bool is_window_button(WPARAM hit)
{
    return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE;
}

static void press_window_button(WPARAM hit)
{
    if (hit == HTMINBUTTON)
    {
        ShowWindow(gui.hwnd, SW_MINIMIZE);
    }
    else if (hit == HTMAXBUTTON)
    {
        ShowWindow(gui.hwnd, IsZoomed(gui.hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    }
    else if (hit == HTCLOSE)
    {
        PostMessageW(gui.hwnd, WM_CLOSE, 0, 0);
    }
}

// WM_NCCALCSIZE: the client area covers the title bar; the side and bottom borders stay (they
// resize, and Windows draws the shadow around them). Maximized, the window's frame hangs off
// the screen, so the top is moved down by the frame's thickness to keep the title row visible.
static LRESULT calculate_client_area(HWND hwnd, WPARAM wparam, LPARAM lparam)
{
    if (!wparam)
    {
        return DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    }
    NCCALCSIZE_PARAMS* parameters = (NCCALCSIZE_PARAMS*)lparam;
    LONG original_top = parameters->rgrc[0].top;
    LRESULT result = DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    if (result != 0)
    {
        return result;
    }
    parameters->rgrc[0].top = original_top;
    if (IsZoomed(hwnd))
    {
        UINT dpi = GetDpiForWindow(hwnd);
        parameters->rgrc[0].top += GetSystemMetricsForDpi(SM_CYFRAME, dpi) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    }
    return 0;
}

// WM_NCHITTEST: in the title row, the window buttons are Windows' (so Windows 11 shows its
// snap layouts on maximize), and the logo and the empty space after the menus drag the window.
// A thin band at the top resizes, as the title bar did.
static LRESULT title_hit_test(HWND hwnd, LPARAM lparam)
{
    LRESULT hit = DefWindowProcW(hwnd, WM_NCHITTEST, 0, lparam);
    if (hit != HTCLIENT)
    {
        return hit;
    }
    POINT point = { (short)LOWORD(lparam), (short)HIWORD(lparam) };
    ScreenToClient(hwnd, &point);
    float x = (float)point.x;
    float y = (float)point.y;
    if (y >= gui.title_height)
    {
        return HTCLIENT;
    }

    RECT client;
    GetClientRect(hwnd, &client);
    float band = TOP_RESIZE_BAND * gui.dpi_scale;
    if (!IsZoomed(hwnd) && y < band)
    {
        if (x < band * 2.0f)
        {
            return HTTOPLEFT;
        }
        if (x >= (float)client.right - band * 2.0f)
        {
            return HTTOPRIGHT;
        }
        return HTTOP;
    }
    // A popup or a menu over the row keeps the mouse.
    if (ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantCaptureMouse &&
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    {
        return HTCLIENT;
    }
    if (x >= gui.title_buttons_start)
    {
        const WPARAM codes[3] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };
        int index = (int)((x - gui.title_buttons_start) / gui.title_button_width);
        return codes[std::min(std::max(index, 0), 2)];
    }
    // The logo and the space after the menus drag the window.
    if (x < gui.title_height || x >= gui.title_menus_end)
    {
        return HTCAPTION;
    }
    return HTCLIENT;
}

// The exe's icon at the sizes this monitor wants, for the taskbar and Alt+Tab.
static void set_window_icons(UINT dpi)
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HICON big_icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(RESOURCE_APP_ICON), IMAGE_ICON,
                                       GetSystemMetricsForDpi(SM_CXICON, dpi),
                                       GetSystemMetricsForDpi(SM_CYICON, dpi), LR_DEFAULTCOLOR);
    HICON small_icon =
        (HICON)LoadImageW(instance, MAKEINTRESOURCEW(RESOURCE_APP_ICON), IMAGE_ICON,
                          GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                          GetSystemMetricsForDpi(SM_CYSMICON, dpi), LR_DEFAULTCOLOR);
    if (big_icon != nullptr)
    {
        SendMessageW(gui.hwnd, WM_SETICON, ICON_BIG, (LPARAM)big_icon);
        if (gui.icon_big != nullptr)
        {
            DestroyIcon(gui.icon_big);
        }
        gui.icon_big = big_icon;
    }
    if (small_icon != nullptr)
    {
        SendMessageW(gui.hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
        if (gui.icon_small != nullptr)
        {
            DestroyIcon(gui.icon_small);
        }
        gui.icon_small = small_icon;
    }
}

static void draw_toolbar()
{
    ImGui::BeginDisabled(gui.scan.running);
    if (ImGui::Button(gui.scan.running ? "Reading..." : "Refresh"))
    {
        start_refresh({});
    }
    ImGui::SameLine();
    if (ImGui::Button("Find Devices..."))
    {
        gui.open_find = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Edit devices.ini"))
    {
        open_path(gui.devices_path);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(gui.saved_folder.empty());
    if (ImGui::Button("Open CSV Folder"))
    {
        open_path(gui.saved_folder);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    std::vector<std::string> adapters;
    adapter_ips(adapters);
    ImGui::BeginDisabled(gui.scan.running || adapters.empty());
    if (ImGui::Button("Reset All Port Counters..."))
    {
        gui.open_reset_all = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!gui.have_results);
    if (ImGui::Button("Read Web Pages..."))
    {
        web_view_open(gui.web, gui.results);
    }
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, 24.0f * gui.dpi_scale);
    ImGui::Checkbox("Only Problems", &gui.filter.only_problems);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * gui.dpi_scale);
    if (ImGui::InputTextWithHint("##filter", "Filter name, IP, product", gui.filter_text,
                                 sizeof(gui.filter_text)))
    {
        gui.filter.text = gui.filter_text;
    }

}

static void draw_page_tabs()
{
    float row_top = ImGui::GetCursorScreenPos().y;
    float tabs_end = ImGui::GetCursorScreenPos().x;
    if (!ImGui::BeginTabBar("pages"))
    {
        return;
    }
    const char* names[] = { "Devices", "Ports", "Modules" };
    const Page pages[] = { Page::DEVICES, Page::PORTS, Page::MODULES };
    Page requested = gui.page; // the first tab would overwrite it before the wanted one is drawn
    for (int i = 0; i < 3; i++)
    {
        ImGuiTabItemFlags flags =
            gui.select_page && requested == pages[i] ? ImGuiTabItemFlags_SetSelected : 0;
        bool open = ImGui::BeginTabItem(names[i], nullptr, flags);
        tabs_end = ImGui::GetItemRectMax().x;
        if (open)
        {
            gui.page = pages[i];
            ImGui::EndTabItem();
        }
    }
    gui.select_page = false;
    ImGui::EndTabBar();

    // While a refresh runs, its progress sits in the tab row, after the tabs.
    if (gui.scan.running)
    {
        int done = (int)InterlockedCompareExchange(&gui.scan.done, 0, 0);
        int total = (int)gui.scan.devices.size();
        char text[64];
        snprintf(text, sizeof(text), "Reading: %d of %d devices", done, total);
        ImVec2 after_tabs = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(tabs_end + 16.0f * gui.dpi_scale, row_top));
        ImGui::ProgressBar(total > 0 ? (float)done / (float)total : 0.0f,
                           ImVec2(280.0f * gui.dpi_scale, ImGui::GetFrameHeight()), text);
        ImGui::SetCursorScreenPos(after_tabs);
    }
}

static void draw_page()
{
    float status_height = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("page", ImVec2(0.0f, -status_height), ImGuiChildFlags_Borders);
    if (!gui.have_results && gui.scan.running)
    {
        ImGui::Spacing();
        ImGui::TextUnformatted("Reading every device once...");
    }
    else if (!gui.have_results)
    {
        ImGui::TextUnformatted("Press Refresh to read every device in devices.ini once.");
        ImGui::Spacing();
        ImGui::Text("%d devices in %s", (int)gui.list.devices.size(), gui.devices_path.c_str());
        for (const std::string& error : gui.list_errors)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().warning);
            ImGui::TextUnformatted(error.c_str());
            ImGui::PopStyleColor();
        }
    }
    else
    {
        switch (gui.page)
        {
            case Page::DEVICES:
                tables_draw_devices(gui.shown, gui.filter);
                break;
            case Page::PORTS:
                tables_draw_ports(gui.shown, gui.filter);
                break;
            case Page::MODULES:
                tables_draw_modules(gui.shown, gui.filter);
                break;
        }
    }
    ImGui::EndChild();
}

static void draw_status_bar()
{
    const ThemeColors& colors = theme_colors();
    std::string text = gui.status;
    if (text.empty())
    {
        text = "Ready.";
    }
    if (!gui.saved_folder.empty())
    {
        text += "  Saved to " + gui.saved_folder;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, gui.status_is_error ? colors.warning : colors.hint);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
}

// Asks before zeroing the port counters of every adapter and encoder from the last refresh.
static void draw_reset_all_window()
{
    if (gui.open_reset_all)
    {
        ImGui::OpenPopup("Reset All Port Counters");
        gui.open_reset_all = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Reset All Port Counters", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }
    std::vector<std::string> adapters;
    adapter_ips(adapters);
    ImGui::Text("Set the Ethernet port counters of %d devices (1734-AENTR adapters and 843ES",
                (int)adapters.size());
    ImGui::TextUnformatted("safety encoders) to zero, then read every device again.");
    ImGui::Spacing();
    ImGui::TextUnformatted("Only the port counters (FCS, alignment, collisions, errors, traffic):");
    ImGui::TextUnformatted("statistics. No setting or configuration changes, and I/O keeps running.");
    ImGui::TextUnformatted("The counts from just before are written to enip-scan.log.");
    ImGui::Spacing();
    if (ImGui::Button("Reset Port Counters"))
    {
        log_info("port counter reset asked for all %d adapters", (int)adapters.size());
        start_refresh(adapters);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Asks before zeroing one device's connection counters: it may be the PLC.
static void draw_reset_connections_window()
{
    if (gui.open_reset_connections)
    {
        ImGui::OpenPopup("Reset Connection Counters");
        gui.open_reset_connections = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Reset Connection Counters", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }
    std::string device = gui.reset_connections_ip;
    for (const DeviceReport& report : gui.results)
    {
        if (report.ip == gui.reset_connections_ip)
        {
            device += "  " + report.name + "  " + report.identity.product_name;
        }
    }
    ImGui::TextUnformatted(device.c_str());
    ImGui::Spacing();
    ImGui::TextUnformatted("Writes zero to this device's connection counters (opens, closes, rejects,");
    ImGui::TextUnformatted("timeouts), then reads every device again. These are statistics: no program,");
    ImGui::TextUnformatted("setting or connection is touched. The counts from just before are written");
    ImGui::TextUnformatted("to enip-scan.log.");
    ImGui::Spacing();
    ImGui::BeginDisabled(gui.scan.running);
    if (ImGui::Button("Reset Connection Counters"))
    {
        log_info("connection counter reset asked for %s", gui.reset_connections_ip.c_str());
        gui.reset_connections = true;
        start_refresh({});
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void draw_find_window()
{
    if (gui.open_find)
    {
        ImGui::OpenPopup("Find Devices");
        gui.open_find = false;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(760.0f * gui.dpi_scale, 520.0f * gui.dpi_scale),
                             ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Find Devices", nullptr, ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }

    ImGui::TextUnformatted("Asks every address in the range who it is (EtherNet/IP ListIdentity).");
    ImGui::SetNextItemWidth(320.0f * gui.dpi_scale);
    ImGui::InputTextWithHint("##range", "10.1.1.1-254 or 10.1.1.0/24", gui.find_range,
                             sizeof(gui.find_range));
    ImGui::SameLine();
    if (ImGui::Button("Search"))
    {
        find_devices();
    }
    ImGui::TextUnformatted(gui.find_status.c_str());

    float buttons_height = ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginTable("found", 6,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingFixedFit,
                          ImVec2(0.0f, -buttons_height)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Add");
        ImGui::TableSetupColumn("IP");
        ImGui::TableSetupColumn("Product");
        ImGui::TableSetupColumn("Revision");
        ImGui::TableSetupColumn("Serial");
        ImGui::TableSetupColumn("Note", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < gui.found.size(); i++)
        {
            FoundDevice& device = gui.found[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID((int)i);
            ImGui::BeginDisabled(device.in_list);
            ImGui::Checkbox("##add", &device.selected);
            ImGui::EndDisabled();
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(device.identity.ip.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(device.identity.product_name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%u.%03u", device.identity.revision_major, device.identity.revision_minor);
            ImGui::TableNextColumn();
            ImGui::Text("%08X", device.identity.serial);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(device.in_list ? "already in devices.ini" : "");
        }
        ImGui::EndTable();
    }

    if (ImGui::Button("Add Selected to devices.ini"))
    {
        add_found_devices();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Select All"))
    {
        for (FoundDevice& device : gui.found)
        {
            device.selected = !device.in_list;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Close"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Blocks for a couple of seconds while replies come in; the window waits with it.
static void find_devices()
{
    std::vector<std::string> addresses;
    std::string error;
    gui.found.clear();
    if (!scan_expand_range(gui.find_range, addresses, error))
    {
        gui.find_status = "Range: " + error;
        return;
    }

    std::vector<EnipIdentity> identities;
    if (!enip_list_identity(addresses, FIND_WAIT_MS, identities))
    {
        gui.find_status = "Couldn't send (see enip-scan.log).";
        return;
    }
    for (const EnipIdentity& identity : identities)
    {
        FoundDevice device;
        device.identity = identity;
        for (const DeviceEntry& entry : gui.list.devices)
        {
            device.in_list = device.in_list || entry.ip == identity.ip;
        }
        device.selected = !device.in_list;
        gui.found.push_back(device);
    }
    char text[160];
    snprintf(text, sizeof(text), "%d addresses asked, %d answered.", (int)addresses.size(),
             (int)identities.size());
    gui.find_status = text;
    gui.list.find_range = gui.find_range;
    log_info("find devices %s: %s", gui.find_range, text);
}

// Appends the selected devices to devices.ini (name left blank to fill in).
static void add_found_devices()
{
    load_devices();
    gui.list.find_range = gui.find_range;
    int added = 0;
    for (const FoundDevice& device : gui.found)
    {
        if (!device.selected || device.in_list)
        {
            continue;
        }
        DeviceEntry entry;
        entry.ip = device.identity.ip;
        gui.list.devices.push_back(entry);
        added++;
    }
    if (scan_save_devices(gui.devices_path, gui.list))
    {
        char text[160];
        snprintf(text, sizeof(text), "Added %d devices to devices.ini. Give them names there.",
                 added);
        gui.status = text;
        gui.status_is_error = false;
    }
    else
    {
        gui.status = "Couldn't save devices.ini (see enip-scan.log).";
        gui.status_is_error = true;
    }
    load_devices();
}

static void open_path(const std::string& path)
{
    ShellExecuteW(nullptr, L"open", wide(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void save_screenshot()
{
    ID3D11Texture2D* back_buffer = nullptr;
    if (FAILED(gui.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
    {
        log_error("screenshot: can't get the back buffer");
        return;
    }
    D3D11_TEXTURE2D_DESC description;
    back_buffer->GetDesc(&description);
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(gui.device->CreateTexture2D(&description, nullptr, &staging)))
    {
        back_buffer->Release();
        log_error("screenshot: can't create a staging texture");
        return;
    }
    gui.context->CopyResource(staging, back_buffer);
    back_buffer->Release();

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(gui.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
    {
        staging->Release();
        log_error("screenshot: can't read the staging texture");
        return;
    }
    bool saved = write_bmp(gui.screenshot_path, (const uint8_t*)mapped.pData,
                           (int)description.Width, (int)description.Height, (int)mapped.RowPitch);
    gui.context->Unmap(staging, 0);
    staging->Release();
    if (saved)
    {
        log_info("screenshot saved to %s", gui.screenshot_path.c_str());
    }
}

// RGBA rows, top first, as a 32-bit BMP (BGRA, bottom-up).
static bool write_bmp(const std::string& path, const uint8_t* pixels, int width, int height,
                      int pitch)
{
    FILE* file = file_open(path, L"wb");
    if (file == nullptr)
    {
        log_error("screenshot: can't write %s", path.c_str());
        return false;
    }
    uint32_t image_size = (uint32_t)(width * height * 4);
    BITMAPFILEHEADER header = {};
    header.bfType = 0x4D42; // "BM"
    header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + image_size;
    BITMAPINFOHEADER info = {};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = height;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = image_size;
    bool ok =
        fwrite(&header, sizeof(header), 1, file) == 1 && fwrite(&info, sizeof(info), 1, file) == 1;
    std::vector<uint8_t> row((size_t)width * 4);
    for (int y = height - 1; y >= 0 && ok; y--)
    {
        const uint8_t* source = pixels + (size_t)y * (size_t)pitch;
        for (int x = 0; x < width; x++)
        {
            row[(size_t)x * 4 + 0] = source[x * 4 + 2];
            row[(size_t)x * 4 + 1] = source[x * 4 + 1];
            row[(size_t)x * 4 + 2] = source[x * 4 + 0];
            row[(size_t)x * 4 + 3] = 255;
        }
        ok = fwrite(row.data(), 1, row.size(), file) == row.size();
    }
    ok = fclose(file) == 0 && ok;
    return ok;
}

static std::wstring wide(const std::string& text)
{
    std::vector<wchar_t> buffer;
    if (!utf8_to_wide(text, buffer))
    {
        return L"";
    }
    return std::wstring(buffer.data());
}
