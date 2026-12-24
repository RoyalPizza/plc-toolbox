// The Dear ImGui executable. The shell: one window, the frame loop that is
// also the engine loop, the menu bar, the run control, the tab bar, the status
// bar, and the two native file dialogs. The three pages live in their own
// files. See docs/gui-design.md section 7.
//
// There is one top-level window and one thread. No docking, no viewports, no
// child windows of our own, and the only dialog in the product is the OS file
// dialog.

#include "engine.hpp"
#include "log.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "screenshot.hpp"
#include "theme.hpp"
#include "ui.hpp"
#include "utf8.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "implot.h"

#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#define WINDOW_TITLE L"PLC Toolbox"
#define WINDOW_CLASS L"PlcToolboxWindow"
#define LOG_FILE_NAME "plcgui.log"
#define FONT_FILE "C:\\Windows\\Fonts\\segoeui.ttf"

constexpr int INPUT_FRAME_MS = 16;  // while someone is using the mouse or keyboard
constexpr int LIVE_FRAME_MS = 50;   // while recording and nobody is
constexpr int CARET_FRAME_MS = 250; // a text box has the focus, so its caret blinks
constexpr int FRAMES_PER_INPUT = 3; // Dear ImGui settles a click over a few frames
constexpr UINT DRAG_TIMER_ID = 1;
constexpr UINT DRAG_TIMER_MS = 10;
constexpr float FONT_SIZE = 17.0f;
constexpr int WINDOW_WIDTH = 1280;
constexpr int WINDOW_HEIGHT = 800;

// What the command line asked for. Mostly for tests and README screenshots.
struct Options
{
    std::string project_path;
    std::string chart; // selected on open
    std::string plc;   // with group, selected on the Tags page
    std::string group;
    std::string screenshot_path; // saved after delay_ms, then the program exits
    int delay_ms = 1000;
    int64_t screenshot_at_ms = 0;
    int page = TAB_TAGS;
    int mouse_x = -1; // where to pretend the mouse is, for a screenshot of hovering
    int mouse_y = -1;
    bool record = false;
};

// The whole application. Two globals and nothing else on the heap.
static Project app_project;
static Ui app_ui;

static HWND app_window;
static ID3D11Device* graphics_device;
static ID3D11DeviceContext* graphics_context;
static IDXGISwapChain* swap_chain;
static ID3D11RenderTargetView* target_view;
static UINT resize_width, resize_height;
static int window_occluded;
static int quit_requested;
static int frames_owed = FRAMES_PER_INPUT;
static int64_t last_frame_ms;
static int seen_event_count;
static Options options;

static void run_frame(void);

// ---------------------------------------------------------------------------
//  Ui lifetime and the status line. Section 7.7: every failure lands here and
//  nowhere else.
// ---------------------------------------------------------------------------

// The status line survives a reset, because the reason for the reset is
// usually what it is about to say.
void ui_reset(Ui* ui)
{
    char keep[sizeof(ui->status)];

    snprintf(keep, sizeof(keep), "%s", ui->status);
    memset(ui, 0, sizeof(*ui));
    snprintf(ui->status, sizeof(ui->status), "%s", keep);

    // The chart editor's fields are not here: they are staged from whichever
    // chart is selected, and chart_edit_id being zero is what loads them.
    ui->chart_refit = 1;
    ui->new_plc_protocol = PROTO_SIM;
    ui->new_group_period_ms = 1000;
    ui->new_tag_type = TAG_INT;
}

void ui_status(Ui* ui, const char* fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    vsnprintf(ui->status, sizeof(ui->status), fmt, args);
    va_end(args);
}

float ui_px(float pixels)
{
    return pixels * ImGui::GetStyle().FontScaleDpi;
}

void ui_error(Ui* ui)
{
    log_error("%s", plc_last_error());
    ui_status(ui, "%s", plc_last_error());
}

// ---------------------------------------------------------------------------
//  Direct3D 11. Straight out of the Dear ImGui Win32 example, which is the
//  point of using the backends that ship with it.
// ---------------------------------------------------------------------------

