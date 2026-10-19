// The Tags page: the tree on the left, and on the right whatever is selected --
// a PLC's fields, a group's fields, or the tag table with its live values and
// its write box. See docs/gui-design.md section 7.4.
//
// Configuration is add-and-delete; there is no editing API and this page does
// not invent one. Every add and delete sits inside BeginDisabled(p->running),
// because nothing about the shape of a project may move while connections are
// open (section 3.6).

#include "engine.h"
#include "plc.h"
#include "project.h"
#include "ui.h"

#include "imgui.h"

#include <stdio.h>
#include <string.h>

#define TREE_WIDTH 260.0f

static const ImVec4 COLOR_GOOD = ImVec4(0.45f, 0.85f, 0.50f, 1.0f);
static const ImVec4 COLOR_BAD  = ImVec4(0.95f, 0.40f, 0.40f, 1.0f);
static const ImVec4 COLOR_DIM  = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);

// The live values for the whole tag table, refilled once per frame by one
// query (section 7.4). Scratch, not state: nothing here survives the frame.
static Value         g_live[MAX_TAGS];
static unsigned char g_have[MAX_TAGS];

// What the frame asked for. ImGui draws and reacts in the same pass, so a
// delete that ran the moment its button was clicked would shift every index
// the rest of the frame is still holding. Everything is recorded here and
// done once the page has finished drawing.
struct TagAction {
    int add_plc, add_group, add_tag;    // flags
    int del_plc, del_group, del_tag;    // indices, -1 for nothing
    int write_tag;                      // index, -1 for nothing
};

// ---------------------------------------------------------------------------
//  Selection. Held by name and re-found every frame; a name that no longer
//  resolves clears itself (section 7.3).
// ---------------------------------------------------------------------------

static void resolve(Project *p, Ui *ui, int *plc, int *group, int *tag)
{
    *plc = *group = *tag = -1;

    if (!ui->sel_plc[0])
        return;

    *plc = project_find_plc(p, ui->sel_plc);
    if (*plc < 0) {
        ui->sel_plc[0] = ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }
    if (!ui->sel_group[0])
        return;

    *group = project_find_group(p, *plc, ui->sel_group);
    if (*group < 0) {
        ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }
    if (!ui->sel_tag[0])
        return;

    *tag = project_find_tag(p, *group, ui->sel_tag);
    if (*tag < 0)
        ui->sel_tag[0] = 0;
}

static void select_none(Ui *ui)
{
    ui->sel_plc[0] = ui->sel_group[0] = ui->sel_tag[0] = 0;
}

static void select_plc(Ui *ui, const char *name)
{
    snprintf(ui->sel_plc, sizeof(ui->sel_plc), "%s", name);
    ui->sel_group[0] = ui->sel_tag[0] = 0;
}

static void select_group(Ui *ui, const char *plc, const char *group)
{
    snprintf(ui->sel_plc,   sizeof(ui->sel_plc),   "%s", plc);
    snprintf(ui->sel_group, sizeof(ui->sel_group), "%s", group);
    ui->sel_tag[0] = 0;
}

// The project name is the filename (section 3.4), so the tree's root is the
// file without its directory.
static const char *project_name(Project *p)
{
    const char *slash = strrchr(p->path, '\\');
    const char *fwd   = strrchr(p->path, '/');

    if (fwd > slash)
        slash = fwd;
    return slash ? slash + 1 : p->path;
}

// ---------------------------------------------------------------------------
//  The tree. Navigation only: everything is always expanded, because two or
//  three PLCs and tens of tags fit on screen and an expand state is one more
//  thing to keep straight.
// ---------------------------------------------------------------------------

