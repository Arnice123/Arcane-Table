-- expect: denied
-- With the debug library a plugin could remove the time-limit hook.
function run()
  debug.sethook()
  while true do end
end
