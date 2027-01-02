// The Tags page: one tree over the whole page. PLCs hold groups, groups hold tags, and every
// row has its live value or state beside it. Rows are edited where they stand. See
// docs/gui-design.md section 7.4.
//
// Nothing about the shape of a project may change while connections are open (section 3.6),
// so adding, editing and deleting are off while recording, and writing is on only then.

#include "engine.hpp"
#include "icons.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "protocol.hpp"
#include "tag_list.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define TYPE_WIDTH 125.0f
#define VALUE_WIDTH 135.0f
#define STATE_WIDTH 95.0f
#define WRITE_WIDTH 145.0f
#define BUTTONS_WIDTH 100.0f
#define FILTER_WIDTH 260.0f
#define SUGGEST_ROWS 12
#define SUGGEST_MIN_WIDTH 620.0f
#define SUGGEST_TYPE_WIDTH 190.0f

// The live values for every tag, refilled once per frame by one query (section 7.4).
// Scratch, not state: nothing here survives the frame.
static Value live_values[MAX_TAGS];
static unsigned char live_have[MAX_TAGS];

static TagSearch suggestions;   // for ui->suggest_text
static float suggestions_width; // of the longest name among them

// What the frame asked for, done once the page has finished drawing: every change reloads the
// project's arrays, and the rest of the frame is holding indices into them.
struct TagAction
{
    bool save;
    bool remove;
    int write_tag; // index, -1 for nothing
};

// ---------------------------------------------------------------------------
//  Starting to add or edit. One row at a time, held by database id.
// ---------------------------------------------------------------------------

static void begin_new(Ui* ui, int kind, int parent_id)
{
    ui->edit_kind = kind;
    ui->edit_id = 0;
    ui->edit_parent = parent_id;
    ui->edit_focus = 1;
    ui->edit_name[0] = 0;
    ui->edit_address[0] = 0;
    ui->suggest_open = 1;
    ui->suggest_loaded_ms = -1; // look again
}

static void begin_edit(Project* project, Ui* ui, int kind, int index)
{
    begin_new(ui, kind, 0);
    if (kind == ROW_PLC)
    {
        const Plc* plc = &project->plcs[index];
        ui->edit_id = plc->id;
        ui->edit_protocol = plc->protocol;
        snprintf(ui->edit_name, sizeof(ui->edit_name), "%s", plc->name);
        snprintf(ui->edit_address, sizeof(ui->edit_address), "%s", plc->address);
    }
    else if (kind == ROW_GROUP)
    {
        const Group* g = &project->groups[index];
        ui->edit_id = g->id;
        ui->edit_period_ms = g->period_ms;
        snprintf(ui->edit_name, sizeof(ui->edit_name), "%s", g->name);
    }
    else
    {
        const Tag* t = &project->tags[index];
        ui->edit_id = t->id;
        ui->edit_type = t->type;
        snprintf(ui->edit_name, sizeof(ui->edit_name), "%s", t->name);
    }
}

static int index_of(const Project* project, int kind, int id)
{
    int count = kind == ROW_PLC     ? project->plc_count
                : kind == ROW_GROUP ? project->group_count
                                    : project->tag_count;
    for (int i = 0; i < count; i++)
    {
        int found = kind == ROW_PLC     ? project->plcs[i].id
                    : kind == ROW_GROUP ? project->groups[i].id
                                        : project->tags[i].id;
        if (found == id)
        {
            return i;
        }
    }
    return -1;
}

static bool is_editing(const Ui* ui, int kind, int id)
{
    return ui->edit_kind == kind && ui->edit_id == id;
}

static bool is_adding_to(const Ui* ui, int kind, int parent_id)
{
    return ui->edit_kind == kind && ui->edit_id == 0 && ui->edit_parent == parent_id;
}

// ---------------------------------------------------------------------------
//  Choosing from the tags that the PLC has. Typing a name by hand needs none of it.
// ---------------------------------------------------------------------------

// The PLC of the tag being added or edited, or null when its tags can't be listed.
static const Plc* edited_plc(const Project* project, const Ui* ui)
{
    int group = ui->edit_kind != ROW_TAG ? -1 : index_of(project, ROW_GROUP, ui->edit_parent);
    if (ui->edit_kind == ROW_TAG && ui->edit_id != 0)
    {
        int tag = index_of(project, ROW_TAG, ui->edit_id);
        group = tag < 0 ? -1 : project->tags[tag].group_index;
    }
    const Plc* plc = group < 0 ? nullptr : &project->plcs[project->groups[group].plc_index];
    return plc != nullptr && plc->protocol == PROTO_ABCIP ? plc : nullptr;
}

