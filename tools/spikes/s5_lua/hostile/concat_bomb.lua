-- expect: oom
-- Doubling a string with .. is not guarded like string.rep: the memory cap must stop it.
function run()
  local s = "x"
  while true do s = s .. s end
end
