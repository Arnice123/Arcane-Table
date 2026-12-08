-- expect: denied
-- Method syntax goes through the string metatable to the real string table, so the guard must be installed there, not only on the plugin's string proxy.
function run()
  return ("x"):rep(1 << 30)
end
