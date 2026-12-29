#pragma once
#include <cstdint>
#include <array>
#include <cstddef>
namespace atx::bundle {
constexpr int capacity=128;
// id is the row in the current immutable XFeat map, not a descriptor hash.
struct Observation {
    uint32_t id;
    float u,v,x,y,z,nx,ny,nz,range;
};
static_assert(sizeof(Observation)==40);
struct Packet {
    int count=0;
    std::array<Observation,capacity> features{};
};
}
