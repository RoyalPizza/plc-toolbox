// ac500-card.exe: shows what an ABB AC500 V3 memory card would load into the PLC and what is wrong
// with it, and finds the PLC on the network. Never writes to the card or the PLC.
//
//   ac500-card.exe [<card folder>]
//   --page card|network|guide   the page to show first
//   --tab <name>          the card tab to show first, such as Files
//   --find-versions       search the card for versions straight away
//   --search <text>       what to look for in the guide
//   --scan                start a network scan straight away
//   --simulator           scan bin\ac500-sim.exe on this PC instead of a real network
//   --screenshot <out.bmp> [--delay <ms>]
//                         save the window after the delay and quit (for checking the UI)
#include "card.hpp"
#include "file.hpp"
#include "gui/card_view.hpp"
#include "gui/guide_view.hpp"
#include "gui/network_view.hpp"
#include "gui/theme.hpp"
#include "log.hpp"
#include "utf8.hpp"
#include "version.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h" // the menu bar's top offset

#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <dbt.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

constexpr int WINDOW_WIDTH = 1200;
constexpr int WINDOW_HEIGHT = 800;
constexpr float UI_FONT_SIZE = 17.0f;
constexpr const wchar_t* WINDOW_CLASS = L"RoyalPizza.Ac500Card";
constexpr const wchar_t* APP_NAME = L"AC500 Card";
constexpr const char* LOG_FILE_NAME = "ac500-card.log";
constexpr const char* PREVIOUS_LOG_FILE_NAME = "ac500-card.previous.log";
constexpr UINT SCAN_MESSAGE = WM_APP + 1;
constexpr int IDLE_FRAMES_BEFORE_WAIT = 3;
constexpr ULONGLONG AWAKE_AFTER_INPUT_MS = 600; // so tooltips, which wait a little, still show
constexpr UINT SWAP_CHAIN_BUFFERS = 2;
constexpr DWORD OCCLUDED_SLEEP_MS = 50;
constexpr int DEFAULT_SCREENSHOT_DELAY_MS = 500;
constexpr int RESOURCE_APP_ICON = 1; // app.rc
constexpr int RESOURCE_GUIDE = 2;

// Fonts (themes/matsuri.md): the textbook font is face 1 of its file, and draws \ and ~ as
// other signs, so those two come from Segoe UI.
constexpr const char* TEXTBOOK_FONT = "UDDigiKyokashoN-R.ttc";
constexpr int TEXTBOOK_FACE = 1;
constexpr const char* SEGOE_FONT = "segoeui.ttf";
constexpr const char* JAPANESE_FONT = "YuGothR.ttc";
static const ImWchar TEXTBOOK_EXCLUDED[] = { 0x5C, 0x5C, 0x7E, 0x7E, 0 };
constexpr const char* TITLE = "\xE3\x82\xAB\xE3\x83\xBC\xE3\x83\x89"; // "card" in katakana

// The title row, drawn by us over where Windows' title bar was (as Hanko does).
constexpr float WINDOW_BUTTON_WIDTH = 46.0f; // like Windows' caption buttons, at 100%
constexpr float TOP_RESIZE_BAND = 4.0f;      // pixels at the top that resize, at 100%
constexpr float TITLE_TOP_PADDING = 3.0f;    // above the menus, at 100%
constexpr float MIN_WINDOW_HEIGHT = 400.0f;  // at 100%
constexpr float WINDOW_GLYPH_SIZE = 10.0f;   // the window buttons' glyphs, at 100%
constexpr float WINDOW_RESTORE_SHIFT = 0.4f; // restore: offset of the back square, of half
constexpr ImU32 CLOSE_BUTTON_HOVER = IM_COL32(196, 43, 28, 255);
constexpr ImU32 WINDOW_BUTTON_HOVER = IM_COL32(255, 255, 255, 30);

// The logo: a memory card. Same numbers as tools/make_icon.py, in parts of its box.
constexpr float LOGO_LEFT = 0.24f;
constexpr float LOGO_RIGHT = 0.76f;
constexpr float LOGO_TOP = 0.16f;
constexpr float LOGO_BOTTOM = 0.84f;
constexpr float LOGO_CUT = 0.18f;
constexpr int LOGO_CONTACTS = 3;
constexpr float LOGO_CONTACT_WIDTH = 0.08f;
constexpr float LOGO_CONTACT_TOP = 0.24f;
constexpr float LOGO_CONTACT_BOTTOM = 0.42f;
constexpr float LOGO_CONTACT_FIRST = 0.31f;
constexpr float LOGO_CONTACT_STEP = 0.12f;

