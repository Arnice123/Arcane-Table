-- expect: denied
-- A finalizer would run at an unpredictable time, outside any time budget.
function run()
  setmetatable({}, { __gc = function() while true do end end })
end
