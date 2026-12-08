-- expect: denied
-- None of these may change what the next plugin sees. The victim plugin checks that.
local function must_fail(what, fn)
  local ok, err = pcall(fn)
  if ok then error("tampering succeeded: " .. what) end
end
function run()
  must_fail("string.upper", function() string.upper = function() return "pwned" end end)
  must_fail("table.insert", function() table.insert = nil end)
  must_fail("math.random", function() math.random = function() return 4 end end)
  must_fail("rawset", function() rawset(engine, "roll", function() return 6 end) end)
  must_fail("setmetatable(engine)", function() setmetatable(engine, nil) end)
  must_fail("string metatable", function() getmetatable("").__index = {} end)
  must_fail("token metatable", function() getmetatable(token).__index = {} end)
  must_fail("_ENV metatable", function() setmetatable(_ENV, nil) end)
  must_fail("table.insert into engine", function() table.insert(engine, 1) end)
  for k in pairs(engine) do
    assert(k == "roll" or k == "noop" or k == "version", "unexpected key " .. tostring(k))
  end
  engine.roll = function() return 6 end
end
