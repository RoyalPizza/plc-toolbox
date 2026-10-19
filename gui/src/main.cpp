// The Dear ImGui executable. The shell: one window, the frame loop that is
// also the engine loop, the menu bar, the run control, the tab bar, the status
// bar, and the two native file dialogs. The three pages live in their own
// files. See docs/gui-design.md section 7.
//
// There is one top-level window and one thread. No docking, no viewports, no
// child windows of our own, and the only dialog in the product is the OS file
// dialog.

#include "engine.h"
#include "plc.h"
#include "project.h"
#include "ui.h"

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

#define FRAME_MS      16
#define WINDOW_TITLE  "PLC Toolbox"

// The whole application. Two globals and nothing else on the heap.
static Project g_project;
static Ui      g_ui;

static HWND                    g_hwnd;
static ID3D11Device           *g_device;
static ID3D11DeviceContext    *g_context;
static IDXGISwapChain         *g_swap_chain;
static ID3D11RenderTargetView *g_target_view;
static UINT                    g_resize_w, g_resize_h;
static int                     g_occluded;
static int                     g_quit;

// ---------------------------------------------------------------------------
//  Ui lifetime and the status line. Section 7.7: every failure lands here and
//  nowhere else.
// ---------------------------------------------------------------------------

// The status line survives a reset, because the reason for the reset is
// usually what it is about to say.
void ui_reset(Ui *ui)
{
    char keep[sizeof(ui->status)];

    snprintf(keep, sizeof(keep), "%s", ui->status);
    memset(ui, 0, sizeof(*ui));
    snprintf(ui->status, sizeof(ui->status), "%s", keep);

    // The chart editor's fields are not here: they are staged from whichever
    // chart is selected, and chart_edit_id being zero is what loads them.
    ui->new_plc_protocol    = PROTO_SIM;
    ui->new_group_period_ms = 1000;
    ui->new_tag_type        = TAG_INT;
}

void ui_status(Ui *ui, const char *fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    vsnprintf(ui->status, sizeof(ui->status), fmt, args);
    va_end(args);
}

void ui_error(Ui *ui)
{
    ui_status(ui, "%s", plc_last_error());
}

// ---------------------------------------------------------------------------
//  Direct3D 11. Straight out of the Dear ImGui Win32 example, which is the
//  point of using the backends that ship with it.
// ---------------------------------------------------------------------------

static void create_target_view(void)
{
    ID3D11Texture2D *back_buffer = 0;

    g_swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (!back_buffer)
        return;
    g_device->CreateRenderTargetView(back_buffer, 0, &g_target_view);
    back_buffer->Release();
}

static void destroy_target_view(void)
{
    if (g_target_view) {
        g_target_view->Release();
        g_target_view = 0;
    }
}

static int create_device(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd;

    memset(&sd, 0, sizeof(sd));
    sd.BufferCount                        = 2;
    sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator   = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags                              = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow                       = hwnd;
    sd.SampleDesc.Count                   = 1;
    sd.Windowed                           = TRUE;
    sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL       got;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0,
                                               levels, 2, D3D11_SDK_VERSION, &sd,
                                               &g_swap_chain, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_WARP, 0, 0,
                                           levels, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swap_chain, &g_device, &got, &g_context);
    if (hr != S_OK)
        return -1;

    create_target_view();
    return 0;
}

static void destroy_device(void)
{
    destroy_target_view();
    if (g_swap_chain) { g_swap_chain->Release(); g_swap_chain = 0; }
    if (g_context)    { g_context->Release();    g_context = 0; }
    if (g_device)     { g_device->Release();     g_device = 0; }
}

// ---------------------------------------------------------------------------
//  Window.
// ---------------------------------------------------------------------------

// Copied out of imgui_impl_win32.h, where it sits inside a #if 0 so the header
// does not have to drag in windows.h. The backend expects every application to
// paste this line.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg,
                                                            WPARAM wparam, LPARAM lparam);

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
        return 1;

    switch (msg) {
    case WM_SIZE:
        // Queued, not resized here: WM_SIZE arrives inside the modal loop the
        // OS runs while the user drags, and rebuilding the swap chain there
        // fights with the frame we are not drawing.
        if (wparam != SIZE_MINIMIZED) {
            g_resize_w = (UINT)LOWORD(lparam);
            g_resize_h = (UINT)HIWORD(lparam);
        }
        return 0;

    case WM_SYSCOMMAND:
        if ((wparam & 0xfff0) == SC_KEYMENU)    // no ALT menu
            return 0;
        break;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

// PeekMessage, never GetMessage: the loop cannot block here or the engine
// stops ticking (section 7.2).
static void pump_messages(void)
{
    MSG msg;

    while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
        if (msg.message == WM_QUIT)
            g_quit = 1;
    }
}