constexpr float TOOLBAR_GAP = 24.0f; // between groups of buttons, at 100%
constexpr float ICON_LINE = 1.8f;

enum class Page
{
    CARD,
    NETWORK,
    GUIDE,
};

enum class ToolIcon
{
    FOLDER,
    CARD,
    RELOAD,
    COPY,
    SCAN,
    GUIDE,
};

// The window, the GPU, the open card and the UI state. One window per process.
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

    Page page = Page::CARD;
    bool select_page = true;
    std::vector<std::string> card_drives; // "E:\" for each removable drive with an SDCARD.INI
    bool has_card = false;
    CardView card;
    NetworkView network;
    bool network_changed = false;
    GuideView guide;
    std::string status;

    bool scan_at_start = false;
    bool find_versions_at_start = false;
    std::string screenshot_path;
    ULONGLONG screenshot_at = 0;
};

static Gui gui;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
static bool read_command_line(std::string& folder);
static bool create_device();
static void destroy_device();
static void create_render_target();
static void destroy_render_target();
static void setup_imgui();
static ImFont* add_font_file(const char* name, int face, bool merge, const ImWchar* excluded);
static void load_guide();
static void find_card_drives();
static void open_card(const std::string& folder, const std::string& card);
static void pick_card_folder();
static void copy_report();
static void run_frame();
static void draw_menu();
static void draw_logo(ImDrawList* draw, ImVec2 top_left, float size);
static void draw_title();
static void draw_window_buttons();
static void draw_about();
static void draw_toolbar();
static bool tool_button(ToolIcon icon, ImU32 color, const char* label);
static void draw_tool_icon(ToolIcon icon, ImDrawList* draw, ImVec2 center, float half,
                           ImU32 color);
