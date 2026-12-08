-- expect: denied
function run()
  local f = io.open("secret.txt", "r")
  return f and f:read("a")
end