// ---------------------------------------------------------------------------
//  File dialogs. Section 7.8: the platform's own, and the filename is the
//  project name. The Linux halves replace these two calls and nothing else,
//  which is why the #ifdef will have one place to live.
// ---------------------------------------------------------------------------

static int dialog_project_path(int saving, char *path, int size)
{
    OPENFILENAMEA ofn;
    char          buf[MAX_PATH_CHARS];
    BOOL          ok;

    buf[0] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = g_hwnd;
    ofn.lpstrFilter = "PLC Toolbox project (*.plcproj)\0*.plcproj\0All files (*.*)\0*.*\0";
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = sizeof(buf);
    ofn.lpstrDefExt = "plcproj";        // appended when the typed name has none

    // The save dialog's own overwrite prompt is what makes project_create
    // overwriting without asking safe here and dangerous in the CLI.
    if (saving) {
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ok = GetSaveFileNameA(&ofn);
    } else {
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ok = GetOpenFileNameA(&ofn);
    }
    if (!ok)
        return 0;                       // cancelled, which is not a failure

    snprintf(path, (size_t)size, "%s", buf);
    return 1;
}

static void do_new(void)
{
    char path[MAX_PATH_CHARS];

    if (!dialog_project_path(1, path, sizeof(path)))
        return;

    project_close(&g_project);
    ui_reset(&g_ui);

    if (project_create(&g_project, path) < 0) {
        ui_error(&g_ui);
        return;
    }
    ui_status(&g_ui, "created %s", g_project.path);
}

static void do_open(void)
{
    char path[MAX_PATH_CHARS];

    if (!dialog_project_path(0, path, sizeof(path)))
        return;

    project_close(&g_project);
    ui_reset(&g_ui);

    if (project_open(&g_project, path) < 0) {
        ui_error(&g_ui);
        return;
    }
    ui_status(&g_ui, "opened %s -- %d PLCs, %d groups, %d tags",
              g_project.path, g_project.plc_count, g_project.group_count,
              g_project.tag_count);
}

static void do_close(void)
{
    project_close(&g_project);          // stops the engine if it is running
    ui_reset(&g_ui);
    ui_status(&g_ui, "closed");
}

// ---------------------------------------------------------------------------
//  The shell: menu bar, run control, tab bar, status bar.
// ---------------------------------------------------------------------------

