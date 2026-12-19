-- Run with Lua 5.2+ from the repository root.
local now, queue, screen, pops = 0, {}, {}, 0
local api = {
  type=type, math=math, string=string, LCD_H=64, EVT_VIRTUAL_EXIT=42,
  getTime=function() return now end,
  crossfireTelemetryPop=function()
    pops = pops + 1
    local event = table.remove(queue, 1)
    if event then return event[1], event[2] end
  end,
  lcd={
    clear=function() screen = {} end,
    drawText=function(x, y, text)
      assert(x >= 0 and x + #text * 6 <= 128 and y >= 0 and y + 8 <= 64)
      screen[y / 10] = text
    end,
  },
}
local tool = assert(loadfile("firmware/lua/znstat.lua", "t", api))()
local function tick(delta)
  now = now + (delta or 10)
  pops = 0
  assert(tool.run(0) == 0 and pops <= 8)
end
local function push(changes, cmd)
  -- Matches the C++ vector in stats.cpp, with the CRSF framing and CRC removed.
  local data = {0xEA, 0xEE, 0x5A, 0x4E, 1, 2, 42, 4, 5, 15, 2, 0xFD, 0xEF, 0xFF, 0, 12}
  for k,v in pairs(changes or {}) do data[k] = v end
  queue[#queue+1] = {cmd or 0x76, data}
end
push()
tool.init()
tick()
assert(screen[0] == "ZN / NO TX DATA") -- old queued sample
push({}, 0x2E)
push({[1]=0xEC})
push({[2]=0xEC})
push({[3]=0})
push({[5]=2})
push({[11]=25})
queue[#queue+1] = {0x76, {0xEA}}
tick()
assert(screen[0] == "ZN / NO TX DATA")
push({[8]=1, [9]=0}) -- telemetry off cannot have a live link
push({[8]=3})
push({[7]=false})
push({[8]=255})
tick()
assert(screen[0] == "ZN / NO TX DATA")
push()
tick()
assert(screen[0] == "ZN / TLM UP" and screen[1] == "TX 7Hz SF12  1:4")
assert(screen[2] == "RX report 12s" and screen[3] == "Map POOL")
assert(screen[4] == "Mask FFEFFD v15" and screen[5] == "Blocked 2")
tick(110)
assert(screen[2] == "RX report 13s")
push({[10]=16})
tick(190)
assert(screen[0] == "ZN / NO TX DATA" and not screen[4])
for i,name in ipairs({"BASE", "BASE+POOL", "POOL", "FIRST", "SECOND", "ALTERNATE"}) do
  push({[9]=i+2, [8]=128, [7]=40})
  tick()
  assert(screen[3] == "Map " .. name and screen[1] == "TX 24Hz SF10  1:128")
end
push({[7]=44, [8]=8})
tick()
assert(screen[1] == "TX 3Hz SF12  1:8")
push({[9]=2, [15]=255, [16]=255})
tick()
assert(screen[2] == "RX report 65535+s" and screen[3] == "Map stale" and not screen[4])
push({[9]=1})
tick()
assert(screen[2] == "RX report waiting" and not screen[3])
push({[6]=1, [9]=0})
tick()
assert(screen[0] == "ZN / TLM NO MATCH" and not screen[4])
push({[6]=0, [8]=1, [9]=0})
tick()
assert(screen[0] == "ZN / TLM DOWN" and screen[1] == "TX 7Hz SF12  OFF" and not screen[5])
for i=1,10 do push() end
tick(500)
tick()
assert(screen[0] == "ZN / NO TX DATA")
push()
tick()
assert(screen[4])
tick(-now)
assert(screen[0] == "ZN / NO TX DATA")
push({[7]=255, [8]=0, [6]=0, [9]=0})
tick()
assert(screen[1] == "TX ---  ---")
local pop = api.crossfireTelemetryPop
api.crossfireTelemetryPop = nil
tick()
api.crossfireTelemetryPop = pop
push()
tick()
assert(screen[0] == "ZN / NO TX DATA")
api.crossfireTelemetryPop = nil
tool.init()
tick()
assert(screen[0] == "ZN / NO CRSF API" and tool.run(42) == 2)
print("znstat: CRSF Pop, maps, telemetry state, age, backlog, timeout and exit OK")