static void toolbar_divider();
static void draw_pages();
static void draw_empty_page();
static void draw_status_bar();
static bool is_window_button(WPARAM hit);
static void press_window_button(WPARAM hit);
static LRESULT calculate_client_area(HWND hwnd, WPARAM wparam, LPARAM lparam);
static LRESULT title_hit_test(HWND hwnd, LPARAM lparam);
static void set_window_icons(UINT dpi);
static void save_screenshot();
static bool write_bmp(const std::string& path, const uint8_t* pixels, int width, int height,
                      int pitch);

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetErrorMode(SEM_FAILCRITICALERRORS); // no "insert a disk" box for an empty card reader
    std::string log_folder = file_app_data_folder(); // never on the card
    log_open_file(log_folder + LOG_FILE_NAME, log_folder + PREVIOUS_LOG_FILE_NAME);
    log_info("AC500 Card %s starting", VERSION_TEXT);
    std::string folder;
    WSADATA wsa;
    if (!read_command_line(folder) || WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        log_error("bad command line, or Winsock can't start");
        return 1;
    }
    bool com_ready = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));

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
    network_view_init(gui.network, gui.hwnd, SCAN_MESSAGE);
    load_guide();
    find_card_drives();
    if (!folder.empty())
    {
        open_card(folder, "");
    }
    else if (!gui.card_drives.empty())
    {
        open_card(gui.card_drives.front(), "");
    }
    if (gui.find_versions_at_start)
    {
        card_view_search_versions(gui.card);
    }
    if (gui.scan_at_start)
    {
        network_view_scan(gui.network);
    }

    // Main loop: messages, then a frame. Sleeps when nothing changes.
    while (!gui.quit)
    {
        bool settling = GetTickCount64() - gui.last_input < AWAKE_AFTER_INPUT_MS;
        if (gui.idle_frames >= IDLE_FRAMES_BEFORE_WAIT && gui.screenshot_path.empty() && !settling)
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
        if (gui.network_changed)
        {
            gui.network_changed = false;
            network_view_update(gui.network);
        }

        run_frame();
        gui.idle_frames++;
    }

    network_view_shutdown(gui.network);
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
    if (com_ready)
    {
        CoUninitialize();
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

        case SCAN_MESSAGE:
            gui.network_changed = true;
            return 0;

        case WM_DEVICECHANGE: // a card went in or out
            find_card_drives();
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

static bool read_command_line(std::string& folder)
{
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (arguments == nullptr)
    {
        return false;
    }

    bool ok = true;
    int delay_ms = DEFAULT_SCREENSHOT_DELAY_MS;
    for (int i = 1; i < count && ok; i++)
    {
        std::string argument;
        std::string next;
        utf8_from_wide(arguments[i], argument);
        bool has_next = i + 1 < count && utf8_from_wide(arguments[i + 1], next);
        if (argument == "--page" && has_next)
        {
            gui.page = next == "network" ? Page::NETWORK
                       : next == "guide" ? Page::GUIDE
                                         : Page::CARD;
            i++;
        }
        else if (argument == "--tab" && has_next)
        {
            gui.card.open_tab = next;
            i++;
        }
        else if (argument == "--find-versions")
        {
            gui.find_versions_at_start = true;
        }
        else if (argument == "--search" && has_next)
        {
            guide_view_search(gui.guide, next);
            i++;
        }
        else if (argument == "--simulator")
        {
            gui.network.simulator = true;
        }
        else if (argument == "--scan")
        {
            gui.scan_at_start = true;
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
        else if (argument.rfind("--", 0) != 0)
        {
            folder = argument;
        }
        else
        {
            log_error("unknown option %s", argument.c_str());
            ok = false;
        }
    }
    LocalFree(arguments);
    gui.screenshot_at = GetTickCount64() + (ULONGLONG)std::max(delay_ms, 0);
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

static void setup_imgui()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no imgui.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    theme_apply(gui.dpi_scale);

    ImFont* font = add_font_file(TEXTBOOK_FONT, TEXTBOOK_FACE, false, TEXTBOOK_EXCLUDED);
    if (font != nullptr)
    {
        add_font_file(SEGOE_FONT, 0, true, nullptr);
    }
    else
    {
        font = add_font_file(SEGOE_FONT, 0, false, nullptr);
        font = font != nullptr ? font : io.Fonts->AddFontDefault();
        add_font_file(JAPANESE_FONT, 0, true, nullptr);
    }
    io.FontDefault = font;

    ImGui_ImplWin32_Init(gui.hwnd);
    ImGui_ImplDX11_Init(gui.device, gui.context);
}

static ImFont* add_font_file(const char* name, int face, bool merge, const ImWchar* excluded)
{
    std::string folder = file_windows_folder();
    std::string path = folder + "Fonts\\" + name;
    if (folder.empty() || !file_exists(path))
    {
        log_warning("font %s not found", name);
        return nullptr;
    }
    ImFontConfig config;
    config.FontNo = (ImU32)face;
    config.MergeMode = merge;
    config.GlyphExcludeRanges = excluded;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), UI_FONT_SIZE, &config);
}

static void load_guide()
{
    HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(RESOURCE_GUIDE), (LPCWSTR)RT_RCDATA);
    HGLOBAL loaded = found != nullptr ? LoadResource(nullptr, found) : nullptr;
    const char* text = loaded != nullptr ? (const char*)LockResource(loaded) : nullptr;
    if (text == nullptr)
    {
        log_error("the guide is missing from the exe");
        return;
    }
    guide_parse(std::string(text, SizeofResource(nullptr, found)), gui.guide.guide);
}

static void find_card_drives()
{
    gui.card_drives.clear();
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++)
    {
        if ((drives & (1u << i)) == 0)
        {
            continue;
        }
        std::string root = std::string(1, (char)('A' + i)) + ":\\";
        wchar_t wide_root[] = { (wchar_t)(L'A' + i), L':', L'\\', L'\0' };
        if (GetDriveTypeW(wide_root) == DRIVE_REMOVABLE && card_is_present(root))
        {
            gui.card_drives.push_back(root);
        }
    }
}

static void open_card(const std::string& folder, const std::string& card)
{
    CardReport report;
    if (!card_load(folder, card, report))
    {
        gui.status = "Can't read that folder.";
        return;
    }
    card_view_set(gui.card, report);
    gui.has_card = true;
    gui.status.clear();
}

static void pick_card_folder()
{
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog))))
    {
        log_error("can't open the folder window");
        return;
    }
    dialog->SetTitle(L"Open an SD card, or a folder copied from one");
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->Show(gui.hwnd)) && SUCCEEDED(dialog->GetResult(&item)))
    {
        wchar_t* path = nullptr;
        std::string folder;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        {
            utf8_from_wide(path, folder);
            CoTaskMemFree(path);
        }
        item->Release();
        if (!folder.empty())
        {
            open_card(folder, "");
            gui.page = Page::CARD;
            gui.select_page = true;
        }
    }
    dialog->Release();
}