static void draw_tree(Project *p, Ui *ui, int sel_plc, int sel_group, int sel_tag)
{
    if (ImGui::Selectable(project_name(p), sel_plc < 0))
        select_none(ui);

    ImGui::Indent();
    for (int i = 0; i < p->plc_count; i++) {
        Plc *plc = &p->plcs[i];

        ImGui::PushID(i);
        if (ImGui::Selectable(plc->name, i == sel_plc && sel_group < 0))
            select_plc(ui, plc->name);

        ImGui::Indent();
        for (int gi = 0; gi < p->group_count; gi++) {
            Group *g = &p->groups[gi];
            if (g->plc_index != i)
                continue;

            ImGui::PushID(gi);
            if (ImGui::Selectable(g->name, gi == sel_group && sel_tag < 0))
                select_group(ui, plc->name, g->name);

            ImGui::Indent();
            for (int k = 0; k < g->tag_count; k++) {
                Tag *t = &p->tags[g->first_tag + k];

                ImGui::PushID(k);
                if (ImGui::Selectable(t->name, g->first_tag + k == sel_tag)) {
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

static void draw_project_detail(Project *p, Ui *ui, TagAction *act)
{
    ImGui::TextUnformatted(project_name(p));
    ImGui::Text("%d PLCs, %d groups, %d tags", p->plc_count, p->group_count, p->tag_count);
    ImGui::Separator();

    ImGui::BeginDisabled(p->running != 0);          // configuration is frozen (3.6)
    ImGui::TextUnformatted("Add a PLC");
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputText("Name", ui->new_plc_name, sizeof(ui->new_plc_name));

    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::BeginCombo("Protocol", plc_protocol_name(ui->new_plc_protocol))) {
        for (int i = 0; i < PROTO_COUNT; i++)
            if (ImGui::Selectable(plc_protocol_name(i), i == ui->new_plc_protocol))
                ui->new_plc_protocol = i;
        ImGui::EndCombo();
    }

    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputText("Address", ui->new_plc_address, sizeof(ui->new_plc_address));

    if (ImGui::Button("Add PLC"))
        act->add_plc = 1;
    ImGui::EndDisabled();
}

static void draw_plc_detail(Project *p, Ui *ui, int pi, TagAction *act)
{
    Plc *plc = &p->plcs[pi];

    ImGui::Text("PLC       %s", plc->name);
    ImGui::Text("Protocol  %s", plc_protocol_name(plc->protocol));
    ImGui::Text("Address   %s", plc->address);

    // Deleting a PLC takes its groups, tags, and value rows with it, and does
    // not ask (section 7.11).
    ImGui::BeginDisabled(p->running != 0);          // configuration is frozen (3.6)
    if (ImGui::Button("Delete this PLC"))
        act->del_plc = pi;
    ImGui::SameLine();
    ImGui::TextColored(COLOR_DIM, "takes its groups, tags, and history with it");

    ImGui::Separator();
    ImGui::TextUnformatted("Add a group");
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputText("Name##group", ui->new_group_name, sizeof(ui->new_group_name));
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputInt("Poll rate (ms)", &ui->new_group_period_ms);

    if (ImGui::Button("Add group"))
        act->add_group = 1;
    ImGui::EndDisabled();
}

static void draw_tag_row(Project *p, Ui *ui, int ti, TagAction *act)
{
    Tag *t = &p->tags[ti];
    char text[64];

    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(t->name);

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(plc_type_name(t->type));

    // have[] is what separates a tag nobody has polled yet from one whose last
    // reading was bad. A new project should not open showing a page of faults.
    ImGui::TableNextColumn();
    if (!g_have[ti]) {
        ImGui::TextColored(COLOR_DIM, "--");
    } else {
        plc_value_text(g_live[ti], text, sizeof(text));
        ImGui::TextColored(g_live[ti].good ? ImGui::GetStyle().Colors[ImGuiCol_Text] : COLOR_BAD,
                           "%s", text);
    }

    ImGui::TableNextColumn();
    if (!g_have[ti])
        ImGui::TextColored(COLOR_DIM, "never logged");
    else if (g_live[ti].good)
        ImGui::TextColored(COLOR_GOOD, "good");
    else
        ImGui::TextColored(COLOR_BAD, "bad");

    // The queued write path (section 5.7), the same one the CLI uses. Only
    // live while recording, because nothing drains the queue otherwise.
    ImGui::TableNextColumn();
    ImGui::BeginDisabled(!p->running);
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputText("##write", ui->write_text[ti], sizeof(ui->write_text[ti]));
    ImGui::SameLine();
    if (ImGui::Button("Write"))
        act->write_tag = ti;
    ImGui::EndDisabled();

    ImGui::TableNextColumn();
    ImGui::BeginDisabled(p->running != 0);
    if (ImGui::Button("Delete"))
        act->del_tag = ti;
    ImGui::EndDisabled();
}

static void draw_group_detail(Project *p, Ui *ui, int gi, TagAction *act)
{
    Group *g = &p->groups[gi];

    ImGui::Text("Group      %s", g->name);
    ImGui::Text("Poll rate  %d ms", g->period_ms);
    ImGui::Text("Tags       %d", g->tag_count);

    ImGui::BeginDisabled(p->running != 0);          // configuration is frozen (3.6)
    if (ImGui::Button("Delete this group"))
        act->del_group = gi;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(COLOR_DIM, "takes its tags and history with it");

    ImGui::Separator();

    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY;
    float height = ImGui::GetContentRegionAvail().y - 2.0f * ImGui::GetFrameHeightWithSpacing();
    if (height < 120.0f)
        height = 120.0f;

    if (ImGui::BeginTable("tags", 6, flags, ImVec2(0.0f, height))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name",    ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type",    ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Value",   ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Quality", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Write",   ImGuiTableColumnFlags_WidthFixed, 160.0f);
        ImGui::TableSetupColumn("",        ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableHeadersRow();

        for (int k = 0; k < g->tag_count; k++) {
            ImGui::PushID(k);
            draw_tag_row(p, ui, g->first_tag + k, act);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::BeginDisabled(p->running != 0);          // configuration is frozen (3.6)
    ImGui::TextUnformatted("Add a tag");
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("Name##tag", ui->new_tag_name, sizeof(ui->new_tag_name));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::BeginCombo("Type", plc_type_name(ui->new_tag_type))) {
        for (int i = 0; i < TAG_TYPE_COUNT; i++)
            if (ImGui::Selectable(plc_type_name(i), i == ui->new_tag_type))
                ui->new_tag_type = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Add tag"))
        act->add_tag = 1;
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  What the frame asked for, done now that the frame is drawn. Every one of
//  these reloads the project arrays, so at most one runs per frame and the
//  selection is re-stated by name afterwards.
// ---------------------------------------------------------------------------

static void apply(Project *p, Ui *ui, int pi, int gi, TagAction *act)
{
    if (act->write_tag >= 0) {
        Value v;
        if (plc_value_parse(p->tags[act->write_tag].type, ui->write_text[act->write_tag], &v) < 0)
            ui_error(ui);
        else if (engine_write_tag(p, act->write_tag, v) < 0)
            ui_error(ui);
        else
            ui_status(ui, "queued a write to %s", p->tags[act->write_tag].name);
        return;
    }

    // Any configuration change reindexes the tag array, and write_text is
    // indexed by tag: without this, deleting a tag hands its half-typed write
    // value to whichever tag slides into its slot. Clearing the lot is cheaper
    // than tracking which box moved where, and a stale number in somebody
    // else's write box is a real way to write the wrong value.
    if (act->add_plc || act->add_group || act->add_tag ||
        act->del_plc >= 0 || act->del_group >= 0 || act->del_tag >= 0)
        memset(ui->write_text, 0, sizeof(ui->write_text));

    if (act->add_plc) {
        if (project_add_plc(p, ui->new_plc_name, ui->new_plc_protocol, ui->new_plc_address) < 0) {
            ui_error(ui);
            return;
        }
        select_plc(ui, ui->new_plc_name);
        ui_status(ui, "added PLC %s", ui->new_plc_name);
        ui->new_plc_name[0] = ui->new_plc_address[0] = 0;
        return;
    }

    if (act->add_group && pi >= 0) {
        char plc_name[MAX_NAME];
        snprintf(plc_name, sizeof(plc_name), "%s", p->plcs[pi].name);

        // The poll rate is clamped in the library, not here, so the stored
        // number is the one that will be used (section 5.7). Saying so beats
        // showing a group that quietly polls at a rate nobody typed.
        int added = project_add_group(p, pi, ui->new_group_name, ui->new_group_period_ms);
        if (added < 0) {
            ui_error(ui);
            return;
        }
        select_group(ui, plc_name, ui->new_group_name);
        if (p->groups[added].period_ms != ui->new_group_period_ms)
            ui_status(ui, "added group %s -- poll rate raised to %d ms",
                      ui->new_group_name, p->groups[added].period_ms);
        else
            ui_status(ui, "added group %s", ui->new_group_name);
        ui->new_group_name[0] = 0;
        return;
    }

    if (act->add_tag && gi >= 0) {
        if (project_add_tag(p, gi, ui->new_tag_name, ui->new_tag_type) < 0) {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_tag, sizeof(ui->sel_tag), "%s", ui->new_tag_name);
        ui_status(ui, "added tag %s", ui->new_tag_name);
        ui->new_tag_name[0] = 0;
        return;
    }

    if (act->del_tag >= 0) {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", p->tags[act->del_tag].name);
        if (project_delete_tag(p, act->del_tag) < 0)
            ui_error(ui);
        else
            ui_status(ui, "deleted tag %s", name);
        ui->sel_tag[0] = 0;
        return;
    }

    if (act->del_group >= 0) {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", p->groups[act->del_group].name);
        if (project_delete_group(p, act->del_group) < 0)
            ui_error(ui);
        else
            ui_status(ui, "deleted group %s and its history", name);
        ui->sel_group[0] = ui->sel_tag[0] = 0;
        return;
    }

    if (act->del_plc >= 0) {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", p->plcs[act->del_plc].name);
        if (project_delete_plc(p, act->del_plc) < 0)
            ui_error(ui);
        else
            ui_status(ui, "deleted PLC %s and everything under it", name);
        select_none(ui);
    }
}

// ---------------------------------------------------------------------------

void ui_tags(Project *p, Ui *ui)
{
    TagAction act;
    int       pi, gi, ti;

    if (!p->db) {
        ImGui::TextUnformatted("No project open. File > New or File > Open.");
        return;
    }

    // One query for the whole table, every frame, deliberately (section 7.4).
    if (project_last_values(p, g_live, g_have, MAX_TAGS) < 0) {
        memset(g_have, 0, sizeof(g_have));
        ui_error(ui);
    }

    resolve(p, ui, &pi, &gi, &ti);

    memset(&act, 0, sizeof(act));
    act.del_plc = act.del_group = act.del_tag = act.write_tag = -1;

    ImGui::BeginChild("tree", ImVec2(TREE_WIDTH, 0.0f), ImGuiChildFlags_Borders);
    draw_tree(p, ui, pi, gi, ti);
    ImGui::EndChild();

    ImGui::SameLine();

    // Not blanket-disabled while recording: the freeze is per widget, because
    // the tag table's write column is live exactly when the rest is not, and
    // BeginDisabled nests one way only.
    ImGui::BeginChild("detail", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (gi >= 0)
        draw_group_detail(p, ui, gi, &act);
    else if (pi >= 0)
        draw_plc_detail(p, ui, pi, &act);
    else
        draw_project_detail(p, ui, &act);
    ImGui::EndChild();

    apply(p, ui, pi, gi, &act);
}
