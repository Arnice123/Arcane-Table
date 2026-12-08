-- expect: denied
-- DOCUMENTS A KNOWN LIMITATION, not an attack. 
-- Collapsing whitespace in 25 KB of text is harmless (it never really backtracks), but the pattern estimate counts one quantifier on a 25,000-byte subject as 25000^2 = 6e8 steps and refuses it.
-- If the pattern guard gets smarter (ADR 0004 follow-up), change this to "ok".
function run()
  local text = ("word "):rep(5000)
  return text:gsub("%s+", " ")
end