static void copy_report()
{
    std::string text = gui.has_card ? card_report_text(gui.card.report) : "";
    text += network_view_text(gui.network);
    ImGui::SetClipboardText(text.c_str());
    gui.status = "Report copied. Paste it into a message.";
}

static void run_frame()
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f)); // edge to edge
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("main", nullptr, flags);
    ImGui::PopStyleVar(2);
    context->NextWindowData.MenuBarOffsetMinVal = ImVec2(0.0f, 0.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false) && gui.has_card)
    {
        open_card(gui.card.report.folder, gui.card.report.base);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false))
    {
        gui.page = Page::GUIDE;
        gui.select_page = true;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_O))
    {
        pick_card_folder();
    }
    draw_menu();
    draw_toolbar();
    draw_pages();
    draw_status_bar();
    draw_about();
    ImGui::End();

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
    draw_logo(ImGui::GetWindowDrawList(), top_left, height);
    ImGui::Dummy(ImVec2(height, height));
    gui.title_menus_top = top_left.y - ImGui::GetWindowPos().y;
    gui.title_height = gui.title_menus_top + height; // the whole row, for the window buttons

    if (ImGui::BeginMenu("File"))
    {
        if (ImGui::MenuItem("Open Card Folder...", "Ctrl+O"))
        {
            pick_card_folder();
        }
        if (ImGui::MenuItem("Reload", "F5", false, gui.has_card))
        {
            open_card(gui.card.report.folder, gui.card.report.base);
        }
        if (ImGui::MenuItem("Copy Report"))
        {
            copy_report();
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
        if (ImGui::MenuItem("Panel Guide", "F1"))
        {
            gui.page = Page::GUIDE;
            gui.select_page = true;
        }
        if (ImGui::MenuItem("About AC500 Card"))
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

static void draw_logo(ImDrawList* draw, ImVec2 top_left, float size)
{
    const ThemeColors& colors = theme_colors();
    float x = top_left.x;
    float y = top_left.y;
    const ImVec2 outline[] = {
        ImVec2(x + LOGO_LEFT * size, y + LOGO_TOP * size),
        ImVec2(x + (LOGO_RIGHT - LOGO_CUT) * size, y + LOGO_TOP * size),
        ImVec2(x + LOGO_RIGHT * size, y + (LOGO_TOP + LOGO_CUT) * size),
        ImVec2(x + LOGO_RIGHT * size, y + LOGO_BOTTOM * size),
        ImVec2(x + LOGO_LEFT * size, y + LOGO_BOTTOM * size),
    };
    draw->AddConvexPolyFilled(outline, IM_ARRAYSIZE(outline), colors.accent);
    for (int i = 0; i < LOGO_CONTACTS; i++)
    {
        float left = x + (LOGO_CONTACT_FIRST + (float)i * LOGO_CONTACT_STEP) * size;
        draw->AddRectFilled(
            ImVec2(left, y + LOGO_CONTACT_TOP * size),
            ImVec2(left + LOGO_CONTACT_WIDTH * size, y + LOGO_CONTACT_BOTTOM * size),
            colors.warning);
    }
}

static void draw_title()
{
    ImVec2 size = ImGui::CalcTextSize(TITLE);
    float middle = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() / 2.0f;
    float left = std::max(middle - size.x / 2.0f, gui.title_menus_end);
    float top = ImGui::GetWindowPos().y + gui.title_menus_top +
                (ImGui::GetFrameHeight() - size.y) / 2.0f; // in line with the menus
    ImGui::GetWindowDrawList()->AddText(ImVec2(left, top), theme_colors().accent, TITLE);
}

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
        ImGui::OpenPopup("About AC500 Card");
        gui.show_about = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("About AC500 Card", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }
    ImGui::Text("AC500 Card %s", VERSION_TEXT);
    ImGui::TextUnformatted(
        "Shows what an ABB AC500 V3 memory card would load, and finds the PLC.");
    ImGui::TextUnformatted("Never writes to the card or the PLC. Not made by ABB.");
    ImGui::Spacing();
    if (ImGui::Button("Close"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void draw_toolbar()
{
    const ThemeColors& colors = theme_colors();
    float gap = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(gap);
    std::string open_drive;
    for (const std::string& drive : gui.card_drives)
    {
        std::string label = "SD Card " + drive.substr(0, 2);
        if (tool_button(ToolIcon::CARD, colors.tool_card, label.c_str()))
        {
            open_drive = drive;
        }
        ImGui::SameLine();
    }
    if (tool_button(ToolIcon::FOLDER, colors.tool_open, "Open Folder"))
    {
        pick_card_folder();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!gui.has_card);
    if (tool_button(ToolIcon::RELOAD, colors.tool_reload, "Reload"))
    {
        open_card(gui.card.report.folder, gui.card.report.base);
    }
    ImGui::EndDisabled();
    toolbar_divider();
    bool running = gui.network.running;
    if (tool_button(ToolIcon::SCAN, colors.tool_scan, running ? "Stop Scan" : "Find PLC"))
    {
        gui.page = Page::NETWORK;
        gui.select_page = true;
        if (running)
        {
            network_view_stop(gui.network);
        }
        else
        {
            network_view_scan(gui.network);
        }
    }
    toolbar_divider();
    if (tool_button(ToolIcon::COPY, colors.tool_copy, "Copy Report"))
    {
        copy_report();
    }
    ImGui::SameLine();
    if (tool_button(ToolIcon::GUIDE, colors.tool_guide, "Guide"))
    {
        gui.page = Page::GUIDE;
        gui.select_page = true;
    }
    if (!open_drive.empty())
    {
        open_card(open_drive, "");
        gui.page = Page::CARD;
        gui.select_page = true;
    }
}

// Flat: a coloured icon and a label, with a background only under the mouse.
static bool tool_button(ToolIcon icon, ImU32 color, const char* label)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float height = ImGui::GetFrameHeight();
    ImVec2 text = ImGui::CalcTextSize(label);
    ImVec2 size(height + text.x + style.FramePadding.x * 2.0f, height);
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused())
    {
        ImU32 back = ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive
                                                              : ImGuiCol_ButtonHovered);
        draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), back, style.FrameRounding);
    }
    ImVec2 center(at.x + style.FramePadding.x + height * 0.35f, at.y + height / 2.0f);
    draw_tool_icon(icon, draw, center, height * 0.27f, ImGui::GetColorU32(color));
    draw->AddText(
        ImVec2(at.x + height + style.FramePadding.x * 0.5f, at.y + (height - text.y) / 2.0f),
        ImGui::GetColorU32(ImGuiCol_Text), label);
    return pressed;
}

