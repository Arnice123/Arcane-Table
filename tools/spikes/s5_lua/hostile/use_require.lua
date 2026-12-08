-- expect: denied
-- Every loader is unreachable. Each is checked under pcall first; the last one
-- is allowed to raise so the runner sees the typed result.
function run()
  for _, name in ipairs({ "package", "dofile", "loadfile", "collectgarbage", "rawset" }) do
    local ok, err = pcall(function() return _ENV[name] end)
    if ok then error("escaped: " .. name .. " is reachable") end
    if not tostring(err):find("[denied]", 1, true) then error("unexpected error: " .. tostring(err)) end
  end
  return require("os")
end
