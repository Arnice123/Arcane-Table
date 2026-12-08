-- expect: timeout
-- The hook must fire inside coroutines, and coroutine.resume must not swallow the timeout.
function run()
  local co = coroutine.create(function() while true do end end)
  local ok, err = coroutine.resume(co)
  error("resume returned instead of timing out: " .. tostring(ok) .. " " .. tostring(err))
end