// half: half the icon's height.
static void draw_tool_icon(ToolIcon icon, ImDrawList* draw, ImVec2 center, float half, ImU32 color)
{
    constexpr float PI = 3.14159265f;
    float x = center.x;
    float y = center.y;
    float line = ICON_LINE * gui.dpi_scale;
    switch (icon)
    {
        case ToolIcon::FOLDER:
            draw->AddRectFilled(ImVec2(x - half * 1.1f, y - half * 0.8f), ImVec2(x, y), color,
                                line);
            draw->AddRectFilled(ImVec2(x - half * 1.1f, y - half * 0.45f),
                                ImVec2(x + half * 1.1f, y + half * 0.8f), color, line);
            break;

        case ToolIcon::CARD:
        {
            const ImVec2 outline[] = {
                ImVec2(x - half * 0.8f, y - half),        ImVec2(x + half * 0.2f, y - half),
                ImVec2(x + half * 0.8f, y - half * 0.4f), ImVec2(x + half * 0.8f, y + half),
                ImVec2(x - half * 0.8f, y + half),
            };
            draw->AddConvexPolyFilled(outline, IM_ARRAYSIZE(outline), color);
            break;
        }

        case ToolIcon::RELOAD:
        {
            float radius = half * 0.8f;
            draw->PathArcTo(center, radius, -PI * 0.15f, PI * 1.45f);
            draw->PathStroke(color, 0, line);
            ImVec2 tip(x + radius * 0.75f, y - radius * 0.95f);
            draw->AddTriangleFilled(ImVec2(tip.x, tip.y),
                                    ImVec2(tip.x - half * 0.8f, tip.y - half * 0.45f),
                                    ImVec2(tip.x - half * 0.8f, tip.y + half * 0.5f), color);
            break;
        }

        case ToolIcon::COPY:
            draw->AddRect(ImVec2(x - half * 0.9f, y - half),
                          ImVec2(x + half * 0.3f, y + half * 0.5f), color, line, 0, line);
            draw->AddRectFilled(ImVec2(x - half * 0.3f, y - half * 0.4f),
                                ImVec2(x + half * 0.9f, y + half), color, line);
            break;

        case ToolIcon::GUIDE: // an open book
            draw->AddRectFilled(ImVec2(x - half, y - half * 0.75f),
                                ImVec2(x - line * 0.5f, y + half * 0.75f), color, line);
            draw->AddRectFilled(ImVec2(x + line * 0.5f, y - half * 0.75f),
                                ImVec2(x + half, y + half * 0.75f), color, line);
            break;

        case ToolIcon::SCAN:
            draw->AddCircle(ImVec2(x - half * 0.2f, y - half * 0.2f), half * 0.7f, color, 0, line);
            draw->AddLine(ImVec2(x + half * 0.35f, y + half * 0.35f), ImVec2(x + half, y + half),
                          color, line * 1.4f);
            break;
    }
}

