-- expect: timeout
-- Same as pcall_swallow, through xpcall and a message handler that "handles" the error.
function run()
  while true do
    xpcall(function() while true do end end, function(e) return e end)
  end
end
