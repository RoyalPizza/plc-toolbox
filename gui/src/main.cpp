// The Dear ImGui executable. The shell: one window, the frame loop that is
// also the engine loop, the title row, the toolbar, the status bar, and the two native file
// dialogs. The three pages live in their own files. See docs/gui-design.md section 7.
//
// There is one top-level window and one thread. No docking, no viewports, no
// child windows of our own, and the only dialog in the product is the OS file
// dialog.

#include "engine.hpp"
#include "log.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "icons.hpp"
#include "resource.h"
#include "screenshot.hpp"
#include "stress.hpp"
#include "theme.hpp"
#include "title_bar.hpp"
#include "tag_list.hpp"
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
#include <vector>

#define WINDOW_TITLE L"Suii"
#define WINDOW_CLASS L"SuiiWindow"
#define LOG_FILE_NAME "suii.log"
#define FONT_FILE "C:\\Windows\\Fonts\\segoeui.ttf"
#define JAPANESE_FONT_FILE "C:\\Windows\\Fonts\\YuGothR.ttc" // for the title

constexpr int INPUT_FRAME_MS = 16;   // while someone is using the mouse or keyboard
constexpr int LIVE_FRAME_MS = 50;    // while recording and nobody is
constexpr DWORD LOADING_WAIT_MS = 1; // at most, while a PLC's answers are awaited
constexpr int CARET_FRAME_MS = 250;  // a text box has the focus, so its caret blinks
constexpr int FRAMES_PER_INPUT = 3;  // Dear ImGui settles a click over a few frames
constexpr UINT DRAG_TIMER_ID = 1;
constexpr UINT DRAG_TIMER_MS = 10;
constexpr float FONT_SIZE = 17.0f;
constexpr float ICON_SIZE = 15.0f;
constexpr float ICON_WIDTH = 18.0f; // the same for every icon, so buttons line up
constexpr float EDGE_MARGIN = 8.0f; // of the toolbar and the status bar
constexpr int CLICK_FRAMES = 12;    // from one --click to the next
constexpr int GRAPHICS_RETRY_MS = 1000;
constexpr int WINDOW_WIDTH = 1280;
constexpr int WINDOW_HEIGHT = 800;

struct Click
{
    int x, y;
    int button;       // 0 left, 1 right
    int to_x, to_y;   // where the button comes up
    std::string text; // typed instead
    ImGuiKey key;     // or pressed
    int wait_ms;      // or nothing for so long
};

// What the command line asked for. Mostly for tests and README screenshots.
struct Options
{
    std::string project_path;
    std::string chart;           // selected on open
    std::string screenshot_path; // saved after delay_ms, then the program exits
    int delay_ms = 1000;
    int64_t screenshot_at_ms = 0;
    int page = TAB_CHARTS;
    int mouse_x = -1; // where to pretend the mouse is, for a screenshot of hovering
    int mouse_y = -1;
    std::vector<Click> clicks; // made one after another
    bool record = false;
    bool stress = false; // debug builds only
    unsigned stress_seed = 0;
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
static bool graphics_lost;
static int quit_requested;
static int frames_owed = FRAMES_PER_INPUT;
static bool tags_loading; // a PLC's list of tags
static int64_t last_frame_ms;
static int seen_event_count;
static int64_t recording_since_ms;
static int click_frame;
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

    int tab = ui->tab;
    snprintf(keep, sizeof(keep), "%s", ui->status);
    memset(ui, 0, sizeof(*ui));
    ui->tab = tab;
    snprintf(ui->status, sizeof(ui->status), "%s", keep);