static void toolbar_divider()
{
    float gap = TOOLBAR_GAP * gui.dpi_scale;
    float inset = ImGui::GetStyle().FramePadding.y;
    ImGui::SameLine(0.0f, gap);
    ImVec2 at = ImGui::GetCursorScreenPos();
    float x = std::floor(at.x - gap / 2.0f);
    ImGui::GetWindowDrawList()->AddLine(ImVec2(x, at.y + inset),
                                        ImVec2(x, at.y + ImGui::GetFrameHeight() - inset),
                                        ImGui::GetColorU32(ImGuiCol_Separator));
}

static void draw_pages()
{
    if (!ImGui::BeginTabBar("pages"))
    {
        return;
    }
    // Everything down to the status bar.
    float height = -(ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f);
    ImGuiTabItemFlags card = gui.select_page && gui.page == Page::CARD
                                 ? ImGuiTabItemFlags_SetSelected
                                 : ImGuiTabItemFlags_None;
    ImGuiTabItemFlags network = gui.select_page && gui.page == Page::NETWORK
                                    ? ImGuiTabItemFlags_SetSelected
                                    : ImGuiTabItemFlags_None;
    ImGuiTabItemFlags guide = gui.select_page && gui.page == Page::GUIDE
                                  ? ImGuiTabItemFlags_SetSelected
                                  : ImGuiTabItemFlags_None;
    gui.select_page = false;
    if (ImGui::BeginTabItem("SD Card", nullptr, card))
    {
        ImGui::BeginChild("card page", ImVec2(0.0f, height));
        if (gui.has_card)
        {
            std::string picked;
            if (card_view_draw(gui.card, gui.dpi_scale, picked))
            {
                open_card(gui.card.report.folder, picked);
            }
        }
        else
        {
            draw_empty_page();
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Network", nullptr, network))
    {
        ImGui::BeginChild("network page", ImVec2(0.0f, height));
        network_view_draw(gui.network, gui.dpi_scale);
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Guide", nullptr, guide))
    {
        ImGui::BeginChild("guide page", ImVec2(0.0f, height));
        guide_view_draw(gui.guide, gui.dpi_scale);
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

static void draw_empty_page()
{
    const char* hint = "Put the PLC's SD card in, or open a folder copied from it.";
    ImVec2 min = ImGui::GetWindowPos();
    ImVec2 max(min.x + ImGui::GetWindowWidth(), min.y + ImGui::GetWindowHeight());
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, theme_colors().viewer);
    theme_draw_pattern(draw, min, max, gui.dpi_scale);
    ImVec2 size = ImGui::CalcTextSize(hint);
    ImVec2 at((min.x + max.x - size.x) / 2.0f, (min.y + max.y - size.y) / 2.0f);
    ImVec2 pad = ImGui::GetStyle().WindowPadding;
    draw->AddRectFilled(ImVec2(at.x - pad.x, at.y - pad.y),
                        ImVec2(at.x + size.x + pad.x, at.y + size.y + pad.y), theme_colors().panel,
                        ImGui::GetStyle().FrameRounding);
    draw->AddText(at, theme_colors().hint, hint);
}

static void draw_status_bar()
{
    std::string left = gui.status;
    if (left.empty())
    {
        left = gui.has_card ? gui.card.report.name + "  " +
                                  std::to_string(gui.card.report.files.size()) + " files"
                            : "No card open";
    }
    float gap = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(gap);
    ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().hint);
    ImGui::TextUnformatted(left.c_str());
    const char* name = APP_NAME_TEXT " " VERSION_TEXT;
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(name).x - gap);
    ImGui::TextUnformatted(name);
    ImGui::PopStyleColor();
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