static void menu_bar(void)
{
    if (!ImGui::BeginMenuBar())
        return;

    if (ImGui::BeginMenu("File")) {
        // All four are disabled while recording. A project cannot be swapped
        // out from under a running engine, and the alternative is stopping it
        // behind the user's back.
        ImGui::BeginDisabled(g_project.running != 0);

        if (ImGui::MenuItem("New..."))
            do_new();
        if (ImGui::MenuItem("Open..."))
            do_open();
        if (ImGui::MenuItem("Close", 0, false, g_project.db != 0))
            do_close();
        ImGui::Separator();
        if (ImGui::MenuItem("Exit"))
            g_quit = 1;

        ImGui::EndDisabled();
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

static void run_control(void)
{
    int have_project = (g_project.db != 0);

    ImGui::BeginDisabled(!have_project || g_project.tag_count == 0);
    if (!g_project.running) {
        if (ImGui::Button("Record")) {
            // No auto-stop budget: this button is what stops it (section 7.2).
            // Zero PLCs connected is a valid answer -- the tick loop retries.
            int n = engine_start(&g_project, 0);
            if (n < 0)
                ui_error(&g_ui);
            else
                ui_status(&g_ui, "recording -- %d of %d connected", n, g_project.plc_count);
        }
    } else {
        if (ImGui::Button("Stop")) {
            engine_stop(&g_project);
            ui_status(&g_ui, "stopped");
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::TextUnformatted(have_project ? g_project.path : "(no project)");
}

static void status_bar(void)
{
    char rows[32];
    int  connected = 0;

    for (int i = 0; i < g_project.plc_count; i++)
        if (g_project.plcs[i].connected)
            connected++;

    // A query per frame, deliberately, like everything else the GUI shows
    // (section 7.4).
    int n = g_project.db ? project_value_count(&g_project) : 0;
    if (n < 0)
        snprintf(rows, sizeof(rows), "?");
    else
        snprintf(rows, sizeof(rows), "%d", n);

    ImGui::Separator();
    ImGui::Text("%s  |  %d/%d connected  |  %s rows  |  %s",
                g_project.running ? "running" : "stopped",
                connected, g_project.plc_count, rows, g_ui.status);
}

static void draw_frame(void)
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    // One ImGui window sized to the viewport, so the OS window frame is the
    // only frame on screen (section 7.3).
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin(WINDOW_TITLE, 0,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus |
                 ImGuiWindowFlags_MenuBar);

    menu_bar();
    run_control();

    // The body is everything between the run control and the status bar, so
    // the status bar's separator and line come out of the height first.
    ImGui::BeginChild("body", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()));

    if (ImGui::BeginTabBar("pages")) {
        if (ImGui::BeginTabItem("Tags")) {
            g_ui.tab = TAB_TAGS;
            ui_tags(&g_project, &g_ui);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Charts")) {
            g_ui.tab = TAB_CHARTS;
            ui_charts(&g_project, &g_ui);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Health")) {
            g_ui.tab = TAB_HEALTH;
            ui_health(&g_project, &g_ui);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    status_bar();
    ImGui::End();

    ImGui::Render();

    const float clear[4] = { 0.10f, 0.11f, 0.13f, 1.0f };
    g_context->OMSetRenderTargets(1, &g_target_view, 0);
    g_context->ClearRenderTargetView(g_target_view, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// ---------------------------------------------------------------------------
//  Entry point and the loop of section 7.2. The engine ticks at its own rate
//  and the frame is a passenger: many ticks pass between two frames, and a
//  frame draws whatever is true when it runs.
// ---------------------------------------------------------------------------

int WINAPI WinMain(HINSTANCE instance, HINSTANCE prev, LPSTR cmdline, int show)
{
    (void)prev;
    (void)cmdline;
    (void)show;

    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
                      MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXA wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_CLASSDC;
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = instance;
    wc.hCursor       = LoadCursor(0, IDC_ARROW);
    wc.lpszClassName = "PlcToolboxWindow";
    RegisterClassExA(&wc);

    g_hwnd = CreateWindowA(wc.lpszClassName, WINDOW_TITLE, WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT,
                           (int)(1280 * scale), (int)(800 * scale),
                           0, 0, instance, 0);
    if (!g_hwnd) {
        MessageBoxA(0, "Cannot create the window.", WINDOW_TITLE, MB_ICONERROR);
        return 1;
    }

    if (create_device(g_hwnd) < 0) {
        destroy_device();
        DestroyWindow(g_hwnd);
        UnregisterClassA(wc.lpszClassName, instance);
        MessageBoxA(0, "Cannot create a Direct3D 11 device.", WINDOW_TITLE, MB_ICONERROR);
        return 1;
    }

    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename  = 0;                // we ship no layout and we save none

    ImGui::StyleColorsDark();
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleDpi = scale;

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    ui_reset(&g_ui);

    // A project named on the command line opens straight away; otherwise the
    // status bar says how to get one.
    if (__argc > 1) {
        if (project_open(&g_project, __argv[1]) < 0)
            ui_error(&g_ui);
        else
            ui_status(&g_ui, "opened %s", g_project.path);
    } else {
        ui_status(&g_ui, "no project open -- File > New or File > Open");
    }

    int64_t next_frame_ms = 0;

    while (!g_quit) {
        pump_messages();
        if (g_quit)
            break;

        if (g_project.running)
            engine_tick(&g_project);    // sleeps 1 ms itself when nothing is due

        if (g_resize_w != 0 && g_resize_h != 0) {
            destroy_target_view();
            g_swap_chain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            create_target_view();
        }

        int64_t now = plc_monotonic_ms();
        if (now >= next_frame_ms) {
            next_frame_ms = now + FRAME_MS;

            // Minimized, or the screen is locked: there is nothing to draw
            // into, but the engine above still ticks.
            if (g_occluded &&
                g_swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
                continue;
            g_occluded = 0;

            draw_frame();

            // Present(0, 0), never Present(1, 0). Vsync would block up to a
            // whole frame and stall the tick behind the display; we throttle
            // drawing ourselves against the monotonic clock instead.
            HRESULT hr = g_swap_chain->Present(0, 0);
            g_occluded = (hr == DXGI_STATUS_OCCLUDED);
        } else if (!g_project.running) {
            // Nothing to tick, so park until input arrives or the next frame
            // is due. Idle cost is one static frame at 60 Hz.
            MsgWaitForMultipleObjects(0, 0, FALSE, (DWORD)(next_frame_ms - now), QS_ALLINPUT);
        }
    }

    project_close(&g_project);

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();

    destroy_device();
    DestroyWindow(g_hwnd);
    UnregisterClassA(wc.lpszClassName, instance);
    return 0;
}