    // The chart editor's fields are not here: they are staged from whichever
    // chart is selected, and chart_edit_id being zero is what loads them.
    ui->chart_refit = 1;
    ui->edit_protocol = PROTO_ABCIP;
    ui->edit_period_ms = 100;
    ui->edit_type = TAG_BOOL;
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

static bool starts_a_letter(char byte)
{
    return ((unsigned char)byte & 0xC0) != 0x80; // UTF-8's other bytes are 10xxxxxx
}

bool ui_fit_name(char* text, int size, float width)
{
    static const char dots[] = "\xE2\x80\xA6"; // one character, an ellipsis
    if (ImGui::CalcTextSize(text).x <= width)
    {
        return false;
    }

    // A quarter of the room for the start, the rest for the end.
    float room = width - ImGui::CalcTextSize(dots).x;
    const char* end = text + strlen(text);
    const char* head_end = text;
    ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), room / 4.0f, 0.0f, text, end, &head_end);
    room -= ImGui::CalcTextSize(text, head_end).x;

    // The shortest cut that fits, by halving.
    const char* low = head_end;
    const char* high = end;
    while (low < high)
    {
        const char* middle = low + (high - low) / 2;
        if (ImGui::CalcTextSize(middle, end).x <= room)
        {
            high = middle;
        }
        else
        {
            low = middle + 1;
        }
    }
    while (low < end && !starts_a_letter(*low))
    {
        low++;
    }

    std::string fitted(text, (size_t)(head_end - text));
    fitted += dots;
    fitted.append(low, end);
    snprintf(text, (size_t)size, "%s", fitted.c_str());
    return true;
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
    LRESULT result = 0;
    if (title_bar_message(hwnd, msg, wparam, lparam, &result))
    {
        return result;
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
#ifndef NDEBUG
    if (stress_is_on())
    {
        stress_dialog_path(saving != 0, path, size);
        return 1;
    }
#endif
    wchar_t chosen[MAX_PATH_CHARS] = {};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = app_window;
    dialog.lpstrFilter = L"Suii project (*.plcproj)\0*.plcproj\0All files (*.*)\0*.*\0";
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
    ui_status(&app_ui, "created %s", ui_project_name(&app_project));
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
    ui_status(&app_ui, "opened %s: %d PLCs, %d groups, %d tags", ui_project_name(&app_project),
              app_project.plc_count, app_project.group_count, app_project.tag_count);
}

static void do_close(void)
{
    project_close(&app_project); // stops the engine if it is running
    ui_reset(&app_ui);
    ui_status(&app_ui, "closed");
}

// ---------------------------------------------------------------------------
//  The shell: title row, toolbar, canvas, status bar. Section 7.3.
// ---------------------------------------------------------------------------

const char* ui_project_name(const Project* project)
{
    static char name[MAX_PATH_CHARS];
    const char* start = project->path;
    for (const char* c = project->path; *c; c++)
    {
        if (*c == '\\' || *c == '/')
        {
            start = c + 1;
        }
    }
    snprintf(name, sizeof(name), "%s", start);
    char* dot = strrchr(name, '.');
    if (dot != nullptr && dot != name)
    {
        *dot = 0;
    }
    return name;
}

static void title_row(void)
{
    if (!ImGui::BeginMenuBar())
    {
        return;
    }
    title_bar_begin();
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
        if (ImGui::MenuItem("Exit") && !options.stress)
        {
            quit_requested = 1;
        }
        ImGui::EndDisabled();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View"))
    {
        const char* pages[] = { "Tags", "Charts", "Health" }; // in TAB_ order
        for (int i = 0; i < 3; i++)
        {
            if (ImGui::MenuItem(pages[i], nullptr, app_ui.tab == i))
            {
                app_ui.tab = i;
            }
        }
        ImGui::Separator();
        bool lanes = !app_ui.chart_together;
        if (ImGui::MenuItem("A lane for each tag", nullptr, &lanes))
        {
            app_ui.chart_together = !lanes;
        }
        ImGui::EndMenu();
    }
    title_bar_end(app_window);
    ImGui::EndMenuBar();
}

static void start_recording(void)
{
    // The PLCs report in as they connect; the ticks do the waiting.
    if (engine_start(&app_project) < 0)
    {
        ui_error(&app_ui);
        return;
    }
    recording_since_ms = plc_monotonic_ms();
    app_ui.chart_paused = 0;
    ui_status(&app_ui, "recording started");
}

