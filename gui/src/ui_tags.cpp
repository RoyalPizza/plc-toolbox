// The Tags page: the tree on the left, and on the right whatever is selected --
// a PLC's fields, a group's fields, or the tag table with its live values and
// its write box. See docs/gui-design.md section 7.4.
//
// Configuration is add-and-delete; there is no editing API and this page does
// not invent one. Every add and delete sits inside BeginDisabled(project->running),
// because nothing about the shape of a project may move while connections are
// open (section 3.6).

#include "engine.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "protocol.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"

#include <stdio.h>
#include <string.h>

#define TREE_WIDTH 260.0f

// The live values for the whole tag table, refilled once per frame by one
// query (section 7.4). Scratch, not state: nothing here survives the frame.
static Value live_values[MAX_TAGS];
static unsigned char live_have[MAX_TAGS];

// What the frame asked for. ImGui draws and reacts in the same pass, so a
// delete that ran the moment its button was clicked would shift every index
// the rest of the frame is still holding. Everything is recorded here and
// done once the page has finished drawing.
struct TagAction
{
    int add_plc, add_group, add_tag; // flags
    int del_plc, del_group, del_tag; // indices, -1 for nothing
    int write_tag;                   // index, -1 for nothing
};

// ---------------------------------------------------------------------------
//  Selection. Held by name and re-found every frame; a name that no longer
//  resolves clears itself (section 7.3).
// ---------------------------------------------------------------------------

static void resolve(Project* project, Ui* ui, int* plc, int* group, int* tag)
{
    *plc = *group = *tag = -1;

    if (!ui->sel_plc[0])
    {
        return;
    }

    *plc = project_find_plc(project, ui->sel_plc);
    if (*plc < 0)
    {
        ui->sel_plc[0] = ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }
    if (!ui->sel_group[0])
    {
        return;
    }

    *group = project_find_group(project, *plc, ui->sel_group);
    if (*group < 0)
    {
        ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }
    if (!ui->sel_tag[0])
    {
        return;
    }

    *tag = project_find_tag(project, *group, ui->sel_tag);
    if (*tag < 0)
    {
        ui->sel_tag[0] = 0;
    }
}

static void select_none(Ui* ui)
{
    ui->sel_plc[0] = ui->sel_group[0] = ui->sel_tag[0] = 0;
}

static void select_plc(Ui* ui, const char* name)
{
    snprintf(ui->sel_plc, sizeof(ui->sel_plc), "%s", name);
    ui->sel_group[0] = ui->sel_tag[0] = 0;
}

static void select_group(Ui* ui, const char* plc, const char* group)
{
    snprintf(ui->sel_plc, sizeof(ui->sel_plc), "%s", plc);
    snprintf(ui->sel_group, sizeof(ui->sel_group), "%s", group);
    ui->sel_tag[0] = 0;
}

// The project name is the filename (section 3.4), so the tree's root is the
// file without its directory.
static const char* project_name(Project* project)
{
    const char* slash = strrchr(project->path, '\\');
    const char* fwd = strrchr(project->path, '/');

    if (fwd > slash)
    {
        slash = fwd;
    }
    return slash ? slash + 1 : project->path;
}

// ---------------------------------------------------------------------------
//  The tree. Navigation only: everything is always expanded, because two or
//  three PLCs and tens of tags fit on screen and an expand state is one more
//  thing to keep straight.
// ---------------------------------------------------------------------------

static void draw_tree(Project* project, Ui* ui, int sel_plc, int sel_group, int sel_tag)
{
    if (ImGui::Selectable(project_name(project), sel_plc < 0))
    {
        select_none(ui);
    }

    ImGui::Indent();
    for (int i = 0; i < project->plc_count; i++)
    {
        Plc* plc = &project->plcs[i];

        ImGui::PushID(i);
        if (ImGui::Selectable(plc->name, i == sel_plc && sel_group < 0))
        {
            select_plc(ui, plc->name);
        }

        ImGui::Indent();
        for (int group_index = 0; group_index < project->group_count; group_index++)
        {
            Group* g = &project->groups[group_index];
            if (g->plc_index != i)
            {
                continue;
            }

            ImGui::PushID(group_index);
            if (ImGui::Selectable(g->name, group_index == sel_group && sel_tag < 0))
            {
                select_group(ui, plc->name, g->name);
            }

            ImGui::Indent();
            for (int k = 0; k < g->tag_count; k++)
            {
                Tag* t = &project->tags[g->first_tag + k];

                ImGui::PushID(k);
                if (ImGui::Selectable(t->name, g->first_tag + k == sel_tag))
                {
                    select_group(ui, plc->name, g->name);
                    snprintf(ui->sel_tag, sizeof(ui->sel_tag), "%s", t->name);
                }
                ImGui::PopID();
            }
            ImGui::Unindent();
            ImGui::PopID();
        }
        ImGui::Unindent();
        ImGui::PopID();
    }
    ImGui::Unindent();
}

