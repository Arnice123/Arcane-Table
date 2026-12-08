-- expect: denied
-- "a?" repeated n times then "a" n times, on n "a"s: exponential in n. Unguarded, n = 26 ran for 5 s inside one string.find (Release build), out of reach of the time limit.
function run()
  local n = 26
  local s = ("a"):rep(n)
  return s:find(("a?"):rep(n) .. ("a"):rep(n))
end