// One button for both, always in the same place and the same width.
static void record_button(void)
{
    char label[64] = ICON_RECORD "  Record###record";
    if (app_project.running)
    {
        int seconds = (int)((plc_monotonic_ms() - recording_since_ms) / 1000);
        snprintf(label, sizeof(label), ICON_STOP "  Stop  %d:%02d:%02d###record", seconds / 3600,
                 seconds / 60 % 60, seconds % 60);
    }
    ImGui::BeginDisabled(app_project.db == 0 || app_project.tag_count == 0);
    if (theme_tool_button(label, TOOL_VERMILION, app_project.running != 0,
                          app_project.running          ? "Stop recording"
                          : app_project.tag_count == 0 ? "Add a tag first"
                                                       : "Record every tag in the project"))
    {
        if (app_project.running)
        {
            engine_stop(&app_project);
            ui_status(&app_ui, "recording stopped");
        }
        else
        {
            start_recording();
        }
    }
    ImGui::EndDisabled();
}

static void page_button(const char* label, int tool_color, int page, const char* tooltip)
{
    ImGui::SameLine();
    if (theme_tool_button(label, tool_color, app_ui.tab == page, tooltip))
    {
        app_ui.tab = page;
    }
}

static void toolbar(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float top = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(ui_px(EDGE_MARGIN), top + style.ItemSpacing.y));
    record_button();
    theme_tool_gap();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() - style.ItemSpacing.x); // page_button adds it
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    page_button(ICON_CHART "  Charts", TOOL_MARIGOLD, TAB_CHARTS, "Live and recorded trends");
    page_button(ICON_TAGS "  Tags", TOOL_MINT, TAB_TAGS, "PLCs, tags and their values");
    page_button(ICON_HEALTH "  Health", TOOL_TEAL, TAB_HEALTH, "Check every PLC and tag");
    if (app_project.db != 0)
    {
        theme_tool_gap();
        if (app_ui.tab == TAB_TAGS)
        {
            ui_tags_toolbar(&app_project, &app_ui);
        }
        else if (app_ui.tab == TAB_CHARTS)
        {
            ui_charts_toolbar(&app_project, &app_ui);
        }
        else
        {
            ui_health_toolbar(&app_project, &app_ui);
        }
    }
    ImGui::SetCursorPosY(top + ImGui::GetFrameHeight() + 2.0f * style.ItemSpacing.y);
}

// Left: what the engine is doing, and the last thing that happened. Right: which project.
static void status_bar(void)
{
    // What the engine has to say: a PLC lost or back, a write done or refused.
    if (app_project.event_count != seen_event_count)
    {
        seen_event_count = app_project.event_count;
        ui_status(&app_ui, "%s", app_project.event_text);
    }

    const ThemeColors& colors = theme_colors();
    float gap = ui_px(20.0f);
    char name[MAX_PATH_CHARS + 64];
    snprintf(name, sizeof(name), "%s%sSuii %s",
             app_project.db != 0 ? ui_project_name(&app_project) : "",
             app_project.db != 0 ? "   |   " : "", plc_version());
    float name_x = ImGui::GetWindowWidth() - ImGui::CalcTextSize(name).x - ui_px(EDGE_MARGIN);

    ImGui::SetCursorPosX(ui_px(EDGE_MARGIN));
    if (app_project.running)
    {
        int connected = engine_connected_count(&app_project);
        bool all = connected == app_project.plc_count;
        ImGui::TextColored(colors.fault, ICON_RECORD "  Recording");
        ImGui::SameLine(0.0f, gap);
        ImGui::TextColored(all ? colors.ok : colors.fault, "%d of %d PLC%s connected", connected,
                           app_project.plc_count, app_project.plc_count == 1 ? "" : "s");
        ImGui::SameLine(0.0f, gap);
    }
    if (app_project.db != 0)
    {
        ImGui::Text("%d values recorded", app_project.value_rows);
        ImGui::SameLine(0.0f, gap);
    }

    // A long message stops short of the project's name; hovering shows all of it.
    ImVec2 at = ImGui::GetCursorScreenPos();
    float room = ImGui::GetWindowPos().x + name_x - gap - at.x;
    ImGui::PushClipRect(at, ImVec2(at.x + room, at.y + ImGui::GetTextLineHeight() + 4.0f), true);
    ImGui::TextColored(colors.dim, "%s", app_ui.status);
    bool cut = ImGui::GetItemRectSize().x > room;
    if (cut && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", app_ui.status);
    }
    ImGui::PopClipRect();

    ImGui::SameLine(name_x);
    ImGui::TextUnformatted(name);
    if (app_project.db != 0)
    {
        ImGui::SetItemTooltip("%s", app_project.path);
    }
}

