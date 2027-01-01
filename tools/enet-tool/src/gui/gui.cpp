// PLC Enet Tool - GUI entry point (Dear ImGui, Win32 + DX11)
//
// One window: adapter bar, tabs, status bar. The tabs live in gui_<tab>.cpp (see gui.hpp).
// Every feature is a library start/poll/stop struct; poll_features() runs them once per frame.
// Design: docs/enet-tool-design.md section 6.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "net.hpp"
#include "raw.hpp"
#include "arp.hpp"
#include "ini.hpp"
#include "trace.hpp"
#include "gui.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ---------------------------------------------------------------------------------------------
// Direct3D (from imgui's example_win32_directx11)

static ID3D11Device           *g_device;
static ID3D11DeviceContext    *g_context;
static IDXGISwapChain         *g_swap_chain;
static ID3D11RenderTargetView *g_render_target;
static bool                    g_occluded;
static UINT                    g_resize_width, g_resize_height;

static void create_render_target(void)
{
    ID3D11Texture2D *back_buffer = NULL;
    g_swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    g_device->CreateRenderTargetView(back_buffer, NULL, &g_render_target);
    back_buffer->Release();
}

static void cleanup_render_target(void)
{
    if (g_render_target)
    {
        g_render_target->Release();
        g_render_target = NULL;
    }
}

static bool create_device(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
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
    D3D_FEATURE_LEVEL       level;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 2, D3D11_SDK_VERSION,
                                               &sd, &g_swap_chain, &g_device, &level, &g_context);
    trace("gui", "D3D11CreateDeviceAndSwapChain (hardware): hr 0x%08lX", (unsigned long)hr);
    if (hr == DXGI_ERROR_UNSUPPORTED)   // no GPU driver: software renderer
    {
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &g_swap_chain, &g_device, &level, &g_context);
        trace("gui", "D3D11CreateDeviceAndSwapChain (WARP software renderer): hr 0x%08lX", (unsigned long)hr);
    }
    if (hr != S_OK)
        return false;
    trace("gui", "Direct3D 11 ready, feature level 0x%04X", (unsigned)level);

    create_render_target();
    return true;
}

static void cleanup_device(void)
{
    cleanup_render_target();
    if (g_swap_chain) { g_swap_chain->Release(); g_swap_chain = NULL; }
    if (g_context)    { g_context->Release();    g_context = NULL; }
    if (g_device)     { g_device->Release();     g_device = NULL; }
}

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam))
        return TRUE;

    switch (msg)
    {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_resize_width  = (UINT)LOWORD(lParam);
        g_resize_height = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)   // no ALT menu
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------------------------
// shared helpers (gui.hpp)

const ImVec4 COLOR_OK    = ImVec4(0.45f, 0.85f, 0.45f, 1.0f);
const ImVec4 COLOR_WARN  = ImVec4(0.95f, 0.80f, 0.30f, 1.0f);
const ImVec4 COLOR_ERROR = ImVec4(0.95f, 0.45f, 0.45f, 1.0f);
const ImVec4 COLOR_MUTED = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);

const ImGuiTableFlags TABLE_FLAGS = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                    ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;

static NetAdapter  g_adapters[NET_MAX_ADAPTERS];
static int         g_adapter_count;
static int         g_nic = -1;         // selected adapter, index into g_adapters
static bool        g_npcap;
static const char *g_select_tab;       // tab to switch to next frame, or NULL

const NetAdapter *gui_nic(void)
{
    return (g_nic >= 0 && g_nic < g_adapter_count) ? &g_adapters[g_nic] : NULL;
}

bool gui_npcap(void)
{
    return g_npcap;
}

bool gui_same_subnet(const NetAdapter *a, uint32_t ip)
{
    return (ip & a->mask) == (a->ip & a->mask);
}

void gui_select_tab(const char *name)
{
    g_select_tab = name;
}

const char *ip_str(uint32_t ip)
{
    static char buffers[8][16];
    static int  next;
    char       *b = buffers[next++ & 7];
    net_ip_to_string(ip, b, 16);
    return b;
}

