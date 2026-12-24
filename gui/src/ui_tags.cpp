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
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define TYPE_WIDTH 125.0f
#define VALUE_WIDTH 135.0f
#define STATE_WIDTH 95.0f
#define WRITE_WIDTH 145.0f
#define BUTTONS_WIDTH 100.0f
#define FILTER_WIDTH 260.0f

// The live values for every tag, refilled once per frame by one query (section 7.4).
// Scratch, not state: nothing here survives the frame.
static Value live_values[MAX_TAGS];
static unsigned char live_have[MAX_TAGS];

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

static bool is_editing(const Ui* ui, int kind, int id)
{
    return ui->edit_kind == kind && ui->edit_id == id;
}

static bool is_adding_to(const Ui* ui, int kind, int parent_id)
{
    return ui->edit_kind == kind && ui->edit_id == 0 && ui->edit_parent == parent_id;
}

// ---------------------------------------------------------------------------
//  Rows.
// ---------------------------------------------------------------------------

// The row being typed into: the same fields whether it is new or already there.
static void draw_edit_row(Ui* ui, TagAction* act)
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
    save |= ImGui::InputTextWithHint("##name", hints[ui->edit_kind], ui->edit_name,
                                     sizeof(ui->edit_name), enter);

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
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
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
        draw_edit_row(ui, act);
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
        draw_edit_row(ui, act);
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
        draw_edit_row(ui, act);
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
        draw_edit_row(ui, act);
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
        ImGui::TableNextColumn();
        draw_row_buttons(project, ui, ROW_PLC, plc_index, plc->id);
    }
    if (!open)
    {
        return;
    }

    if (is_adding_to(ui, ROW_GROUP, plc->id))
    {
        draw_edit_row(ui, act);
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

static void save(Project* project, Ui* ui)
{
    trim(ui->edit_name);
    trim(ui->edit_address);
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
            draw_edit_row(ui, &act);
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
