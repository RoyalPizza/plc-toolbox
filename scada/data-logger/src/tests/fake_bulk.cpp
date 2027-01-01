#include "fake_bulk.hpp"

#include "decide.hpp"

#include <windows.h>

struct Bulk
{
    std::string name;
    BulkStatus status;
    std::vector<BulkRequest> requests;
    std::vector<BulkLeaf> leaves;
    std::vector<BulkEvent> coming;
    std::vector<BulkEvent> events;
    int stall_ms = 0;
};

static std::vector<Bulk*> bulks;

Bulk* fake_bulk_find(const char* name)
{
    for (Bulk* bulk : bulks)
    {
        if (bulk->name == name)
        {
            return bulk;
        }
    }
    return nullptr;
}

void fake_bulk_state(Bulk* bulk, BulkState state, BulkMode mode, const char* error)
{
    bulk->status.state = state;
    bulk->status.mode = mode;
    bulk->status.error = error;
    bulk->coming.push_back({ BulkEventKind::STATE, -1 });
}

void fake_bulk_layout(Bulk* bulk, const std::vector<BulkLeaf>& leaves)
{
    bulk->leaves.clear();
    bool plain = leaves.size() == bulk->requests.size();
    for (size_t i = 0; plain && i < leaves.size(); i++)
    {
        plain = leaves[i].name == bulk->requests[i].name;
    }
    if (plain) // a request for every leaf: no need to look for each
    {
        bulk->leaves = leaves;
        for (size_t i = 0; i < leaves.size(); i++)
        {
            bulk->leaves[i].request = (int)i;
            bulk->requests[i].first_leaf = (int)i;
            bulk->requests[i].leaf_count = 1;
            bulk->requests[i].error.clear();
        }
        bulk->coming.push_back({ BulkEventKind::LAYOUT, -1 });
        return;
    }
    for (size_t r = 0; r < bulk->requests.size(); r++)
    {
        BulkRequest& request = bulk->requests[r];
        request.first_leaf = (int)bulk->leaves.size();
        for (BulkLeaf leaf : leaves)
        {
            if (decide_is_under(decide_fold(leaf.name), decide_fold(request.name)))
            {
                leaf.request = (int)r;
                bulk->leaves.push_back(leaf);
            }
        }
        request.leaf_count = (int)bulk->leaves.size() - request.first_leaf;
        bool gone = request.leaf_count == 0;
        if (gone && request.problem == BulkProblem::NONE)
        {
            request.problem = BulkProblem::NOT_FOUND;
            request.error = "no such tag";
        }
        else if (!gone)
        {
            request.problem = BulkProblem::NONE;
            request.error.clear();
        }
    }
    bulk->coming.push_back({ BulkEventKind::LAYOUT, -1 });
}

void fake_bulk_set(Bulk* bulk, const char* name, const BulkValue& value)
{
    for (BulkLeaf& leaf : bulk->leaves)
    {
        if (leaf.name == name)
        {
            leaf.value = value;
            bulk->coming.push_back({ BulkEventKind::UPDATED, leaf.request });
        }
    }
}

void fake_bulk_set_leaf(Bulk* bulk, int leaf, const BulkValue& value)
{
    bulk->leaves[leaf].value = value;
    bulk->coming.push_back({ BulkEventKind::UPDATED, bulk->leaves[leaf].request });
}

void fake_bulk_all_bad(Bulk* bulk)
{
    for (BulkLeaf& leaf : bulk->leaves)
    {
        leaf.value.good = false;
    }
    for (size_t i = 0; i < bulk->requests.size(); i++)
    {
        if (bulk->requests[i].leaf_count > 0)
        {
            bulk->coming.push_back({ BulkEventKind::UPDATED, (int)i });
        }
    }
}

void fake_bulk_problem(Bulk* bulk, const char* name, BulkProblem problem, const char* error)
{
    for (BulkRequest& request : bulk->requests)
    {
        if (request.name == name)
        {
            request.problem = problem;
            request.error = error;
        }
    }
}

void fake_bulk_type(Bulk* bulk, const char* name, const char* type)
{
    for (BulkRequest& request : bulk->requests)
    {
        request.type = request.name == name ? type : request.type;
    }
}

void fake_bulk_stall(Bulk* bulk, int ms)
{
    bulk->stall_ms = ms;
}

Bulk* bulk_create(const char* name, const char*)
{
    Bulk* bulk = new Bulk;
    bulk->name = name;
    bulks.push_back(bulk);
    return bulk;
}

void bulk_destroy(Bulk* bulk)
{
    std::erase(bulks, bulk);
    delete bulk;
}

int bulk_add(Bulk* bulk, const char* name, int period_ms)
{
    BulkRequest request;
    request.name = name;
    request.period_ms = period_ms;
    bulk->requests.push_back(request);
    return (int)bulk->requests.size() - 1;
}

void bulk_tick(Bulk* bulk)
{
    Sleep((DWORD)bulk->stall_ms);
    bulk->stall_ms = 0;
    bulk->events.swap(bulk->coming);
    bulk->coming.clear();
}

const std::vector<BulkEvent>& bulk_events(const Bulk* bulk)
{
    return bulk->events;
}

const std::vector<BulkRequest>& bulk_requests(const Bulk* bulk)
{
    return bulk->requests;
}

const std::vector<BulkLeaf>& bulk_leaves(const Bulk* bulk)
{
    return bulk->leaves;
}

const BulkStatus& bulk_status(const Bulk* bulk)
{
    return bulk->status;
}

void bulk_wait(Bulk* const*, int, int max_ms)
{
    Sleep((DWORD)max_ms);
}