static void welcome(void)
{
    ImVec2 room = ImGui::GetContentRegionAvail();
    ImVec2 size(ui_px(360.0f), ui_px(150.0f));
    ImGui::SetCursorPos(ImVec2((room.x - size.x) / 2.0f, (room.y - size.y) / 2.0f));
    ImGui::BeginChild("welcome", size, ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Record PLC tags and see them on a chart.");
    ImGui::TextColored(theme_colors().dim, "A project is one file: the tags and what they did.");
    ImGui::Spacing();
    if (ImGui::Button(ICON_NEW "  New project...", ImVec2(-1.0f, 0.0f)))
    {
        do_new();
    }
    if (ImGui::Button(ICON_OPEN "  Open project...", ImVec2(-1.0f, 0.0f)))
    {
        do_open();
    }
    ImGui::EndChild();
}

// The page has all of the window between the toolbar and the status bar. The pattern only shows
// when there is nothing to put on it.
static void draw_page(float height)
{
    ImVec2 low = ImGui::GetCursorScreenPos();
    ImVec2 high(low.x + ImGui::GetWindowWidth(), low.y + height);
    if (app_project.db == 0)
    {
        theme_draw_canvas(ImGui::GetWindowDrawList(), low, high, ui_px(1.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
    }

    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f); // nothing to round against
    ImGui::BeginChild("page", ImVec2(high.x - low.x, height));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (app_project.db == 0)
    {
        welcome();
    }
    else if (app_ui.tab == TAB_TAGS)
    {
        ui_tags(&app_project, &app_ui);
    }
    else if (app_ui.tab == TAB_CHARTS)
    {
        ui_charts(&app_project, &app_ui);
    }
    else
    {
        ui_health(&app_project, &app_ui);
    }
    ImGui::EndChild();
    ImGui::SetCursorScreenPos(ImVec2(low.x, high.y));
}

// The mouse the command line asked for, instead of the real one.
static void pretend_mouse(void)
{
#ifndef NDEBUG
    if (stress_is_on())
    {
        stress_frame(&app_project, app_ui.status, app_window);
        quit_requested = plc_monotonic_ms() >= options.screenshot_at_ms ? 1 : 0; // not by Exit
        return;
    }
#endif
    if (options.mouse_x < 0 && options.clicks.empty())
    {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    int step = click_frame / CLICK_FRAMES;
    int phase = click_frame % CLICK_FRAMES;
    if (step < (int)options.clicks.size())
    {
        const Click& click = options.clicks[step];
        static int64_t wait_until_ms;
        if (click.wait_ms > 0)
        {
            wait_until_ms = phase == 0 ? plc_monotonic_ms() + click.wait_ms : wait_until_ms;
            click_frame += phase == 0 || plc_monotonic_ms() >= wait_until_ms ? 1 : 0;
            return;
        }
        if (!click.text.empty() || click.key != ImGuiKey_None)
        {
            if (phase == 0 && click.key == ImGuiKey_None)
            {
                io.AddInputCharactersUTF8(click.text.c_str());
            }
            else if (phase <= 1 && click.key != ImGuiKey_None)
            {
                io.AddKeyEvent(click.key, phase == 0);
            }
            click_frame++;
            return;
        }
        bool moved = phase > CLICK_FRAMES / 3;
        options.mouse_x = moved ? click.to_x : click.x;
        options.mouse_y = moved ? click.to_y : click.y;
        io.AddMousePosEvent((float)options.mouse_x, (float)options.mouse_y);
        if (phase == CLICK_FRAMES / 3 || phase == CLICK_FRAMES * 2 / 3)
        {
            io.AddMouseButtonEvent(click.button, phase == CLICK_FRAMES / 3);
        }
        click_frame++;
        return;
    }
    io.AddMousePosEvent((float)options.mouse_x, (float)options.mouse_y);
}

// Shown on the taskbar.
static void name_window(void)
{
    static std::string shown;
    std::string wanted = "Suii";
    if (app_project.db != 0)
    {
        wanted = std::string(ui_project_name(&app_project)) + " - Suii";
    }
    if (wanted != shown)
    {
        shown = wanted;
        SetWindowTextW(app_window, utf8_to_wide(wanted.c_str()).c_str());
    }
}

static void draw_frame(void)
{
    name_window();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    pretend_mouse();
    ImGui::NewFrame();

    // One ImGui window sized to the viewport. The rows run edge to edge, so it has no
    // padding of its own.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_MenuBar);
    ImGui::PopStyleVar(2);

    title_row();
    ImGui::SetCursorPosY(ImGui::GetFrameHeight());
    toolbar();

    float space = ui_px(5.0f);
    float status_height = ImGui::GetTextLineHeight() + 2.0f * space;
    draw_page(ImGui::GetWindowHeight() - ImGui::GetCursorPosY() - status_height);
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - status_height + space);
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

// The graphics driver was updated, crashed, or went away with a sleeping computer: everything
// made on it is gone, so make it again. Until that works there is no picture, only recording.
static bool graphics_restart(void)
{
    static int64_t next_try_ms;
    if (plc_monotonic_ms() < next_try_ms)
    {
        return false;
    }
    next_try_ms = plc_monotonic_ms() + GRAPHICS_RETRY_MS;

    log_error("the graphics device was lost, starting it again");
    if (graphics_device != nullptr)
    {
        ImGui_ImplDX11_Shutdown();
    }
    destroy_device();
    if (create_device(app_window) < 0)
    {
        destroy_device();
        return false;
    }
    ImGui_ImplDX11_Init(graphics_device, graphics_context);
    resize_width = 0; // the new one has the window's size
    resize_height = 0;
    frames_owed = FRAMES_PER_INPUT;
    graphics_lost = false;
    next_try_ms = 0;
    return true;
}

// Draws one frame if there is anything to draw into.
static void run_frame(void)
{
    if (graphics_lost && !graphics_restart())
    {
        last_frame_ms = plc_monotonic_ms(); // the engine still ticks
        return;
    }
    if (resize_width != 0 && resize_height != 0)
    {
        destroy_target_view();
        // A failure here shows up in Present.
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

    app_ui.more_to_draw = 0;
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
    HRESULT shown = swap_chain->Present(0, 0);
    window_occluded = shown == DXGI_STATUS_OCCLUDED;
    graphics_lost = FAILED(shown) || target_view == nullptr;
#ifndef NDEBUG
    graphics_lost = graphics_lost || (stress_is_on() && stress_loses_graphics());
#endif
}

// How long until the next frame, or INFINITE when nothing on screen can change
// until there is input.
static DWORD ms_until_frame(void)
{
#ifndef NDEBUG
    if (stress_is_on())
    {
        return 0;
    }
#endif
    int interval = INFINITE;
    if (frames_owed > 0 || app_ui.more_to_draw || !options.screenshot_path.empty())
    {
        interval = INPUT_FRAME_MS;
    }
    else if (app_project.running || tags_loading)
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
        bool was_loading = tags_loading;
        tags_loading = tag_lists_tick();
        frames_owed += was_loading && !tags_loading ? 1 : 0; // it is over: show it

        DWORD wait = ms_until_frame();
        if (wait == 0)
        {
            run_frame();
        }
        else if (!app_project.running)
        {
            wait = tags_loading && wait > LOADING_WAIT_MS ? LOADING_WAIT_MS : wait;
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
            options.page = value == "tags"     ? TAB_TAGS
                           : value == "health" ? TAB_HEALTH
                                               : TAB_CHARTS;
        }
        else if (name == "--chart")
        {
            options.chart = value;
        }
        else if (name == "--screenshot")
        {
            options.screenshot_path = value;
        }
        else if (name == "--mouse")
        {
            sscanf_s(value.c_str(), "%d,%d", &options.mouse_x, &options.mouse_y);
        }
        else if (name == "--click") // x,y or x,y,to_x,to_y; with r in front, the right button
        {
            Click click = {};
            click.button = value.rfind("r", 0) == 0 ? 1 : 0;
            int numbers = sscanf_s(value.c_str() + click.button, "%d,%d,%d,%d", &click.x, &click.y,
                                   &click.to_x, &click.to_y);
            if (numbers < 4)
            {
                click.to_x = click.x;
                click.to_y = click.y;
            }
            options.clicks.push_back(click);
        }
        else if (name == "--type")
        {
            Click typing = {};
            typing.text = value;
            options.clicks.push_back(typing);
        }
        else if (name == "--wait")
        {
            Click typing = {};
            typing.wait_ms = atoi(value.c_str());
            options.clicks.push_back(typing);
        }
        else if (name == "--key")
        {
            Click typing = {};
            typing.key = value == "down"    ? ImGuiKey_DownArrow
                         : value == "up"    ? ImGuiKey_UpArrow
                         : value == "enter" ? ImGuiKey_Enter
                                            : ImGuiKey_Escape;
            options.clicks.push_back(typing);
        }
#ifndef NDEBUG
        else if (name == "--stress")
        {
            options.stress = true;
            options.stress_seed = (unsigned)atoi(value.c_str());
        }
#endif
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
    app_ui.tab = options.page;
    if (options.project_path.empty())
    {
        ui_status(&app_ui, "ready");
        return;
    }
    if (project_open(&app_project, options.project_path.c_str()) < 0)
    {
        ui_error(&app_ui);
        return;
    }

    ui_status(&app_ui, "opened %s", ui_project_name(&app_project));
    snprintf(app_ui.sel_chart, sizeof(app_ui.sel_chart), "%s", options.chart.c_str());
    if (options.record)
    {
        start_recording();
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
    log_info("suii %s starting", plc_version());
}

static void load_fonts(void)
{
    ImFontAtlas* fonts = ImGui::GetIO().Fonts;
    if (GetFileAttributesA(FONT_FILE) != INVALID_FILE_ATTRIBUTES)
    {
        fonts->AddFontFromFileTTF(FONT_FILE, FONT_SIZE);
    }
    else
    {
        fonts->AddFontDefault();
    }

    // Both only fill in what the first one lacks.
    ImFontConfig merged;
    merged.MergeMode = true;
    if (GetFileAttributesA(JAPANESE_FONT_FILE) != INVALID_FILE_ATTRIBUTES)
    {
        fonts->AddFontFromFileTTF(JAPANESE_FONT_FILE, FONT_SIZE, &merged);
    }
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(RESOURCE_ICON_FONT), RT_RCDATA);
    HGLOBAL loaded = resource != nullptr ? LoadResource(nullptr, resource) : nullptr;
    void* data = loaded != nullptr ? LockResource(loaded) : nullptr;
    if (data == nullptr)
    {
        log_error("the icon font is missing from the exe");
        return;
    }
    merged.FontDataOwnedByAtlas = false; // resource memory, never freed
    merged.GlyphMinAdvanceX = ICON_WIDTH;
    fonts->AddFontFromMemoryTTF(data, (int)SizeofResource(nullptr, resource), ICON_SIZE, &merged);
}

static void start_imgui(float scale)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr; // we ship no layout and we save none
    load_fonts();
    theme_apply(scale);

    // Rows are stamped in UTC; a trend has to line up with the clock on the wall.
    ImPlot::GetStyle().UseLocalTime = true;
    ImPlot::GetStyle().Use24HourClock = true;

    // Without a margin the highest and lowest values sit on the edge and vanish.
    ImPlot::GetStyle().FitPadding = ImVec2(0.0f, 0.05f);

    // Plots sit straight on their panel, and may get small when there are many lanes.
    ImPlot::PushStyleColor(ImPlotCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImPlot::PushStyleColor(ImPlotCol_PlotBg, ImGui::GetStyle().Colors[ImGuiCol_MenuBarBg]);
    ImPlot::GetStyle().PlotMinSize = ImVec2(50.0f, 20.0f);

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
    window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_ICON1));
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
#ifndef NDEBUG
    if (options.stress)
    {
        stress_start(options.stress_seed);
    }
#endif
    // Apply title_bar's frame (WM_NCCALCSIZE) before the window shows.
    SetWindowPos(app_window, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    open_from_options();
    ShowWindow(app_window, SW_SHOWDEFAULT);
    UpdateWindow(app_window);

    main_loop();

    tag_lists_close();
    project_close(&app_project); // stops recording first
    if (graphics_device != nullptr)
    {
        ImGui_ImplDX11_Shutdown();
    }
    ImGui_ImplWin32_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(app_window);
    UnregisterClassW(WINDOW_CLASS, instance);
    log_info("suii closed");
    return 0;
}
