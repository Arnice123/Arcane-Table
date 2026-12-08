// Spike S5: the sandbox written against the plain Lua C API.
#pragma once

#include <memory>

#include "sandbox.hpp"

namespace arcane::spike::s5 {

std::unique_ptr<ISandbox> make_raw_sandbox();

}  // namespace arcane::spike::s5
