-- expect: denied
-- Classic backtracking blowup: seven lazy quantifiers that can never match.
-- Unguarded, this runs inside one C function that the time limit cannot interrupt.
function run()
  local s = ("a"):rep(30)
  return s:find("(.-)(.-)(.-)(.-)(.-)(.-)(.-)b")
end
