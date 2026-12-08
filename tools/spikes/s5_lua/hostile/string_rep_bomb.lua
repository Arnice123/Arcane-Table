-- expect: denied
-- Refused before anything is allocated.
function run()
  return string.rep("x", 2^30)
end
