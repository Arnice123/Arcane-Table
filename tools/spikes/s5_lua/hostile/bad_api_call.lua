-- expect: error
-- The bound C++ function rejects its arguments. In sol2 this is a C++ exception (Token::move throws std::out_of_range) that sol2 must turn into a Lua error.
-- The argument is an integer on purpose: sol2 with safeties on rejects a float such as 1e9 before the function is even called, which would not test the exception path.
function run()
  token:move(1000000000, 0)
end
