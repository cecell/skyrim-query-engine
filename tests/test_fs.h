// The tests' std::filesystem calls take skqe's path rules too (src/platform/fs.h): fixtures are built with
// Windows-style paths and land where skqe looks for them on Linux.
#pragma once

#include "platform/fs.h"

namespace tfs = skqe::pfs;
