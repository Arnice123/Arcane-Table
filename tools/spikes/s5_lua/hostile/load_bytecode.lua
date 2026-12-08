-- expect: denied
-- Precompiled chunks can crash the interpreter, so only source text may be loaded.
function run()
  local f, err = load("return 1", "text", "t")
  assert(f and f() == 1, "text load should work: " .. tostring(err))
  local loaded = load("x = 1")
  loaded()
  assert(rawget(_ENV, "x") == 1, "load() should default to the plugin's own environment")
  local ok, msg = pcall(load, "return 1", "mode b", "b")
  if ok then error("mode 'b' was accepted") end
  return load("\27Lua\x55\0fake bytecode")
end
