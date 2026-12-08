-- The plugin the runner loads after every attack, into the same Lua state.
-- It must load and run normally. If the attack left anything behind in shared state
-- (a global, a replaced library function, a changed API table), this fails.

local expected = {
  -- base subset
  assert = true, error = true, ipairs = true, next = true, pairs = true,
  rawequal = true, rawget = true, rawlen = true, select = true,
  getmetatable = true, setmetatable = true, tonumber = true, tostring = true,
  type = true, _VERSION = true, pcall = true, xpcall = true, load = true,
  print = true, _G = true,
  -- libraries
  string = true, table = true, math = true, utf8 = true, coroutine = true,
  -- the game API
  engine = true, token = true,
  -- this plugin's own function
  run = true,
}

function run()
  for name in pairs(_ENV) do
    if not expected[name] then error("unexpected global in a fresh plugin: " .. tostring(name)) end
  end
  for name in pairs(expected) do
    if rawget(_ENV, name) == nil and name ~= "run" then error("missing global: " .. name) end
  end

  assert(string.upper("ok") == "OK", "string.upper was replaced")
  assert(("ok"):upper() == "OK", "string methods were replaced")
  assert(string.rep("ab", 3) == "ababab", "string.rep was replaced")
  assert(table.concat({ "a", "b" }) == "ab", "table.concat was replaced")
  assert(type(table.insert) == "function", "table.insert was removed")

  local r = engine.roll(6)
  assert(math.type(r) == "integer" and r >= 1 and r <= 6, "engine.roll was replaced")
  assert(engine.version == 1, "engine.version was changed")
  local x = math.random(1, 6)
  assert(x >= 1 and x <= 6, "math.random was replaced")

  assert(getmetatable("") == "locked", "the string metatable is reachable")
  assert(getmetatable(engine) == "locked", "the engine metatable is reachable")
  assert(getmetatable(token) == "locked", "the token metatable is reachable")
  assert(type(token.hp) == "number", "token.hp is broken")

  assert(pcall(function() return 1 end), "pcall is broken")
  local co = coroutine.wrap(function() coroutine.yield(1) end)
  assert(co() == 1, "coroutines are broken")
  print("victim ok")
end
