-- expect: timeout
-- The main chunk runs under the limits too: load() itself must time out.
while true do end
