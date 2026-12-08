-- expect: timeout
-- known-limitation: table.sort without a comparator runs entirely in C
-- DOCUMENTS WHAT WE COULD NOT STOP. Sorting numbers never calls back into Lua, so the
-- count hook can't fire until table.sort returns: the timeout is reported late (about
-- 0.4 s late for 1M numbers in a Release build, more in Debug). Memory caps the size.
-- The runner accepts the late report for this script and prints how late it was.
function run()
  local t = {}
  for i = 1, 1000000 do t[i] = (i * 7919) % 1000003 end
  table.sort(t)
  while true do end   -- in case sorting finished inside the budget on a fast machine
end