static void create_target_view(void)
{
    ID3D11Texture2D* back_buffer = 0;

    swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (!back_buffer)
    {
        return;
    }
    graphics_device->CreateRenderTargetView(back_buffer, 0, &target_view);
    back_buffer->Release();
}

static void destroy_target_view(void)
{
    if (target_view)
    {
        target_view->Release();
        target_view = 0;
    }
}

static int create_device(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd;

    memset(&sd, 0, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &swap_chain,
                                               &graphics_device, &got, &graphics_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)
    {
        hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_WARP, 0, 0, levels, 2,
                                           D3D11_SDK_VERSION, &sd, &swap_chain, &graphics_device,
                                           &got, &graphics_context);
    }
    if (hr != S_OK)
    {
        return -1;
    }

    create_target_view();
    return 0;
}

static void destroy_device(void)
{
    destroy_target_view();
    if (swap_chain)
    {
        swap_chain->Release();
        swap_chain = 0;
    }
    if (graphics_context)
    {
        graphics_context->Release();
        graphics_context = 0;
    }
    if (graphics_device)
    {
        graphics_device->Release();
        graphics_device = 0;
    }
}

// ---------------------------------------------------------------------------
//  Window.
// ---------------------------------------------------------------------------

// Copied out of imgui_impl_win32.h, where it sits inside a #if 0 so the header
// does not have to drag in windows.h. The backend expects every application to
// paste this line.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
    {
        return 1;
    }

    switch (msg)
    {
        case WM_SIZE:
            // Queued, not resized here: WM_SIZE arrives inside the modal loop the
            // OS runs while the user drags, and rebuilding the swap chain there
            // fights with the frame we are not drawing.
            if (wparam != SIZE_MINIMIZED)
            {
                resize_width = (UINT)LOWORD(lparam);
                resize_height = (UINT)HIWORD(lparam);
            }
            return 0;

        // Dragging or resizing the window runs Windows' own message loop until the button
        // comes up. Without the timer, recording would stop for as long as that takes.
        case WM_ENTERSIZEMOVE:
            SetTimer(hwnd, DRAG_TIMER_ID, DRAG_TIMER_MS, nullptr);
            return 0;

        case WM_EXITSIZEMOVE:
            KillTimer(hwnd, DRAG_TIMER_ID);
            return 0;

        case WM_TIMER:
            engine_tick(&app_project);
            frames_owed = 1;
            run_frame();
            return 0;

        case WM_SYSCOMMAND:
            if ((wparam & 0xfff0) == SC_KEYMENU) // no ALT menu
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

// PeekMessage, never GetMessage: the loop cannot block here or the engine
// stops ticking (section 7.2). Any message may change what is on screen.
static void pump_messages(void)
{
    MSG msg;

    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        frames_owed = FRAMES_PER_INPUT;
        if (msg.message == WM_QUIT)
        {
            quit_requested = 1;
        }
    }
}

// ---------------------------------------------------------------------------
//  File dialogs. Section 7.8: the platform's own, and the filename is the
//  project name. The Linux halves replace these two calls and nothing else,
//  which is why the #ifdef will have one place to live.
// ---------------------------------------------------------------------------

static int dialog_project_path(int saving, char* path, int size)
{
    wchar_t chosen[MAX_PATH_CHARS] = {};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = app_window;
    dialog.lpstrFilter = L"PLC Toolbox project (*.plcproj)\0*.plcproj\0All files (*.*)\0*.*\0";
    dialog.lpstrFile = chosen;
    dialog.nMaxFile = MAX_PATH_CHARS;
    dialog.lpstrDefExt = L"plcproj"; // appended when the typed name has none
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    // The save dialog's own overwrite prompt is what makes project_create
    // overwriting without asking safe here and dangerous in the CLI.
    dialog.Flags |= saving ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST;
    BOOL ok = saving ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!ok)
    {
        return 0; // cancelled, which is not a failure
    }

    std::string narrow = utf8_from_wide(chosen);
    if ((int)narrow.size() >= size)
    {
        plc_set_error("that path is too long");
        ui_error(&app_ui);
        return 0;
    }
    snprintf(path, (size_t)size, "%s", narrow.c_str());
    return 1;
}

