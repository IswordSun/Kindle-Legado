-- A separate, non-graphical readiness publisher while the real KAF is paused.
local state = assert(arg[1])
local stat_file = assert(io.open('/proc/self/stat'))
local stat = stat_file:read('*a'); stat_file:close()
local pid, fields = stat:match('^(%d+) %b() (.*)$')
local values = {}; for value in fields:gmatch('%S+') do values[#values+1] = value end
local journal = assert(io.open(state .. '/power-route.pid', 'w'))
journal:write(pid, ' ', assert(values[20]), '\n'); journal:close()
local lipc = require('liblipclua')
local name = os.getenv('KL_CORE_READINESS_NAME') or 'com.isword.legado.power'
assert(name == 'com.isword.legado.power' or name == 'com.lab126.kaf')
local handle = assert(lipc.init(name))
local ready = assert(handle:register_int_property('frameworkStarted', 'r'))
ready.value = 1
-- powerd also checks that Blanket has no boot splash loaded. The real Blanket
-- remains paused: this publisher is read-only and never draws a system screen.
local modules = assert(handle:register_string_property('load', 'r'))
modules.value = ''
local marker = assert(io.open(state .. '/power-route.ready', 'w')); marker:close()
while true do lipc.run_event_loop(1) end