const char *mac_str(const uint8_t *mac)
{
    static char buffers[8][20];
    static int  next;
    char       *b = buffers[next++ & 7];
    net_mac_to_string(mac, 6, b, 20);
    return b;
}

void copy_text(char *dst, int cap, const char *src)
{
    snprintf(dst, cap, "%s", src);
}

void help_marker(const char *text)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    ImGui::SetItemTooltip("%s", text);
}

void row_context_menu(const char *id, uint32_t ip, const uint8_t *mac)
{
    if (!ImGui::BeginPopupContextItem(id))
        return;

    if (ip && ImGui::MenuItem("Read TCP/IP settings"))
        device_read(ip_str(ip));
    if (ip && ImGui::MenuItem("Disable BOOTP/DHCP..."))
        device_confirm_disable(ip_str(ip));
    if (ip && ImGui::MenuItem("Discover this IP (unicast)"))
    {
        gui_select_tab("Discover");
        discover_start(ip_str(ip));
    }
    if (mac && ImGui::MenuItem("Probe as this MAC"))
    {
        gui_select_tab("Probe");
        probe_set_mac(mac_str(mac));
    }
    ImGui::Separator();
    if (ip && ImGui::MenuItem("Copy IP"))
        ImGui::SetClipboardText(ip_str(ip));
    if (mac && ImGui::MenuItem("Copy MAC"))
        ImGui::SetClipboardText(mac_str(mac));
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------------------------
// features

static void poll_features(void)
{
    discover_poll();
    device_poll();
    bootp_poll();
    arp_poll();
    probe_poll();
}

// Stops everything bound to the current adapter (before switching adapters, and on exit).
static void stop_all(void)
{
    discover_stop();
    device_stop();
    bootp_stop();
    arp_stop();
    probe_stop();
}

// ---------------------------------------------------------------------------------------------
// adapters

// Refreshes the list, keeping the selection (by GUID + IP) when it's still there.
static void refresh_adapters(const char *prefer_guid)
{
    char     keep_guid[64] = "";
    uint32_t keep_ip = 0;
    if (prefer_guid)
        copy_text(keep_guid, sizeof(keep_guid), prefer_guid);
    else if (gui_nic())
    {
        copy_text(keep_guid, sizeof(keep_guid), gui_nic()->guid);
        keep_ip = gui_nic()->ip;
    }

    int count = net_list_adapters(g_adapters, NET_MAX_ADAPTERS);
    if (count < 0)
    {
        log_msg("Can't list network adapters: %s", net_last_error());
        count = 0;
    }
    g_adapter_count = count;
    g_nic = -1;

    for (int i = 0; i < count && g_nic < 0; i++)
    {
        if (strcmp(g_adapters[i].guid, keep_guid) == 0 && (!keep_ip || g_adapters[i].ip == keep_ip))
            g_nic = i;
    }
    for (int i = 0; i < count && g_nic < 0; i++)
    {
        if (strcmp(g_adapters[i].guid, keep_guid) == 0)
            g_nic = i;
    }
}

static void adapter_bar(void)
{
    const NetAdapter *a = gui_nic();
    char              preview[256] = "(no adapter)";
    if (a)
        snprintf(preview, sizeof(preview), "%s   %s/%s", a->name, ip_str(a->ip), ip_str(a->mask));

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Adapter");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30);
    if (ImGui::BeginCombo("##adapter", preview))
    {
        for (int i = 0; i < g_adapter_count; i++)
        {
            char label[400];
            snprintf(label, sizeof(label), "%s   %s/%s   %s   (%s)##%d", g_adapters[i].name, ip_str(g_adapters[i].ip),
                     ip_str(g_adapters[i].mask), mac_str(g_adapters[i].mac), g_adapters[i].description, i);
            if (ImGui::Selectable(label, i == g_nic) && i != g_nic)
            {
                trace("gui", "adapter changed to index %d (%s)", i, g_adapters[i].guid);
                stop_all();
                g_nic = i;
                log_msg("Adapter: %s (%s).", g_adapters[i].name, ip_str(g_adapters[i].ip));
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh"))
    {
        refresh_adapters(NULL);
        log_msg("Adapters refreshed: %d up with IPv4.", g_adapter_count);
    }
    ImGui::SetItemTooltip("Re-read the adapter list, e.g. after plugging in a cable.");

    ImGui::SameLine(0, ImGui::GetFontSize() * 2);
    ImGui::AlignTextToFramePadding();
    if (g_npcap)
        ImGui::TextColored(COLOR_OK, "Npcap %s", raw_version());
    else
    {
        ImGui::TextColored(COLOR_MUTED, "Npcap not installed (ARP tab needs it)");
        ImGui::SameLine();
        ImGui::TextLinkOpenURL("npcap.com", "https://npcap.com");
    }

    if (!gui_nic())
        ImGui::TextColored(COLOR_WARN, "Pick the adapter that's cabled to the device. Only up adapters with an IPv4 address are listed.");
}

// ---------------------------------------------------------------------------------------------
// settings (plc_enet_tool.ini next to the exe, docs/enet-tool-design.md section 6.9)

static wchar_t g_settings_path[MAX_PATH];

static void settings_path(void)
{
    GetModuleFileNameW(NULL, g_settings_path, MAX_PATH);
    wchar_t *slash = wcsrchr(g_settings_path, L'\\');
    if (slash)
        slash[1] = 0;
    wcscat_s(g_settings_path, MAX_PATH, L"plc_enet_tool.ini");
}

static bool settings_load(Ini *ini)
{
    ini_clear(ini);
    FILE *f = NULL;
    if (_wfopen_s(&f, g_settings_path, L"rb") != 0 || !f)
        return false;

    static char text[16384];
    int         len = (int)fread(text, 1, sizeof(text), f);
    fclose(f);
    bool ok = ini_parse(ini, text, len);
    trace("gui", "settings loaded: %d bytes, %d entries", len, ini->count);
    for (int i = 0; i < ini->count; i++)
        trace("gui", "  [%s] %s = %s", ini->entries[i].section, ini->entries[i].key, ini->entries[i].value);
    return ok;
}

static void settings_save(const Ini *ini)
{
    static char text[16384];
    int         len = ini_format(ini, text, sizeof(text));
    if (len < 0)
        return;

    // write a temp file, then swap it in, so a crash can't leave half a file
    wchar_t temp[MAX_PATH];
    swprintf_s(temp, MAX_PATH, L"%s.tmp", g_settings_path);

    FILE *f = NULL;
    if (_wfopen_s(&f, temp, L"wb") != 0 || !f)
    {
        trace("gui", "settings not saved: can't create %ls", temp);
        return;                        // folder not writable: settings just aren't kept
    }
    bool ok = fwrite(text, 1, len, f) == (size_t)len;
    ok = (fclose(f) == 0) && ok;
    if (ok && MoveFileExW(temp, g_settings_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        trace("gui", "settings saved to %ls (%d bytes)", g_settings_path, len);
    else
    {
        trace("gui", "settings not saved (write ok %d, error %lu)", ok, GetLastError());
        DeleteFileW(temp);
    }
}

// ---------------------------------------------------------------------------------------------
// the window

static bool begin_tab(const char *name)
{
    ImGuiTabItemFlags flags = 0;
    if (g_select_tab && strcmp(g_select_tab, name) == 0)
    {
        flags = ImGuiTabItemFlags_SetSelected;
        g_select_tab = NULL;
    }
    return ImGui::BeginTabItem(name, NULL, flags);
}

static void draw_ui(void)
{
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                               ImGuiWindowFlags_NoBringToFrontOnFocus);

    adapter_bar();
    ImGui::Separator();

    // leave room for the status bar
    float status_height = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::BeginChild("body", ImVec2(0, -status_height));
    if (ImGui::BeginTabBar("tabs"))
    {
        if (begin_tab("Discover"))   { discover_tab(); ImGui::EndTabItem(); }
        if (begin_tab("BOOTP/DHCP")) { bootp_tab();    ImGui::EndTabItem(); }
        if (begin_tab("Device"))     { device_tab();   ImGui::EndTabItem(); }
        if (begin_tab("ARP"))        { arp_tab();      ImGui::EndTabItem(); }
        if (begin_tab("Probe"))      { probe_tab();    ImGui::EndTabItem(); }
        if (begin_tab("Log"))        { log_tab();      ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    device_popups();

    // status bar
    ImGui::Separator();
    ImGui::TextUnformatted(log_status());
    char running[128] = "";
    if (bootp_running())
        strcat_s(running, sizeof(running), "BOOTP server on   ");
    if (arp_listening())
        strcat_s(running, sizeof(running), "ARP listening   ");
    if (discover_running() || arp_scanning() || probe_running() || device_running())
        strcat_s(running, sizeof(running), "working...");
    if (running[0])
    {
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(running).x - ImGui::GetStyle().WindowPadding.x);
        ImGui::TextColored(COLOR_OK, "%s", running);
    }

    ImGui::End();
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PSTR szCmdLine, int iCmdShow)
{
    (void)hPrevInstance;
    (void)szCmdLine;

    trace_open_next_to_exe("plc_enet_tool (GUI)");

    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    trace("gui", "Dear ImGui %s, DPI scale %.2f", IMGUI_VERSION, scale);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.style         = CS_CLASSDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"PlcEnetTool";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"PLC Enet Tool", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              (int)(1200 * scale), (int)(750 * scale), NULL, NULL, hInstance, NULL);

    if (!create_device(hwnd))
    {
        cleanup_device();
        MessageBoxW(NULL, L"Couldn't start Direct3D 11.", L"PLC Enet Tool", MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, iCmdShow);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = NULL;                          // fixed layout, nothing to save

    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    style.FontSizeBase = 16.0f;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    char font[MAX_PATH];
    GetWindowsDirectoryA(font, MAX_PATH);
    strcat_s(font, sizeof(font), "\\Fonts\\segoeui.ttf");
    if (io.Fonts->AddFontFromFileTTF(font))
        trace("gui", "font: %s", font);
    else
    {
        trace("gui", "font %s not loaded, using the built-in font", font);
        io.Fonts->AddFontDefault();
    }

    // library + settings
    bool net_ok = net_init();
    g_npcap = raw_init();
    settings_path();

    static Ini settings;
    settings_load(&settings);
    bootp_load_settings(&settings);
    refresh_adapters(ini_get(&settings, "gui", "adapter", ""));
    if (!gui_nic() && g_adapter_count == 1)
        g_nic = 0;

    log_msg("PLC Enet Tool started. %d adapter(s) up with IPv4. Npcap %s.", g_adapter_count,
            g_npcap ? "available" : "not installed (ARP tab disabled)");
    if (!net_ok)
        log_msg("Windows networking didn't start, so nothing here will work: %s", net_last_error());
    if (trace_on())
        log_msg("Detailed trace for troubleshooting: %ls", trace_path());
    if (gui_nic())
        log_msg("Adapter: %s (%s).", gui_nic()->name, ip_str(gui_nic()->ip));

    bool done = false;
    while (!done)
    {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                done = true;
        }
        if (done)
            break;

        // the network keeps running while the window is minimized
        poll_features();

        if (g_occluded && g_swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
        {
            Sleep(10);
            continue;
        }
        g_occluded = false;

        if (g_resize_width != 0 && g_resize_height != 0)
        {
            cleanup_render_target();
            g_swap_chain->ResizeBuffers(0, g_resize_width, g_resize_height, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_width = g_resize_height = 0;
            create_render_target();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        draw_ui();

        ImGui::Render();
        const float clear[4] = { 0.06f, 0.06f, 0.06f, 1.0f };
        g_context->OMSetRenderTargets(1, &g_render_target, NULL);
        g_context->ClearRenderTargetView(g_render_target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_swap_chain->Present(1, 0);  // vsync paces the loop
        g_occluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    trace("gui", "window closed, shutting down");
    stop_all();

    // save the basics (never assignments)
    if (gui_nic())
        ini_set(&settings, "gui", "adapter", gui_nic()->guid);
    bootp_save_settings(&settings);
    settings_save(&settings);

    net_shutdown();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_device();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    trace("gui", "exit");
    trace_close();
    return 0;
}
