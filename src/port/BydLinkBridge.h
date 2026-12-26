#pragma once

// Adapter from the C++ BydLink interface to the C function table used by the
// portable control layer. The returned table keeps a pointer to `link`, which
// must outlive the controller.

#include "BydLink.h"
#include "byd_link_types.h"

byd_link_ops_t byd_link_ops_from_cpp(BydLink* link);