// ---------------------------------------------------------------------------
//  The detail pane. What it shows follows the selection: the project itself,
//  a PLC, or a group and its tags. Each one carries the add form for the level
//  below it and the delete for itself, which is what "add and delete in place"
//  comes to once the tree is left as navigation.
// ---------------------------------------------------------------------------

static void draw_project_detail(Project* project, Ui* ui, TagAction* act)
{
    ImGui::TextUnformatted(project_name(project));
    ImGui::Text("%d PLCs, %d groups, %d tags", project->plc_count, project->group_count,
                project->tag_count);
    ImGui::Separator();

    ImGui::BeginDisabled(project->running != 0); // configuration is frozen (3.6)
    ImGui::TextUnformatted("Add a PLC");
    ImGui::SetNextItemWidth(ui_px(240.0f));
    ImGui::InputText("Name", ui->new_plc_name, sizeof(ui->new_plc_name));

    ImGui::SetNextItemWidth(ui_px(240.0f));
    if (ImGui::BeginCombo("Protocol", plc_protocol_label(ui->new_plc_protocol)))
    {
        for (int i = 0; i < PROTO_COUNT; i++)
        {
            if (protocol_is_supported(i) &&
                ImGui::Selectable(plc_protocol_label(i), i == ui->new_plc_protocol))
            {
                ui->new_plc_protocol = i;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SetNextItemWidth(ui_px(240.0f));
    ImGui::InputTextWithHint(
        "Address",
        ui->new_plc_protocol == PROTO_ABCIP ? "192.168.1.10, or 192.168.1.10/1/3" : "not used",
        ui->new_plc_address, sizeof(ui->new_plc_address));
    if (ui->new_plc_protocol == PROTO_ABCIP)
    {
        ImGui::TextColored(theme_colors().dim,
                           "The IP alone means slot 0. For another slot add /1/<slot>.");
    }

    if (ImGui::Button("Add PLC"))
    {
        act->add_plc = 1;
    }
    ImGui::EndDisabled();
}

static void draw_plc_detail(Project* project, Ui* ui, int plc_index, TagAction* act)
{
    Plc* plc = &project->plcs[plc_index];

    ImGui::Text("PLC       %s", plc->name);
    ImGui::Text("Protocol  %s", plc_protocol_label(plc->protocol));
    ImGui::Text("Address   %s", plc->address);

    // Deleting a PLC takes its groups, tags, and value rows with it, and does
    // not ask (section 7.11).
    ImGui::BeginDisabled(project->running != 0); // configuration is frozen (3.6)
    if (ImGui::Button("Delete this PLC"))
    {
        act->del_plc = plc_index;
    }
    ImGui::SameLine();
    ImGui::TextColored(theme_colors().dim, "takes its groups, tags, and history with it");

    ImGui::Separator();
    ImGui::TextUnformatted("Add a group");
    ImGui::SetNextItemWidth(ui_px(240.0f));
    ImGui::InputText("Name##group", ui->new_group_name, sizeof(ui->new_group_name));
    ImGui::SetNextItemWidth(ui_px(240.0f));
    ImGui::InputInt("Poll rate (ms)", &ui->new_group_period_ms);

    if (ImGui::Button("Add group"))
    {
        act->add_group = 1;
    }
    ImGui::EndDisabled();
}

static void draw_tag_row(Project* project, Ui* ui, int tag_index, TagAction* act)
{
    Tag* t = &project->tags[tag_index];
    char text[64];

    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(t->name);

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(plc_type_name(t->type));

    // have[] is what separates a tag nobody has polled yet from one whose last
    // reading was bad. A new project should not open showing a page of faults.
    ImGui::TableNextColumn();
    if (!live_have[tag_index])
    {
        ImGui::TextColored(theme_colors().dim, "--");
    }
    else
    {
        plc_value_text(live_values[tag_index], text, sizeof(text));
        ImGui::TextColored(live_values[tag_index].good ? ImGui::GetStyle().Colors[ImGuiCol_Text]
                                                       : theme_colors().fault,
                           "%s", text);
    }

    ImGui::TableNextColumn();
    if (!live_have[tag_index])
    {
        ImGui::TextColored(theme_colors().dim, "never logged");
    }
    else if (live_values[tag_index].good)
    {
        ImGui::TextColored(theme_colors().ok, "good");
    }
    else
    {
        ImGui::TextColored(theme_colors().fault, "bad");
    }

    // The queued write path (section 5.7), the same one the CLI uses. Only
    // live while recording, because nothing drains the queue otherwise.
    ImGui::TableNextColumn();
    ImGui::BeginDisabled(!project->running);
    ImGui::SetNextItemWidth(ui_px(90.0f));
    ImGui::InputText("##write", ui->write_text[tag_index], sizeof(ui->write_text[tag_index]));
    ImGui::SameLine();
    if (ImGui::Button("Write"))
    {
        act->write_tag = tag_index;
    }
    ImGui::EndDisabled();

    ImGui::TableNextColumn();
    ImGui::BeginDisabled(project->running != 0);
    if (ImGui::Button("Delete"))
    {
        act->del_tag = tag_index;
    }
    ImGui::EndDisabled();
}

static void draw_group_detail(Project* project, Ui* ui, int group_index, TagAction* act)
{
    Group* g = &project->groups[group_index];

    ImGui::Text("Group      %s", g->name);
    ImGui::Text("Poll rate  %d ms", g->period_ms);
    ImGui::Text("Tags       %d", g->tag_count);

    ImGui::BeginDisabled(project->running != 0); // configuration is frozen (3.6)
    if (ImGui::Button("Delete this group"))
    {
        act->del_group = group_index;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(theme_colors().dim, "takes its tags and history with it");

    ImGui::Separator();

    const ImGuiTableFlags flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;
    float height = ImGui::GetContentRegionAvail().y - 2.0f * ImGui::GetFrameHeightWithSpacing();
    if (height < 120.0f)
    {
        height = 120.0f;
    }

    if (ImGui::BeginTable("tags", 6, flags, ImVec2(0.0f, height)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, ui_px(60.0f));
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, ui_px(110.0f));
        ImGui::TableSetupColumn("Quality", ImGuiTableColumnFlags_WidthFixed, ui_px(100.0f));
        ImGui::TableSetupColumn("Write", ImGuiTableColumnFlags_WidthFixed, ui_px(160.0f));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ui_px(70.0f));
        ImGui::TableHeadersRow();

        for (int k = 0; k < g->tag_count; k++)
        {
            ImGui::PushID(k);
            draw_tag_row(project, ui, g->first_tag + k, act);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::BeginDisabled(project->running != 0); // configuration is frozen (3.6)
    ImGui::TextUnformatted("Add a tag");
    ImGui::SetNextItemWidth(ui_px(200.0f));
    ImGui::InputText("Name##tag", ui->new_tag_name, sizeof(ui->new_tag_name));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_px(100.0f));
    if (ImGui::BeginCombo("Type", plc_type_name(ui->new_tag_type)))
    {
        for (int i = 0; i < TAG_TYPE_COUNT; i++)
        {
            if (ImGui::Selectable(plc_type_name(i), i == ui->new_tag_type))
            {
                ui->new_tag_type = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Add tag"))
    {
        act->add_tag = 1;
    }
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  What the frame asked for, done now that the frame is drawn. Every one of
//  these reloads the project arrays, so at most one runs per frame and the
//  selection is re-stated by name afterwards.
// ---------------------------------------------------------------------------

static void apply(Project* project, Ui* ui, int plc_index, int group_index, TagAction* act)
{
    if (act->write_tag >= 0)
    {
        Value v;
        if (plc_value_parse(project->tags[act->write_tag].type, ui->write_text[act->write_tag],
                            &v) < 0)
        {
            ui_error(ui);
        }
        else if (engine_write_tag(project, act->write_tag, v) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "queued a write to %s", project->tags[act->write_tag].name);
        }
        return;
    }

    // Any configuration change reindexes the tag array, and write_text is
    // indexed by tag: without this, deleting a tag hands its half-typed write
    // value to whichever tag slides into its slot. Clearing the lot is cheaper
    // than tracking which box moved where, and a stale number in somebody
    // else's write box is a real way to write the wrong value.
    if (act->add_plc || act->add_group || act->add_tag || act->del_plc >= 0 ||
        act->del_group >= 0 || act->del_tag >= 0)
    {
        memset(ui->write_text, 0, sizeof(ui->write_text));
    }

    if (act->add_plc)
    {
        if (project_add_plc(project, ui->new_plc_name, ui->new_plc_protocol, ui->new_plc_address) <
            0)
        {
            ui_error(ui);
            return;
        }
        select_plc(ui, ui->new_plc_name);
        ui_status(ui, "added PLC %s", ui->new_plc_name);
        ui->new_plc_name[0] = ui->new_plc_address[0] = 0;
        return;
    }

    if (act->add_group && plc_index >= 0)
    {
        char plc_name[MAX_NAME];
        snprintf(plc_name, sizeof(plc_name), "%s", project->plcs[plc_index].name);

        // The poll rate is clamped in the library, not here, so the stored
        // number is the one that will be used (section 5.7). Saying so beats
        // showing a group that quietly polls at a rate nobody typed.
        int added =
            project_add_group(project, plc_index, ui->new_group_name, ui->new_group_period_ms);
        if (added < 0)
        {
            ui_error(ui);
            return;
        }
        select_group(ui, plc_name, ui->new_group_name);
        if (project->groups[added].period_ms != ui->new_group_period_ms)
        {
            ui_status(ui, "added group %s -- poll rate raised to %d ms", ui->new_group_name,
                      project->groups[added].period_ms);
        }
        else
        {
            ui_status(ui, "added group %s", ui->new_group_name);
        }
        ui->new_group_name[0] = 0;
        return;
    }

    if (act->add_tag && group_index >= 0)
    {
        if (project_add_tag(project, group_index, ui->new_tag_name, ui->new_tag_type) < 0)
        {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_tag, sizeof(ui->sel_tag), "%s", ui->new_tag_name);
        ui_status(ui, "added tag %s", ui->new_tag_name);
        ui->new_tag_name[0] = 0;
        return;
    }

    if (act->del_tag >= 0)
    {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", project->tags[act->del_tag].name);
        if (project_delete_tag(project, act->del_tag) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "deleted tag %s", name);
        }
        ui->sel_tag[0] = 0;
        return;
    }

    if (act->del_group >= 0)
    {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", project->groups[act->del_group].name);
        if (project_delete_group(project, act->del_group) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "deleted group %s and its history", name);
        }
        ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }

    if (act->del_plc >= 0)
    {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", project->plcs[act->del_plc].name);
        if (project_delete_plc(project, act->del_plc) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "deleted PLC %s and everything under it", name);
        }
        select_none(ui);
    }
}

// ---------------------------------------------------------------------------

void ui_tags(Project* project, Ui* ui)
{
    TagAction act;
    int plc_index, group_index, tag_index;

    if (!project->db)
    {
        ImGui::TextUnformatted("No project open. File > New or File > Open.");
        return;
    }

    // One query for the whole table, every frame, deliberately (section 7.4).
    if (project_last_values(project, live_values, live_have, MAX_TAGS) < 0)
    {
        memset(live_have, 0, sizeof(live_have));
        ui_error(ui);
    }

    resolve(project, ui, &plc_index, &group_index, &tag_index);

    memset(&act, 0, sizeof(act));
    act.del_plc = act.del_group = act.del_tag = act.write_tag = -1;

    ImGui::BeginChild("tree", ImVec2(ui_px(TREE_WIDTH), 0.0f), ImGuiChildFlags_Borders);
    draw_tree(project, ui, plc_index, group_index, tag_index);
    ImGui::EndChild();

    ImGui::SameLine();

    // Not blanket-disabled while recording: the freeze is per widget, because
    // the tag table's write column is live exactly when the rest is not, and
    // BeginDisabled nests one way only.
    ImGui::BeginChild("detail", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (group_index >= 0)
    {
        draw_group_detail(project, ui, group_index, &act);
    }
    else if (plc_index >= 0)
    {
        draw_plc_detail(project, ui, plc_index, &act);
    }
    else
    {
        draw_project_detail(project, ui, &act);
    }
    ImGui::EndChild();

    apply(project, ui, plc_index, group_index, &act);
}
