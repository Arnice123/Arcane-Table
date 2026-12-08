-- expect: timeout
-- Catching the timeout error with pcall and carrying on must not work.
function run()
  while true do
    pcall(function() while true do end end)
  end
end
