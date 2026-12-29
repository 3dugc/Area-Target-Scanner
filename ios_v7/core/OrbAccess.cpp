// Build this instead of GuidedOrb.cpp in the experimental host.
#include "GuidedOrb.cpp"
#include "OrbAccess.h"
namespace atx::mix {
Map view(const void* handle) {
    if (!handle) return {};
    const auto& db=*static_cast<const DB*>(handle);
    return {db.mappedRows?db.mappedRows:int(db.ids.size()),db.idData(),db.xyzData(),db.descData()};
}
}
