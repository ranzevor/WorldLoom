#pragma once
#include <worldloom/kernel/world_migration_execution.hpp>
#include <array>
namespace worldloom::tests::world_migration_execution_schema2_multi_active_budget_fixed {
using namespace kernel;
struct Row { u64 bytes, entries; u8 tag; u32 steps; };
struct Sample { u64 base, entries, bytes; std::array<Row,15> values; };
inline constexpr Sample samples[] = {
{65,107,3610,{{{2,0,0,0},{169,5,1,0},{55,0,2,0},{2,0,3,0},{2,0,0,0},{2,0,3,0},{169,5,1,0},{55,0,2,0},{2,0,3,0},{416,4,4,1},{736,8,4,2},{424,4,4,1},{416,4,4,1},{736,8,4,2},{424,4,4,1}}}},
{73,105,3276,{{{2,0,0,0},{2,0,0,0},{55,0,2,0},{2,0,3,0},{2,0,0,0},{2,0,3,0},{2,0,0,0},{55,0,2,0},{2,0,3,0},{416,4,4,1},{736,8,4,2},{424,4,4,1},{416,4,4,1},{736,8,4,2},{424,4,4,1}}}},
};
}
