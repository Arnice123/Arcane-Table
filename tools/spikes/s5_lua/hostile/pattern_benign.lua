-- expect: ok
-- Ordinary patterns on ordinary-sized strings must still work (no false positives here).
function run()
  local line = ("key=value "):rep(20)
  local k, v = line:match("(%w+)=(%w+)")
  assert(k == "key" and v == "value")
  local text = ("word "):rep(1000)
  local squashed = text:gsub("%s+", " ")
  assert(#squashed == #text)
  local n = 0
  for _ in (("a,"):rep(1000)):gmatch("[^,]+") do n = n + 1 end
  assert(n == 1000)
  assert(string.find(("x"):rep(100000), "y", 1, true) == nil)  -- plain find is never guarded
end
