-- expect: timeout
-- A proper tail call never grows the stack, so only the time limit can stop it.
local function f() return f() end
function run()
  return f()
end