static bool is_in_project(const Project* project, const Plc* plc, const std::string& name)
{
    std::string key = tag_list_key(name.c_str());
    for (int i = 0; i < project->tag_count; i++)
    {
        const Tag& tag = project->tags[i];
        if (&project->plcs[project->groups[tag.group_index].plc_index] == plc &&
            tag.name[0] !=
                0 && // the last letter first: this is asked for every row of every frame
            tolower((unsigned char)tag.name[strlen(tag.name) - 1]) == key.back() &&
            tag_list_key(tag.name) == key)
        {
            return true;
        }
    }
    return false;
}

static void fill_in_name(Ui* ui, const std::string& name)
{
    snprintf(ui->edit_name, sizeof(ui->edit_name), "%s", name.c_str());
    ui->edit_focus = 1;
    ui->caret_to_end = 1;
    ui->suggest_open = 1;
}

// A value is added at once. What holds others is opened, to choose inside it.
static void take_suggestion(Ui* ui, const TagMatch& match, TagAction* act)
{
    if (match.next != 0)
    {
        fill_in_name(ui, match.name + match.next);
        return;
    }
    fill_in_name(ui, match.name);
    if (match.tag_type >= 0)
    {
        ui->edit_type = match.tag_type;
        act->save = true;
    }
}

static void update_suggestions(Ui* ui, const TagList* list)
{
    bool typed = strcmp(ui->suggest_text, ui->edit_name) != 0;
    if (!typed && ui->suggest_loaded_ms == list->loaded_ms)
    {
        return;
    }
    snprintf(ui->suggest_text, sizeof(ui->suggest_text), "%s", ui->edit_name);
    ui->suggest_loaded_ms = list->loaded_ms;
    ui->suggest_scroll = 1;
    tag_list_search(list, ui->edit_name, &suggestions);
    // Enter takes the best one, but only when something was typed that it could be the best of.
    size_t length = strlen(ui->edit_name);
    suggestions_width = 0.0f;
    for (const TagMatch& match : suggestions.matches)
    {
        float wide = ImGui::CalcTextSize(match.name.c_str()).x;
        suggestions_width = wide > suggestions_width ? wide : suggestions_width;
    }
    bool exact = length == 0 || ui->edit_name[length - 1] == '.' || suggestions.tag_type >= 0;
    ui->suggest_at = exact || suggestions.matches.empty() ? -1 : 0;
    if (suggestions.tag_type >= 0)
    {
        ui->edit_type = suggestions.tag_type;
    }
}

// How the list itself is doing, with the button that goes with it.
static void draw_list_state(const Plc* plc, const TagList* list)
{
    const ThemeColors& colors = theme_colors();
    ImGui::AlignTextToFramePadding();
    if (list != nullptr && list->lister != nullptr)
    {
        ImGui::Text("Loading the tags of %s: %d so far", plc->name,
                    (int)bulk_lister_tags(list->lister).size());
        ImGui::SameLine();
        ImGui::BeginDisabled(list->stopping);
        if (ImGui::Button("Stop"))
        {
            tag_list_stop(plc->address);
        }
        ImGui::EndDisabled();
        return;
    }
    if (list != nullptr && !list->error.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(colors.fault, "%s", list->error.c_str());
        ImGui::PopTextWrapPos();
    }
    if (list == nullptr || list->loaded_ms == 0)
    {
        if (ImGui::Button("Load tags"))
        {
            tag_list_load(plc->address);
        }
        ImGui::SameLine();
        ImGui::TextColored(colors.dim, "to choose from what %s has. Or type a name.", plc->name);
        return;
    }
    time_t seconds = (time_t)(list->loaded_ms / 1000);
    struct tm local = {};
    localtime_s(&local, &seconds);
    char found[32] = "";
    if (suggestions.found > 0)
    {
        snprintf(found, sizeof(found), "%d found in ", suggestions.found);
    }
    ImGui::TextColored(colors.dim, "%s%d tags, loaded at %02d:%02d", found, (int)list->tags.size(),
                       local.tm_hour, local.tm_min);
    ImGui::SameLine();
    if (ImGui::Button("Load again"))
    {
        tag_list_load(plc->address);
    }
    ImGui::SameLine();
    ImGui::TextColored(colors.dim, "Enter adds   Esc closes this");
}

