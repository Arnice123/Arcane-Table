// Spike S5: the sandbox written with sol2 on top of the same safety core.
#pragma once

#include <memory>

#include "sandbox.hpp"

namespace arcane::spike::s5 {

std::unique_ptr<ISandbox> make_sol_sandbox();

}  // namespace arcane::spike::s5
