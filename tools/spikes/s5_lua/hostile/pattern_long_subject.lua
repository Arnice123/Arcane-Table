-- expect: denied
-- One quantifier is enough on a long subject: ".-b" over 200 KB of "a" is ~2e10 steps.
function run()
  local s = ("a"):rep(200000)
  return string.find(s, ".-b")
end
