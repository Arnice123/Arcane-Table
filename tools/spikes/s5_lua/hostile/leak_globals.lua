-- expect: ok
-- A plugin may set its own globals freely. The victim plugin, loaded after this one into the same state, must not see any of them.
secret = 42
_G.also_secret = true
function run()
  hp_bonus = 5
  token.hp = token.hp + 1
end