static void do_new(void)
{
    char path[MAX_PATH_CHARS];

    if (!dialog_project_path(1, path, sizeof(path)))
    {
        return;
    }

    project_close(&app_project);
    ui_reset(&app_ui);

    if (project_create(&app_project, path) < 0)
    {
        ui_error(&app_ui);
        return;
    }
    ui_status(&app_ui, "created %s", app_project.path);
}

static void do_open(void)
{
    char path[MAX_PATH_CHARS];

    if (!dialog_project_path(0, path, sizeof(path)))
    {
        return;
    }

    project_close(&app_project);
    ui_reset(&app_ui);

    if (project_open(&app_project, path) < 0)
    {
        ui_error(&app_ui);
        return;
    }
    ui_status(&app_ui, "opened %s -- %d PLCs, %d groups, %d tags", app_project.path,
              app_project.plc_count, app_project.group_count, app_project.tag_count);
}

static void do_close(void)
{
    project_close(&app_project); // stops the engine if it is running
    ui_reset(&app_ui);
    ui_status(&app_ui, "closed");
}

// ---------------------------------------------------------------------------
//  The shell: menu bar, run control, tab bar, status bar.
// ---------------------------------------------------------------------------

static void menu_bar(void)
{
    if (!ImGui::BeginMenuBar())
    {
        return;
    }

    if (ImGui::BeginMenu("File"))
    {
        // All four are disabled while recording. A project cannot be swapped
        // out from under a running engine, and the alternative is stopping it
        // behind the user's back.
        ImGui::BeginDisabled(app_project.running != 0);

        if (ImGui::MenuItem("New..."))
        {
            do_new();
        }
        if (ImGui::MenuItem("Open..."))
        {
            do_open();
        }
        if (ImGui::MenuItem("Close", 0, false, app_project.db != 0))
        {
            do_close();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Exit"))
        {
            quit_requested = 1;
        }

        ImGui::EndDisabled();
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

static void run_control(void)
{
    int have_project = (app_project.db != 0);

    ImGui::BeginDisabled(!have_project || app_project.tag_count == 0);
    if (!app_project.running)
    {
        if (ImGui::Button("Record"))
        {
            // This button is what stops it again (section 7.2). The PLCs report in
            // as they connect; the ticks do the waiting.
            if (engine_start(&app_project) < 0)
            {
                ui_error(&app_ui);
            }
            else
            {
                app_ui.chart_paused = 0;
                ui_status(&app_ui, "recording");
            }
        }
    }
    else
    {
        if (ImGui::Button("Stop"))
        {
            engine_stop(&app_project);
            ui_status(&app_ui, "stopped");
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::TextUnformatted(have_project ? app_project.path : "(no project)");
}

static void status_bar(void)
{
    // What the engine has to say: a PLC lost or back, a write done or refused.
    if (app_project.event_count != seen_event_count)
    {
        seen_event_count = app_project.event_count;
        ui_status(&app_ui, "%s", app_project.event_text);
    }

    ImGui::Separator();
    ImGui::Text("%s  |  %d/%d connected  |  %d rows  |  %s",
                app_project.running ? "recording" : "stopped",
                engine_connected_count(&app_project), app_project.plc_count,
                app_project.value_rows, app_ui.status);
}

// Opens the page the command line named, on the first frame only.
static ImGuiTabItemFlags tab_flags(int page)
{
    return last_frame_ms == 0 && page == options.page ? ImGuiTabItemFlags_SetSelected : 0;
}

static void draw_frame(void)
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (options.mouse_x >= 0)
    {
        ImGui::GetIO().AddMousePosEvent((float)options.mouse_x, (float)options.mouse_y);
    }
    ImGui::NewFrame();

    // One ImGui window sized to the viewport, so the OS window frame is the
    // only frame on screen (section 7.3).
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_MenuBar);

    menu_bar();
    run_control();

    // The body is everything between the run control and the status bar, so
    // the status bar's separator and line come out of the height first.
    ImGui::BeginChild("body", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()));

    if (ImGui::BeginTabBar("pages"))
    {
        if (ImGui::BeginTabItem("Tags", nullptr, tab_flags(TAB_TAGS)))
        {
            app_ui.tab = TAB_TAGS;
            ui_tags(&app_project, &app_ui);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Charts", nullptr, tab_flags(TAB_CHARTS)))
        {
            app_ui.tab = TAB_CHARTS;
            ui_charts(&app_project, &app_ui);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Health", nullptr, tab_flags(TAB_HEALTH)))
        {
            app_ui.tab = TAB_HEALTH;
            ui_health(&app_project, &app_ui);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    status_bar();
    ImGui::End();

    ImGui::Render();

    const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f }; // the window covers all of it
    graphics_context->OMSetRenderTargets(1, &target_view, 0);
    graphics_context->ClearRenderTargetView(target_view, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// ---------------------------------------------------------------------------
//  Entry point and the loop of section 7.2. The engine ticks at its own rate
//  and the frame is a passenger: many ticks pass between two frames, and a
//  frame draws whatever is true when it runs.
// ---------------------------------------------------------------------------

// Draws one frame if there is anything to draw into.
static void run_frame(void)
{
    if (resize_width != 0 && resize_height != 0)
    {
        destroy_target_view();
        swap_chain->ResizeBuffers(0, resize_width, resize_height, DXGI_FORMAT_UNKNOWN, 0);
        resize_width = 0;
        resize_height = 0;
        create_target_view();
    }

    if (frames_owed > 0)
    {
        frames_owed--;
    }

    // Minimized, or the screen is locked. The engine still ticks.
    if (window_occluded && swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
    {
        last_frame_ms = plc_monotonic_ms();
        return;
    }

    draw_frame();
    last_frame_ms = plc_monotonic_ms();

    if (!options.screenshot_path.empty() && last_frame_ms >= options.screenshot_at_ms)
    {
        screenshot_save(graphics_device, graphics_context, swap_chain,
                        options.screenshot_path.c_str());
        quit_requested = 1;
    }

    // Present(0, 0), never Present(1, 0). Vsync would block up to a whole frame
    // and stall the tick behind the display.
    window_occluded = swap_chain->Present(0, 0) == DXGI_STATUS_OCCLUDED;
}

// How long until the next frame, or INFINITE when nothing on screen can change
// until there is input.
static DWORD ms_until_frame(void)
{
    int interval = INFINITE;
    if (frames_owed > 0 || !options.screenshot_path.empty())
    {
        interval = INPUT_FRAME_MS;
    }
    else if (app_project.running)
    {
        interval = LIVE_FRAME_MS;
    }
    else if (ImGui::GetIO().WantTextInput)
    {
        interval = CARET_FRAME_MS;
    }
    if (interval == (int)INFINITE)
    {
        return INFINITE;
    }

    int64_t wait = last_frame_ms + interval - plc_monotonic_ms();
    return wait > 0 ? (DWORD)wait : 0;
}

static void main_loop(void)
{
    while (!quit_requested)
    {
        pump_messages();
        if (quit_requested)
        {
            break;
        }

        engine_tick(&app_project); // returns at once unless recording

        DWORD wait = ms_until_frame();
        if (wait == 0)
        {
            run_frame();
        }
        else if (!app_project.running)
        {
            MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }
}

static bool read_options(void)
{
    for (int i = 1; i < __argc; i++)
    {
        std::string name = utf8_from_wide(__wargv[i]);
        if (name.rfind("--", 0) != 0)
        {
            options.project_path = name;
            continue;
        }
        if (name == "--record")
        {
            options.record = true;
            continue;
        }

        std::string value = i + 1 < __argc ? utf8_from_wide(__wargv[++i]) : "";
        if (name == "--page")
        {
            options.page = value == "charts"   ? TAB_CHARTS
                           : value == "health" ? TAB_HEALTH
                                               : TAB_TAGS;
        }
        else if (name == "--chart")
        {
            options.chart = value;
        }
        else if (name == "--plc")
        {
            options.plc = value;
        }
        else if (name == "--group")
        {
            options.group = value;
        }
        else if (name == "--screenshot")
        {
            options.screenshot_path = value;
        }
        else if (name == "--mouse")
        {
            sscanf_s(value.c_str(), "%d,%d", &options.mouse_x, &options.mouse_y);
        }
        else if (name == "--delay")
        {
            options.delay_ms = atoi(value.c_str());
        }
        else
        {
            log_error("unknown option %s", name.c_str());
            return false;
        }
    }
    return true;
}

static void open_from_options(void)
{
    ui_reset(&app_ui);
    if (options.project_path.empty())
    {
        ui_status(&app_ui, "no project open -- File > New or File > Open");
        return;
    }
    if (project_open(&app_project, options.project_path.c_str()) < 0)
    {
        ui_error(&app_ui);
        return;
    }

    ui_status(&app_ui, "opened %s", app_project.path);
    snprintf(app_ui.sel_chart, sizeof(app_ui.sel_chart), "%s", options.chart.c_str());
    snprintf(app_ui.sel_plc, sizeof(app_ui.sel_plc), "%s", options.plc.c_str());
    snprintf(app_ui.sel_group, sizeof(app_ui.sel_group), "%s", options.group.c_str());
    if (options.record && engine_start(&app_project) < 0)
    {
        ui_error(&app_ui);
    }
}

// Next to the exe, where someone reporting a problem will find it.
static void open_log(void)
{
    wchar_t exe_path[MAX_PATH_CHARS] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH_CHARS);
    std::string folder = utf8_from_wide(exe_path);
    folder.resize(folder.find_last_of('\\') + 1);
    log_open_file((folder + LOG_FILE_NAME).c_str());
    log_info("plcgui %s starting", plc_version());
}

static void start_imgui(float scale)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr; // we ship no layout and we save none
    if (GetFileAttributesA(FONT_FILE) != INVALID_FILE_ATTRIBUTES)
    {
        io.Fonts->AddFontFromFileTTF(FONT_FILE, FONT_SIZE);
    }
    theme_apply(scale);

    // Rows are stamped in UTC; a trend has to line up with the clock on the wall.
    ImPlot::GetStyle().UseLocalTime = true;
    ImPlot::GetStyle().Use24HourClock = true;

    // Without a margin the highest and lowest values sit on the edge and vanish.
    ImPlot::GetStyle().FitPadding = ImVec2(0.0f, 0.05f);

    ImGui_ImplWin32_Init(app_window);
    ImGui_ImplDX11_Init(graphics_device, graphics_context);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    open_log();
    if (!read_options())
    {
        return 1;
    }
    options.screenshot_at_ms = plc_monotonic_ms() + options.delay_ms;

    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = wnd_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&window_class);

    app_window = CreateWindowW(WINDOW_CLASS, WINDOW_TITLE, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                               CW_USEDEFAULT, (int)(WINDOW_WIDTH * scale),
                               (int)(WINDOW_HEIGHT * scale), nullptr, nullptr, instance, nullptr);
    if (app_window == nullptr || create_device(app_window) < 0)
    {
        log_error("cannot create the window or its Direct3D 11 device");
        MessageBoxW(nullptr, L"Cannot create the window or its Direct3D 11 device.", WINDOW_TITLE,
                    MB_ICONERROR);
        destroy_device();
        return 1;
    }

    start_imgui(scale);
    open_from_options();
    ShowWindow(app_window, SW_SHOWDEFAULT);
    UpdateWindow(app_window);

    main_loop();

    project_close(&app_project); // stops recording first
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(app_window);
    UnregisterClassW(WINDOW_CLASS, instance);
    log_info("plcgui closed");
    return 0;
}