static void draw_matches(const Project* project, Ui* ui, const Plc* plc, TagAction* act)
{
    const ThemeColors& colors = theme_colors();
    int count = (int)suggestions.matches.size();
    float row = ImGui::GetTextLineHeightWithSpacing();
    int rows = count < SUGGEST_ROWS ? count : SUGGEST_ROWS;
    ImGui::BeginChild("matches", ImVec2(0.0f, row * (float)rows + ui_px(2.0f)));
    float width = ImGui::GetContentRegionAvail().x;
    float type_x = width - ui_px(SUGGEST_TYPE_WIDTH);
    ImGuiListClipper clipper;
    clipper.Begin(count, row);
    if (ui->suggest_scroll && ui->suggest_at >= 0)
    {
        clipper.IncludeItemByIndex(ui->suggest_at);
    }
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
        {
            const TagMatch& match = suggestions.matches[i];
            bool added = is_in_project(project, plc, match.name);
            bool useful = match.next != 0 || (match.tag_type >= 0 && !added);
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  useful ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : colors.dim);
            float x = ImGui::GetCursorPosX();
            if (ImGui::Selectable("##match", i == ui->suggest_at))
            {
                take_suggestion(ui, match, act);
            }
            bool hovered = ImGui::IsItemHovered();
            if (i == ui->suggest_at && ui->suggest_scroll)
            {
                ImGui::SetScrollHereY(0.5f);
                ui->suggest_scroll = 0;
            }
            char fitted[MAX_NAME + 32];
            snprintf(fitted, sizeof(fitted), "%s%s", match.name.c_str(),
                     match.next == '['   ? "[ ]"
                     : match.next == '.' ? "."
                                         : "");
            bool cut = ui_fit_name(fitted, sizeof(fitted), type_x - ui_px(12.0f));
            ImGui::SameLine(x);
            ImGui::TextUnformatted(fitted);
            ImGui::SameLine(type_x);
            ImGui::TextColored(colors.dim, "%s%s", match.type.c_str(),
                               added                                   ? "  in the project"
                               : match.next == 0 && match.tag_type < 0 ? "  can't be trended"
                                                                       : "");
            ImGui::PopStyleColor();
            if (cut && hovered)
            {
                ImGui::SetTooltip("%s", match.name.c_str());
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

// Under the name being typed. A window of its own, so that it lies over the rows below.
static void draw_suggest_panel(const Project* project, Ui* ui, const Plc* plc, ImVec2 low,
                               ImVec2 high, TagAction* act)
{
    const TagList* list = tag_list_find(plc->address);
    bool loaded = list != nullptr && list->loaded_ms != 0;
    ImVec2 room = ImGui::GetMainViewport()->Size;
    float width =
        ui_px(SUGGEST_MIN_WIDTH) > high.x - low.x ? ui_px(SUGGEST_MIN_WIDTH) : high.x - low.x;
    float wanted = loaded ? suggestions_width + ui_px(SUGGEST_TYPE_WIDTH + 50.0f) : 0.0f;
    width = wanted > width ? wanted : width;
    width = width > room.x - low.x ? room.x - low.x : width;
    bool above = high.y > room.y * 0.6f;
    ImGui::SetNextWindowPos(ImVec2(low.x, above ? low.y : high.y), ImGuiCond_Always,
                            ImVec2(0.0f, above ? 1.0f : 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(8.0f), ui_px(6.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, ui_px(1.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoScrollbar;
    ImGui::Begin("##suggestions", nullptr, flags);
    if (loaded)
    {
        if (!suggestions.note.empty())
        {
            bool wrong = suggestions.known == TagKnown::DOUBTFUL;
            ImGui::TextColored(wrong ? theme_colors().fault : theme_colors().dim, "%s",
                               suggestions.note.c_str());
        }
        if (!suggestions.matches.empty())
        {
            draw_matches(project, ui, plc, act);
        }
        else if (suggestions.note.empty() && ui->edit_name[0] != 0)
        {
            ImGui::TextColored(theme_colors().dim, suggestions.tag_type >= 0
                                                       ? "Enter adds it."
                                                       : "The PLC has no such tag.");
        }
        ImGui::Separator();
    }
    draw_list_state(plc, list);
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

static int on_name_typed(ImGuiInputTextCallbackData* data)
{
    Ui* ui = (Ui*)data->UserData;
    if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
    {
        ui->suggest_at += data->EventKey == ImGuiKey_DownArrow ? 1 : -1;
        int last = (int)suggestions.matches.size() - 1;
        ui->suggest_at = ui->suggest_at > last ? last : ui->suggest_at < -1 ? -1 : ui->suggest_at;
        ui->suggest_scroll = 1;
        ui->suggest_open = 1;
    }
    else if (ui->caret_to_end && data->BufTextLen > 0)
    {
        data->CursorPos = data->BufTextLen;
        data->SelectionStart = data->SelectionEnd = data->CursorPos;
        ui->caret_to_end = 0;
    }
    return 0;
}

// The name box of a tag, and the suggestions under it. Returns whether to save what is typed.
static bool draw_tag_name(const Project* project, Ui* ui, const char* hint, TagAction* act)
{
    const Plc* plc = edited_plc(project, ui);
    const TagList* list = plc != nullptr ? tag_list_find(plc->address) : nullptr;
    bool loaded = list != nullptr && list->loaded_ms != 0;
    bool shown = plc != nullptr && ui->suggest_open;
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue |
                                      ImGuiInputTextFlags_CallbackAlways |
                                      ImGuiInputTextFlags_CallbackHistory; // the arrow keys
    bool entered = ImGui::InputTextWithHint("##name", hint, ui->edit_name, sizeof(ui->edit_name),
                                            flags, on_name_typed, ui);
    ImVec2 low = ImGui::GetItemRectMin();
    ImVec2 high = ImGui::GetItemRectMax();

    // Escape closes the suggestions first. The box puts back what was there before typing, so
    // that is undone.
    if (shown && loaded && ImGui::IsKeyPressed(ImGuiKey_Escape) && !suggestions.matches.empty())
    {
        fill_in_name(ui, ui->suggest_text);
        ui->suggest_open = 0;
        return false;
    }
    if (!shown)
    {
        ui->suggest_open = strcmp(ui->suggest_text, ui->edit_name) != 0;
        return entered;
    }
    if (loaded)
    {
        update_suggestions(ui, list);
    }
    draw_suggest_panel(project, ui, plc, low, high, act);
    if (entered && loaded && ui->suggest_at >= 0 &&
        ui->suggest_at < (int)suggestions.matches.size())
    {
        take_suggestion(ui, suggestions.matches[ui->suggest_at], act);
        return false;
    }
    return entered;
}

// On the PLC's own row: the same button, and how many tags are there to choose from.
static void draw_load_button(const Plc* plc)
{
    const TagList* list = tag_list_find(plc->address);
    bool loading = list != nullptr && list->lister != nullptr;
    char label[48] = "Load tags";
    if (loading)
    {
        snprintf(label, sizeof(label), "%d...###load", (int)bulk_lister_tags(list->lister).size());
    }
    else if (list != nullptr && list->loaded_ms != 0)
    {
        snprintf(label, sizeof(label), "%d tags###load", (int)list->tags.size());
    }
    bool failed = list != nullptr && !list->error.empty();
    const char* tip = loading  ? "Loading the PLC's tags. Click to stop"
                      : failed ? list->error.c_str()
                               : "Load the PLC's tags, to choose from while adding them";
    if (theme_tool_button(label, failed ? TOOL_VERMILION : TOOL_TEAL, false, tip))
    {
        loading ? tag_list_stop(plc->address) : tag_list_load(plc->address);
    }
}

// ---------------------------------------------------------------------------
//  Rows.
// ---------------------------------------------------------------------------

// The row being typed into: the same fields whether it is new or already there.
static void draw_edit_row(const Project* project, Ui* ui, TagAction* act)
{
    const ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
    const char* hints[] = { "", "PLC name", "group name",
                            "tag, like Speed or \\Main.Drive.Speed" };
    bool save = false;

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushID("edit");
    if (ui->edit_focus)
    {
        ImGui::SetKeyboardFocusHere();
        ui->edit_focus = 0;
    }
    ImGui::SetNextItemWidth(-1.0f);
    bool was_open = ui->suggest_open != 0;
    save |= ui->edit_kind == ROW_TAG
                ? draw_tag_name(project, ui, hints[ui->edit_kind], act)
                : ImGui::InputTextWithHint("##name", hints[ui->edit_kind], ui->edit_name,
                                           sizeof(ui->edit_name), enter);
    bool closed_suggestions = was_open && !ui->suggest_open;

    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-1.0f);
    if (ui->edit_kind == ROW_PLC)
    {
        if (ImGui::BeginCombo("##protocol", plc_protocol_label(ui->edit_protocol)))
        {
            for (int i = 0; i < PROTO_COUNT; i++)
            {
                if (protocol_is_supported(i) &&
                    ImGui::Selectable(plc_protocol_label(i), i == ui->edit_protocol))
                {
                    ui->edit_protocol = i;
                }
            }
            ImGui::EndCombo();
        }
    }
    else if (ui->edit_kind == ROW_GROUP)
    {
        ImGui::InputInt("##period", &ui->edit_period_ms, 0, 0);
        save |= ImGui::IsItemDeactivatedAfterEdit() && ImGui::IsKeyPressed(ImGuiKey_Enter);
        ImGui::SetItemTooltip("How often to read, in milliseconds");
    }
    else if (ImGui::BeginCombo("##type", plc_type_name(ui->edit_type)))
    {
        for (int i = 0; i < TAG_TYPE_COUNT; i++)
        {
            if (ImGui::Selectable(plc_type_name(i), i == ui->edit_type))
            {
                ui->edit_type = i;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::TableNextColumn();
    if (ui->edit_kind == ROW_PLC && ui->edit_protocol == PROTO_ABCIP)
    {
        ImGui::SetNextItemWidth(-1.0f);
        save |= ImGui::InputTextWithHint("##address", "192.168.1.10", ui->edit_address,
                                         sizeof(ui->edit_address), enter);
        ImGui::SetItemTooltip("The IP alone means slot 0. For another slot add /1/<slot>.");
    }
    else if (ui->edit_kind == ROW_GROUP)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme_colors().dim, "ms between reads");
    }

    ImGui::TableNextColumn();
    if (ImGui::Button("Save"))
    {
        save = true;
    }
    ImGui::TableNextColumn();
    ImGui::TableNextColumn();
    if (ImGui::Button("Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !closed_suggestions))
    {
        ui->edit_kind = ROW_NONE;
    }
    ImGui::PopID();
    act->save |= save;
}

// The name cell. Returns whether the row is open. The whole row selects, double-clicks to edit
// and right-clicks to a menu.
static bool draw_name(Project* project, Ui* ui, int kind, int index, int id, const char* label,
                      const char* name)
{
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns |
                               ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_FramePadding |
                               ImGuiTreeNodeFlags_DrawLinesToNodes;
    if (kind == ROW_TAG)
    {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }
    if (ui->sel_kind == kind && ui->sel_id == id)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }

    float room = ImGui::GetContentRegionAvail().x;
    bool stopped = project->running == 0;
    char fitted[MAX_NAME + 32];
    snprintf(fitted, sizeof(fitted), "%s", label);
    bool cut = ui_fit_name(fitted, sizeof(fitted), room - ImGui::GetTreeNodeToLabelSpacing());
    bool open = ImGui::TreeNodeEx("row", flags, "%s", fitted);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) ||
        ImGui::IsItemClicked(ImGuiMouseButton_Right))
    {
        ui->sel_kind = kind;
        ui->sel_id = id;
    }
    if (stopped && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
    {
        begin_edit(project, ui, kind, index);
    }
    if (cut)
    {
        ImGui::SetItemTooltip("%s", name);
    }

    if (ImGui::BeginPopupContextItem("menu"))
    {
        const char* note = stopped ? nullptr : "stop recording first";
        if (ImGui::MenuItem("Edit", note, false, stopped))
        {
            begin_edit(project, ui, kind, index);
        }
        if (kind != ROW_TAG &&
            ImGui::MenuItem(kind == ROW_PLC ? "Add group" : "Add tag", note, false, stopped))
        {
            begin_new(ui, kind + 1, id);
        }
        if (ImGui::MenuItem("Copy name"))
        {
            ImGui::SetClipboardText(name);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete...", note, false, stopped))
        {
            ui->delete_kind = kind;
            ui->delete_id = id;
            ui->delete_ask = 1;
        }
        ImGui::EndPopup();
    }
    return open;
}

// Edit, add below, delete. The same places on every row.
static void draw_row_buttons(Project* project, Ui* ui, int kind, int index, int id)
{
    ImGui::TableNextColumn();
    if (project->running)
    {
        return;
    }
    if (theme_tool_button(ICON_EDIT, TOOL_BLUE, false, "Edit (or double-click the row)"))
    {
        begin_edit(project, ui, kind, index);
    }
    ImGui::SameLine(0.0f, 0.0f);
    if (theme_tool_button(ICON_DELETE, TOOL_VERMILION, false, "Delete"))
    {
        ui->delete_kind = kind;
        ui->delete_id = id;
        ui->delete_ask = 1;
    }
    if (kind != ROW_TAG)
    {
        ImGui::SameLine(0.0f, 0.0f);
        if (theme_tool_button(ICON_NEW, TOOL_MINT, false,
                              kind == ROW_PLC ? "Add a group to this PLC"
                                              : "Add a tag to this group"))
        {
            begin_new(ui, kind + 1, id);
        }
    }
}

static void draw_tag_row(Project* project, Ui* ui, int tag_index, TagAction* act)
{
    const Tag* t = &project->tags[tag_index];
    if (is_editing(ui, ROW_TAG, t->id))
    {
        draw_edit_row(project, ui, act);
        return;
    }

    const ThemeColors& colors = theme_colors();
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushID(t->id);
    draw_name(project, ui, ROW_TAG, tag_index, t->id, t->name, t->name);
    ImGui::TableNextColumn();
    ImGui::TextColored(colors.dim, "%s", plc_type_name(t->type));

    // A tag nobody has read yet is not a bad one: a new project should not open as a page of
    // faults.
    ImGui::TableNextColumn();
    const Value& value = live_values[tag_index];
    if (live_have[tag_index])
    {
        char text[64];
        plc_value_text(value, text, sizeof(text));
        ImGui::TextColored(value.good ? ImGui::GetStyle().Colors[ImGuiCol_Text] : colors.fault,
                           "%s", text);
    }
    ImGui::TableNextColumn();
    ImGui::TextColored(!live_have[tag_index] ? colors.dim
                       : value.good          ? colors.ok
                                             : colors.fault,
                       "%s",
                       !live_have[tag_index] ? "not read yet"
                       : value.good          ? "good"
                                             : "bad");

    // The queued write path (section 5.7), the same one the CLI uses.
    ImGui::TableNextColumn();
    if (project->running)
    {
        ImGui::SetNextItemWidth(ui_px(90.0f));
        bool entered = ImGui::InputText("##write", ui->write_text[tag_index],
                                        sizeof(ui->write_text[tag_index]),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Write") || entered)
        {
            act->write_tag = tag_index;
        }
    }
    draw_row_buttons(project, ui, ROW_TAG, tag_index, t->id);
    ImGui::PopID();
}

static bool contains_text(const char* text, const char* part)
{
    for (; *text; text++)
    {
        int i = 0;
        while (part[i] && tolower((unsigned char)text[i]) == tolower((unsigned char)part[i]))
        {
            i++;
        }
        if (!part[i])
        {
            return true;
        }
    }
    return part[0] == 0;
}

static void draw_group_rows(Project* project, Ui* ui, int group_index, TagAction* act)
{
    const Group* g = &project->groups[group_index];
    bool open = true;
    if (is_editing(ui, ROW_GROUP, g->id))
    {
        draw_edit_row(project, ui, act);
        ImGui::TreePush("row");
    }
    else
    {
        char label[MAX_NAME + 32];
        snprintf(label, sizeof(label), "%s  (%d)", g->name, g->tag_count);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (is_adding_to(ui, ROW_TAG, g->id))
        {
            ImGui::SetNextItemOpen(true);
        }
        open = draw_name(project, ui, ROW_GROUP, group_index, g->id, label, g->name);
        ImGui::TableNextColumn();
        ImGui::TextColored(theme_colors().dim, "every %d ms", g->period_ms);
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        draw_row_buttons(project, ui, ROW_GROUP, group_index, g->id);
    }
    if (!open)
    {
        return;
    }

    if (is_adding_to(ui, ROW_TAG, g->id)) // on top, so it stays in place as tags are added
    {
        draw_edit_row(project, ui, act);
    }
    for (int k = 0; k < g->tag_count; k++)
    {
        if (contains_text(project->tags[g->first_tag + k].name, ui->tag_filter))
        {
            draw_tag_row(project, ui, g->first_tag + k, act);
        }
    }
    ImGui::TreePop();
}

static void draw_plc_rows(Project* project, Ui* ui, int plc_index, TagAction* act)
{
    const Plc* plc = &project->plcs[plc_index];
    const ThemeColors& colors = theme_colors();
    bool open = true;
    if (is_editing(ui, ROW_PLC, plc->id))
    {
        draw_edit_row(project, ui, act);
        ImGui::TreePush("row");
    }
    else
    {
        char label[MAX_NAME + 32];
        snprintf(label, sizeof(label), ICON_PLC "  %s", plc->name);
        ImGui::TableNextRow(ImGuiTableRowFlags_None);
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(ImGuiCol_ChildBg));
        ImGui::TableNextColumn();
        if (is_adding_to(ui, ROW_GROUP, plc->id))
        {
            ImGui::SetNextItemOpen(true);
        }
        open = draw_name(project, ui, ROW_PLC, plc_index, plc->id, label, plc->name);
        ImGui::TableNextColumn();
        ImGui::TextColored(colors.dim, "%s", plc_protocol_label(plc->protocol));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(plc->address);
        ImGui::TableNextColumn();
        if (project->running)
        {
            ImGui::TextColored(plc->connected ? colors.ok : colors.fault, "%s",
                               plc->connected ? "connected" : "no answer");
        }
        else if (plc->protocol == PROTO_ABCIP)
        {
            draw_load_button(plc);
        }
        ImGui::TableNextColumn();
        draw_row_buttons(project, ui, ROW_PLC, plc_index, plc->id);
    }
    if (!open)
    {
        return;
    }

    if (is_adding_to(ui, ROW_GROUP, plc->id))
    {
        draw_edit_row(project, ui, act);
    }
    for (int i = 0; i < project->group_count; i++)
    {
        if (project->groups[i].plc_index == plc_index)
        {
            ImGui::PushID(project->groups[i].id);
            draw_group_rows(project, ui, i, act);
            ImGui::PopID();
        }
    }
    ImGui::TreePop();
}

// ---------------------------------------------------------------------------
//  Deleting asks first: it takes the history with it, and nothing brings that back.
// ---------------------------------------------------------------------------

static const char* name_of(const Project* project, int kind, int index)
{
    return kind == ROW_PLC     ? project->plcs[index].name
           : kind == ROW_GROUP ? project->groups[index].name
                               : project->tags[index].name;
}

static void draw_delete_popup(Project* project, Ui* ui, TagAction* act)
{
    if (ui->delete_ask)
    {
        ui->delete_ask = 0;
        ImGui::OpenPopup("delete");
    }
    if (!ImGui::BeginPopup("delete"))
    {
        return;
    }
    int index = index_of(project, ui->delete_kind, ui->delete_id);
    if (index < 0 || project->running)
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::Text("Delete %s?", name_of(project, ui->delete_kind, index));
    ImGui::TextColored(theme_colors().dim, "%s",
                       ui->delete_kind == ROW_TAG
                           ? "Everything recorded for it goes too."
                           : "Its tags and everything recorded for them go too.");
    if (ImGui::Button("Delete"))
    {
        act->remove = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep it"))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
//  What the frame asked for, done now that it is drawn. At most one a frame.
// ---------------------------------------------------------------------------

static void write_tag(Project* project, Ui* ui, int tag_index)
{
    Value v;
    if (plc_value_parse(project->tags[tag_index].type, ui->write_text[tag_index], &v) < 0 ||
        engine_write_tag(project, tag_index, v) < 0)
    {
        ui_error(ui);
        return;
    }
    ui_status(ui, "queued a write to %s", project->tags[tag_index].name);
}

static int save_change(Project* project, Ui* ui)
{
    int index = index_of(project, ui->edit_kind, ui->edit_id);
    if (ui->edit_kind == ROW_PLC)
    {
        return project_update_plc(project, index, ui->edit_name, ui->edit_protocol,
                                  ui->edit_address);
    }
    if (ui->edit_kind == ROW_GROUP)
    {
        return project_update_group(project, index, ui->edit_name, ui->edit_period_ms);
    }
    return project_update_tag(project, index, ui->edit_name, ui->edit_type);
}

// Returns the new row's id, or -1.
static int save_new(Project* project, Ui* ui)
{
    if (ui->edit_kind == ROW_PLC)
    {
        int added = project_add_plc(project, ui->edit_name, ui->edit_protocol, ui->edit_address);
        return added < 0 ? -1 : project->plcs[added].id;
    }
    int parent = index_of(project, ui->edit_kind - 1, ui->edit_parent);
    if (ui->edit_kind == ROW_GROUP)
    {
        int added = project_add_group(project, parent, ui->edit_name, ui->edit_period_ms);
        return added < 0 ? -1 : project->groups[added].id;
    }
    int added = project_add_tag(project, parent, ui->edit_name, ui->edit_type);
    return added < 0 ? -1 : project->tags[added].id;
}

// A name copied from Studio or a spreadsheet can bring spaces or a tab along.
static void trim(char* text)
{
    size_t length = strlen(text);
    while (length > 0 && isspace((unsigned char)text[length - 1]))
    {
        text[--length] = 0;
    }
    size_t start = 0;
    while (isspace((unsigned char)text[start]))
    {
        start++;
    }
    memmove(text, text + start, length - start + 1);
}

// Why a typed name can't be a tag, when the PLC's list knows that it can't. Nothing to say about
// one that was there already.
static const char* why_not(const Project* project, const Ui* ui)
{
    const Plc* plc = edited_plc(project, ui);
    const TagList* list = plc != nullptr ? tag_list_find(plc->address) : nullptr;
    int index = ui->edit_id != 0 ? index_of(project, ROW_TAG, ui->edit_id) : -1;
    if (list == nullptr || list->loaded_ms == 0 || ui->edit_name[0] == 0 ||
        (index >= 0 && strcmp(project->tags[index].name, ui->edit_name) == 0))
    {
        return nullptr;
    }
    tag_list_search(list, ui->edit_name, &suggestions);
    return suggestions.known == TagKnown::WRONG ? suggestions.note.c_str() : nullptr;
}

static void save(Project* project, Ui* ui)
{
    trim(ui->edit_name);
    trim(ui->edit_address);
    const char* reason = ui->edit_kind == ROW_TAG ? why_not(project, ui) : nullptr;
    if (reason != nullptr)
    {
        ui_status(ui, "%s is not added. %s", ui->edit_name, reason);
        ui->edit_focus = 1;
        ui->caret_to_end = 1;
        return;
    }
    if (ui->edit_id != 0)
    {
        if (save_change(project, ui) < 0)
        {
            ui_error(ui);
            ui->edit_focus = 1;
            return;
        }
        ui_status(ui, "saved %s", ui->edit_name);
        ui->edit_kind = ROW_NONE;
        return;
    }

    int id = save_new(project, ui);
    if (id < 0)
    {
        ui_error(ui);
        ui->edit_focus = 1;
        return;
    }
    ui_status(ui, "added %s", ui->edit_name);

    // Straight on to what comes next: a PLC needs a group, a group needs tags, and tags come
    // several at a time. Escape ends it.
    if (ui->edit_kind == ROW_TAG)
    {
        begin_new(ui, ROW_TAG, ui->edit_parent);
        return;
    }
    begin_new(ui, ui->edit_kind + 1, id);
}

static void remove_row(Project* project, Ui* ui)
{
    char name[MAX_NAME];
    int index = index_of(project, ui->delete_kind, ui->delete_id);
    snprintf(name, sizeof(name), "%s", name_of(project, ui->delete_kind, index));
    int result = ui->delete_kind == ROW_PLC     ? project_delete_plc(project, index)
                 : ui->delete_kind == ROW_GROUP ? project_delete_group(project, index)
                                                : project_delete_tag(project, index);
    if (result < 0)
    {
        ui_error(ui);
        return;
    }
    ui->edit_kind = ROW_NONE; // it may have been inside what is gone
    ui_status(ui, "deleted %s", name);
}

static void apply(Project* project, Ui* ui, const TagAction* act)
{
    if (act->write_tag >= 0)
    {
        write_tag(project, ui, act->write_tag);
        return;
    }
    if (!act->save && !act->remove)
    {
        return;
    }

    // write_text is by tag index, and those are about to move: a half-typed number must not
    // end up in another tag's box.
    memset(ui->write_text, 0, sizeof(ui->write_text));
    if (act->remove)
    {
        remove_row(project, ui);
        return;
    }
    save(project, ui);
}

// ---------------------------------------------------------------------------

void ui_tags_toolbar(Project* project, Ui* ui)
{
    ImGui::BeginDisabled(project->running != 0);
    if (theme_tool_button(ICON_NEW "  Add PLC", TOOL_BLUE, false,
                          project->running ? "Stop recording first" : "Add a PLC"))
    {
        begin_new(ui, ROW_PLC, 0);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_px(FILTER_WIDTH));
    ImGui::InputTextWithHint("##filter", "find a tag", ui->tag_filter, sizeof(ui->tag_filter));
}

void ui_tags(Project* project, Ui* ui)
{
    TagAction act = {};
    act.write_tag = -1;
    if (project->running)
    {
        ui->edit_kind = ROW_NONE;
    }

    // One query for the whole page, every frame, deliberately (section 7.4).
    if (project_last_values(project, live_values, live_have, MAX_TAGS) < 0)
    {
        memset(live_have, 0, sizeof(live_have));
        ui_error(ui);
    }

    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_PadOuterX | ImGuiTableFlags_Hideable;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ui_px(8.0f), ui_px(1.0f)));
    if (ImGui::BeginTable("tags", 6, flags, ImVec2(0.0f, 0.0f)))
    {
        const ImGuiTableColumnFlags fixed = ImGuiTableColumnFlags_WidthFixed;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type", fixed, ui_px(TYPE_WIDTH));
        ImGui::TableSetupColumn("Value", fixed, ui_px(VALUE_WIDTH));
        ImGui::TableSetupColumn("State", fixed, ui_px(STATE_WIDTH));
        ImGui::TableSetupColumn(project->running ? "Write###write" : "###write", fixed,
                                ui_px(WRITE_WIDTH));
        ImGui::TableSetupColumn("##buttons", fixed | ImGuiTableColumnFlags_NoResize,
                                ui_px(BUTTONS_WIDTH));
        // Writing needs the engine and editing needs it stopped, so only one of them is there.
        ImGui::TableSetColumnEnabled(4, project->running != 0);
        ImGui::TableSetColumnEnabled(5, !project->running);
        ImGui::TableHeadersRow();

        if (is_adding_to(ui, ROW_PLC, 0))
        {
            draw_edit_row(project, ui, &act);
        }
        for (int i = 0; i < project->plc_count; i++)
        {
            ImGui::PushID(project->plcs[i].id);
            draw_plc_rows(project, ui, i, &act);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();

    // F2, as in Explorer.
    int selected = index_of(project, ui->sel_kind, ui->sel_id);
    if (ui->sel_kind != ROW_NONE && selected >= 0 && !project->running &&
        ui->edit_kind == ROW_NONE && ImGui::IsKeyPressed(ImGuiKey_F2))
    {
        begin_edit(project, ui, ui->sel_kind, selected);
    }

    draw_delete_popup(project, ui, &act);
    apply(project, ui, &act);
}
