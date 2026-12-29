#pragma once
#include "Mix.h"
namespace atx::mix {
// Borrow immutable pointers after go_map_bound/go_map or after the final go_add.
// No more appends are permitted while the view is used. Do not outlive go_destroy.
Map view(const void* handle);
}
