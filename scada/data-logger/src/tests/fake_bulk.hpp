#pragma once

// Stands in for the library's bulk reading, so that the logger can be tested with PLCs that do
// exactly what a test says. Linked into the tests in place of the library's bulk.cpp.

#include "bulk.hpp"

Bulk* fake_bulk_find(const char* name);

// What the next tick brings. Leaves belong to the request whose name they start with.
void fake_bulk_state(Bulk* bulk, BulkState state, BulkMode mode, const char* error);
void fake_bulk_layout(Bulk* bulk, const std::vector<BulkLeaf>& leaves);
void fake_bulk_set(Bulk* bulk, const char* leaf, const BulkValue& value);
void fake_bulk_set_leaf(Bulk* bulk, int leaf, const BulkValue& value); // quick, for very many
void fake_bulk_all_bad(Bulk* bulk);
// Without leaves from the next layout on, and why.
void fake_bulk_problem(Bulk* bulk, const char* request, BulkProblem problem, const char* error);
void fake_bulk_type(Bulk* bulk, const char* request, const char* type);
void fake_bulk_stall(Bulk* bulk, int ms); // the next tick takes this long
