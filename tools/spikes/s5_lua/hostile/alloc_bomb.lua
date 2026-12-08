-- expect: oom
-- Grows a global table until the allocator refuses. The runner then unloads this plugin and checks the memory comes back (the victim plugin must still run).
-- Big pieces built from a 1 KB block, so the cap is reached in ~64 fast steps.
-- (string.rep copies its input once per repetition, so rep("x", 2^20) is slow in a Debug build, and the time limit would fire first: still safe, but then this script would not be testing the memory cap.)
hoard = {}
function run()
  local block = ("x"):rep(1024)
  local i = 0
  while true do
    i = i + 1
    hoard[i] = block:rep(1024) .. i
  end
end
