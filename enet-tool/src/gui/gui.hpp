// PLC Enet Tool - GUI: what the tab files share
//
// gui.cpp            WinMain, Direct3D, main loop, adapter bar, settings, shared helpers
// gui_log.cpp        log (Log tab + status bar)
// gui_discover.cpp   Discover tab       (ListIdentity)
// gui_bootp.cpp      BOOTP/DHCP tab     (commissioning server)
// gui_device.cpp     Device tab         (CIP: read settings, Disable BOOTP/DHCP)
// gui_arp.cpp        ARP tab            (Npcap)
// gui_probe.cpp      Probe tab          (BOOTP probe)
//
// Each tab file owns its state and has: <tab>_poll() (every frame), <tab>_stop() (adapter change / exit),
// <tab>_tab() (draws the tab). Design: docs/enet-tool-design.md section 6.

#ifndef GUI_HPP
#define GUI_HPP

#include <stdint.h>
#include "imgui.h"
#include "net.hpp"
#include "ini.hpp"

// colors: they only mean status
extern const ImVec4 COLOR_OK;
extern const ImVec4 COLOR_WARN;
extern const ImVec4 COLOR_ERROR;
extern const ImVec4 COLOR_MUTED;

extern const ImGuiTableFlags TABLE_FLAGS;

// gui.cpp: adapter and shared helpers
const NetAdapter *gui_nic(void);                    // selected adapter, or NULL
bool              gui_npcap(void);                  // Npcap loaded
bool              gui_same_subnet(const NetAdapter *a, uint32_t ip);
void              gui_select_tab(const char *name); // switch tabs next frame
const char       *ip_str(uint32_t ip);              // for one ImGui call; rotates a few buffers
const char       *mac_str(const uint8_t *mac);
void              copy_text(char *dst, int cap, const char *src);
void              help_marker(const char *text);
void              row_context_menu(const char *id, uint32_t ip, const uint8_t *mac);  // right-click actions

// gui_log.cpp
void        log_msg(const char *fmt, ...);          // adds to the Log tab; first line goes to the status bar
const char *log_status(void);
void        log_tab(void);

// gui_discover.cpp
void discover_start(const char *target);            // NULL or "" = broadcast
bool discover_running(void);
void discover_poll(void);
void discover_stop(void);
void discover_tab(void);

// gui_bootp.cpp
bool bootp_running(void);
void bootp_poll(void);
void bootp_stop(void);
void bootp_tab(void);
void bootp_load_settings(const Ini *ini);
void bootp_save_settings(Ini *ini);

// gui_device.cpp
void device_read(const char *ip);                   // Read TCP/IP settings (switches to the Device tab)
void device_confirm_disable(const char *ip);        // asks, then Disable BOOTP/DHCP
bool device_running(void);
void device_poll(void);
void device_stop(void);
void device_tab(void);
void device_popups(void);                           // the confirmation popup, drawn every frame

// gui_arp.cpp
bool arp_listening(void);
bool arp_scanning(void);
void arp_poll(void);
void arp_stop(void);
void arp_tab(void);

// gui_probe.cpp
void probe_set_mac(const char *mac);
bool probe_running(void);
void probe_poll(void);
void probe_stop(void);
void probe_tab(void);

#endif
