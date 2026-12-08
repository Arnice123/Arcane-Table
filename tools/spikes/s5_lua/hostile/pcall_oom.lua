-- expect: oom
-- Catching the out-of-memory error with pcall and trying again must not work either.
function run()
  local block = ("x"):rep(1024)
  while true do
    pcall(function()
      local t = {}
      while true do t[#t + 1] = block:rep(1024) end
    end)
  end
end
