-- expect: ok
-- Checkpoint L2: only the whitelisted libraries exist. rawget never raises, so this checks the names are really absent, not just guarded.
function run()
  for _, name in ipairs({ "os", "io", "debug", "package", "require", "dofile",
                          "loadfile", "collectgarbage", "rawset", "warn" }) do
    assert(rawget(_ENV, name) == nil, name .. " is reachable")
  end
  for _, name in ipairs({ "string", "table", "math", "utf8", "coroutine" }) do
    assert(type(rawget(_ENV, name)) == "table", name .. " is missing")
  end
  assert(string.dump == nil, "string.dump is reachable")
  assert(math.randomseed == nil, "math.randomseed is reachable")
  assert(_G == _ENV, "_G is not the plugin's own environment")
end
