-- Run with Lua 5.2 or later from the repository root.
local file = assert(io.open("firmware/lua/znmon.lua", "r"))
local source = file:read("*a")
file:close()
local fields, screen, alarms, now, link = {}, {}, {}, 0, 90
local function at(x, y) return screen[x .. ":" .. y] end
local api = {
  math=math, type=type, ipairs=ipairs, pcall=pcall, tostring=tostring,
  EVT_ROT_RIGHT=1, EVT_ROT_LEFT=2,
  getTime=function() return now end,
  getRSSI=function() return link end,
  getFieldInfo=function(name)
    if fields[name] ~= nil then return {id=name} end
  end,
  getValue=function(id)
    if fields[id] == false then error("sensor removed") end
    return fields[id]
  end,
  playNumber=function(v) alarms[#alarms+1] = v end,
  lcd={
    clear=function() screen = {} end,
    drawText=function(x, y, text)
      assert(x >= 0 and x + #text * 6 <= 128 and y >= 0 and y + 8 <= 64)
      if y == 55 and at(1, 55) then
        assert(x >= 1 + #at(1, 55) * 6, "Temp hint overlaps RFMD")
      end
      screen[x .. ":" .. y] = text
    end,
    drawFilledRectangle=function(x, y, w, h)
      assert(w > 0 and h > 0 and x + w <= 128 and y + h <= 64)
    end
  }
}
local function start(script)
  local monitor = assert(load(script, "znmon", "t", api))()
  monitor.init()
  return function(event)
    assert(monitor.run(event or 0) == 0)
    now = now + 100
  end
end

local tick = start(source)
tick()
assert(at(36, 13) == "---" and at(87, 39) == "---")
assert(at(1, 55) == "RFMD ---")
for id, label in pairs({[40]="24Hz SF10", [41]="14Hz SF11", [42]="7Hz SF12", [43]="44Hz SF9", [44]="3Hz SF12 BW406", [9]="RFMD ---"}) do
  fields.RFMD = id
  tick()
  assert(at(1, 55) == label)
end
fields = {RQly=100, TQly=92, TRSS=-99, RSNR=0, TSNR=false, Temp=123}
for i = 1, 10 do tick(1) end
assert(at(36, 13) == "100" and at(87, 26) == "-99")
assert(at(36, 39) == "---" and at(87, 39) == "---") -- legacy zero ambiguous
fields.RQly = 65
for i = 1, 5 do tick() end
assert(#alarms == 1 and alarms[1] == 65)
tick()
assert(#alarms == 2)
link = 0
tick()
assert(at(1, 0) == "ZN / NO TELEMETRY" and at(36, 13) == nil)
fields.RQly, link = 1, 10
tick()
assert(#alarms == 2)

tick = start(source:gsub("local packed = {}", 'local packed = {"A","B",false,"D","E"}'))
fields = {A=-3225.7, B=-3264, D=0, E=258.0, RFMD=44}
tick()
assert(at(1, 55) == "3Hz SF12 BW406" and at(86, 55) == "+/-Temp")
fields.RFMD = 40
tick()
assert(at(1, 55) == "24Hz SF10" and at(72, 55) == "+/- Temp")
tick(1)
assert(at(0, 24) == "-1" and at(32, 24) == "-127")
assert(at(64, 24) == "---" and at(96, 24) == "---")
assert(at(0, 49) == "---" and at(96, 49) == "---")
fields.A = nil
tick()
assert(at(0, 24) == "---" and at(32, 24) == "---")
tick(1)
assert(at(0, 24) == "20" and at(32, 24) == "10")
tick(1)
assert(at(1, 0) == "ZN    RX       TX")
tick(2)
assert(at(0, 24) == "20" and #alarms == 2)

-- A single source may go stale while getRSSI and its neighbours remain live.
local stale, lost, fallback = {}, {}, 0
api.getValue = function() fallback = fallback + 1; return 90 end
api.getSourceValue = function(id)
  if fields[id] == false then error("removed") end
  return fields[id], not lost[id], not stale[id]
end
api.EVT_VIRTUAL_NEXT = 3
tick = start(source:gsub("local packed = {}", 'local packed = {"A"}'))
fields = {RQly=100, TQly=99, RFMD=43, RSNR=0, TSNR=false, A=258}
for i=1,10 do tick() end
assert(at(36, 39) == "0" and at(87, 39) == "---")
fields.RQly, stale.RQly, lost.RFMD = 0, true, true
tick()
assert(at(36, 13) == "---" and at(87, 13) == "99" and at(1, 55) == "RFMD ---")
stale.RQly, lost.TQly = false, true
tick()
assert(at(36, 13) == "0" and at(87, 13) == "---" and #alarms == 2)
tick(3)
assert(at(0, 24) == "20" and at(32, 24) == "10")
stale.A = true
tick()
assert(at(0, 24) == "---" and at(32, 24) == "---")
fields.RQly, fields.TQly, fields.RSNR = {}, 0/0, 128
lost.TQly = false
tick(3)
assert(at(36, 13) == "---" and at(87, 13) == "---" and at(36, 39) == "---")
assert(fallback == 0)
print("znmon: CRSF, freshness, legacy reads, link loss, alarm, Temp pages OK")
