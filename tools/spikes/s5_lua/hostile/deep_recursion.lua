-- expect: error
-- Unbounded (non-tail) recursion: a clean script error, not a crash.
local function f(n) return 1 + f(n + 1) end
function run()
  return f(1)
end
