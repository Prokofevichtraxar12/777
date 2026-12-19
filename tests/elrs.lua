-- Run from repo root with Lua 5.2+. Drive the real tool through the EdgeTX
-- entry points and a CRSF byte queue, not direct access to its field tables.
local mock = dofile("firmware/lua/mockup/elrsmock.lua")
local bytes = mock.bytes
local TX, RADIO, RX = 0xEE, 0xEA, 0xEC
local ENTER, NEXT, PREV, EXIT = 1, 2, 3, 4
local now, queue, screen, writes = 0, {}, {}, {}
local pings, polls, reads, chunks, pops = 0, 0, 0, 0, 0
local rate, ratio, power, pending = 2, 0, 1
local txReads, deferRatio, waitingRatio = {}, false, false
local showStd = false
local busy, popup, protocol = false, nil, true
local rowEnd = {}

local function fields()
  -- TXModuleParameters.cpp order/encoding for the first two slow-link fields.
  local unit = showStd and ratio == 0 and (rate == 4 and " (1:8)" or " (1:4)") or ""
  return {
    bytes(0, 9, "Packet Rate", "7Hz;14Hz;24Hz;44Hz;3Hz", rate, 0, 4, 0, ""),
    ratio and bytes(0, 9, "Telem Ratio", "Std;;;;;1:16;1:8;1:4;1:2", ratio, 0, 8, 0, unit)
          or bytes(0, 12, "Other", "Legacy"),
    bytes(0, 11, "TX Power", 4, 255),
    bytes(3, 9, "Max Power", "10;25;50", power, 0, 2, 0, "mW"),
    bytes(0, 9, "Locked", ";Hybrid", 1, 0, 1, 0, ""),
    bytes(0, 137, "Hidden", "A;B", 1, 0, 1, 0, ""),
    bytes(0, 13, "Enable WiFi", 0, 200, ""),
    bytes(0, 12, "Version", "1.0"),
    bytes(0, 15, "Unknown"),
    bytes(0, 3, "Offset", 255,254, 255,246, 0,10, 0,0, ""),
  }
end

local rxFields = {
  bytes(0, 12, "Receiver", "OK"),
  bytes(0, 11, "RC age (ms)", 3, 4, 5, 6, 255),
  bytes(2, 12, "CH1-5 / 6", "- / 42"),
  bytes(2, 12, "CH7 / 8", "2000 / 10000"),
  bytes(2, 12, "CH9 / 10", "12345 / 67890"),
  bytes(2, 12, "CH11 / 12", ">99999 / >99999"),
}

local function reply(cmd, data)
  queue[#queue+1] = {cmd, data}
end
local function identify(id, count)
  reply(0x29, bytes(RADIO, id, id == TX and "ZN TX" or "ZN RX",
    0x45,0x4C,0x52,0x53, 0,0,0,0, 0,1,0,0, count,0))
end
local function push(cmd, data)
  if not protocol then return nil end
  assert(data[2] == RADIO)
  local id, arg = data[3], data[4]
  if cmd == 0x28 then
    assert(data[1] == 0 and #data == 2)
    pings = pings + 1
    if pings == 1 then
      reply(0x29, bytes(RADIO, TX, 65)) -- unterminated name
      reply(0x29, bytes(RADIO, TX, "short"))
      identify(RX, #rxFields) -- arriving first must not stop TX discovery
    else
      identify(TX, #fields())
    end
  elseif cmd == 0x2C then
    assert(#data == 4)
    reads = reads + 1
    if reads == 1 then
      reply(0x2B, {RADIO, TX, id, 0, 0, 9, 65}) -- retry truncated field
    elseif data[1] == RX then
      reply(0x2B, mock.chunk(RX, id, rxFields[id], arg, 56))
    else
      assert(data[1] == TX)
      if arg == 0 then txReads[#txReads+1] = id end
      if arg > 0 then
        chunks = chunks + 1
        reply(0x2B, {RADIO, RX, id, 0, 0}) -- unrelated device, same ID
        reply(0x2B, {RX, TX, id, 0, 0}) -- wrong destination
      end
      reply(0x2B, mock.chunk(TX, id, fields()[id], arg, 18))
    end
  elseif cmd == 0x2D then
    assert(data[1] == TX)
    if id == 0 then
      assert(arg == 0)
      polls = polls + 1
      local warning = pending and "Rate: wait RX" or waitingRatio and "TLM: wait RX"
      reply(0x2E, bytes(RADIO, TX, 1, 1, 44, warning and 17 or 1, warning or ""))
    else
      if busy then return false end
      writes[#writes+1] = data
      if id == 1 then pending = arg
      elseif id == 2 then
        if not deferRatio then ratio = arg end
      elseif id == 4 then power = arg
      elseif id == 7 then
        local state = ({[1]=3, [4]=2, [5]=0, [6]=0})[arg]
        assert(state)
        local info = state == 3 and "Enter WiFi Update?" or state == 2 and "WiFi Running..." or ""
        reply(0x2B, mock.chunk(TX, id, bytes(0,13,"Enable WiFi",state,200,info), 0, 56))
      else assert(id == 10, "unintended write") end
    end
  else error("unexpected CRSF command") end
  return true
end

local api = {
  type=type, math=math, string=string, ipairs=ipairs, pcall=pcall, tostring=tostring,
  LCD_W=128, LCD_H=64, INVERS=1, BLINK=2, BOLD=4, RIGHT=8, SMLSIZE=16, GREY_DEFAULT=0,
  EVT_VIRTUAL_ENTER=ENTER, EVT_VIRTUAL_NEXT=NEXT, EVT_VIRTUAL_PREV=PREV, EVT_VIRTUAL_EXIT=EXIT,
  getVersion=function() return "2.11", "tx12-simu", 2, 11, 0, "EdgeTX" end,
  getTime=function() return now end,
  crossfireTelemetryPush=push,
  crossfireTelemetryPop=function()
    pops = pops + 1
    local frame = table.remove(queue, 1)
    if frame then return frame[1], frame[2] end
  end,
  popupConfirmation=function(title, message, event)
    popup = title
    if event == ENTER then return "OK" elseif event == EXIT then return "CANCEL" end
  end,
  lcd={
    clear=function() screen, rowEnd = {}, {} end,
    drawFilledRectangle=function(x,y,w,h)
      assert(x >= 0 and y >= 0 and x+w <= 128 and y+h <= 64)
    end,
    drawGauge=function(x,y,w,h,v,max) assert(v >= 0 and v <= max) end,
    drawText=function(x,y,text,flags)
      local width = #text * (flags >= 16 and 5 or 6)
      if flags % 16 >= 8 then x = x - width end
      assert(x >= 0 and x+width <= 128 and y >= 0 and y+8 <= 64, text)
      if y >= 11 then
        assert(x >= (rowEnd[y] or 0), "overlapping columns: " .. text)
        rowEnd[y] = x + width
      end
      screen[text] = flags
    end,
  }
}
local function start()
  local tool = assert(loadfile("firmware/lua/elrs.lua", "t", api))()
  tool.init()
  return function(event, dt)
    pops, popup = 0, nil
    now = now + (dt or 5)
    local result = tool.run(event or 0)
    assert(pops <= 8)
    return result
  end
end

api.crossfireTelemetryPush = nil
local tick = start()
assert(tick() == 0 and screen["No CRSF API"] and tick(EXIT) ~= 0)
api.crossfireTelemetryPush, protocol = push, false
tick = start()
assert(tick() == 0 and screen["CRSF not enabled"] and tick(EXIT) ~= 0)

protocol = true
tick = start()
local function settle()
  for i=1,30 do assert(tick() == 0) end
end
assert(tick() == 0 and screen["Waiting for TX..."])
tick()
tick(nil, 101)
tick()
tick(ENTER) -- no write or edit through the partial menu
settle()
assert(pings == 2 and polls > 0 and reads > #fields() and chunks > 0)
assert(screen["Zarnitsa 1"] and screen["1/300 C"] and screen["Packet Rate"])
assert(screen["24Hz"] == api.INVERS and not screen.Hidden and not screen.Unknown)
tick(ENTER)
tick(PREV)
assert(screen["14Hz"] == api.INVERS + api.BLINK)
tick(EXIT)
settle()
assert(#writes == 0 and screen["24Hz"])
tick(ENTER)
tick(NEXT)
assert(screen["44Hz"])
tick(NEXT)
assert(screen["3Hz"] == api.INVERS + api.BLINK)
tick(PREV)
busy = true
tick(ENTER)
assert(#writes == 0 and screen["Not sent - retry"])
busy = false
tick(ENTER)
assert(#writes == 1 and #writes[1] == 4 and writes[1][3] == 1 and writes[1][4] == 3)
settle()
assert(screen["24Hz"] and screen["Rate: wait RX"]) -- not yet committed
rate, pending = pending, nil
settle()
assert(screen["44Hz"] and #writes == 1)
tick(NEXT)
tick(ENTER)
tick(NEXT)
assert(screen["1:16"])
tick(ENTER)
settle()
assert(#writes == 2 and ratio == 5 and screen["1:16"])
tick(NEXT)
tick(ENTER)
assert(screen["TX Power"] and screen["25mW"])
tick(ENTER)
tick(NEXT)
tick(ENTER)
settle()
assert(#writes == 3 and power == 2 and screen["50mW"])
tick(EXIT)
tick(NEXT)
tick(ENTER)
assert(#writes == 3 and screen.Hybrid) -- one non-empty option: read-only
tick(NEXT)
tick(ENTER)
tick()
assert(popup == "Enter WiFi Update?")
tick(EXIT)
settle()
assert(#writes == 5 and writes[5][4] == 5)
tick(ENTER)
tick()
tick(ENTER)
tick()
assert(popup:match("WiFi Running") and writes[7][4] == 4)
tick(nil, 201)
settle()
assert(#writes == 8 and writes[8][4] == 6)
tick(NEXT)
tick(NEXT)
assert(screen["-2"])
tick(ENTER)
tick(PREV)
tick(ENTER)
assert(#writes == 9 and writes[9][4] == 255 and writes[9][5] == 253)
settle()
assert(screen["-2"]) -- module kept its old value
tick(NEXT)
tick(ENTER)
local function readAges()
  assert(screen["[ZN RX]"])
  tick(ENTER)
  settle()
  assert(screen.Receiver and screen.OK)
  tick(NEXT)
  tick(ENTER)
  assert(screen["- / 42"] and screen["2000/10000"] and screen["12345/67890"])
  assert(screen[">99999/>99999"] and (screen["CH11 / 12"] or screen["CH11/12"]))
  tick(EXIT)
  tick(EXIT)
  settle()
  assert(screen["Zarnitsa 1"] and screen["44Hz"])
end
readAges()
api.SMLSIZE = nil -- older monochrome API, six pixels per character
tick(PREV)
tick(PREV)
tick(ENTER)
readAges()
api.SMLSIZE = 16
tick(ENTER)
tick(PREV)
queue = {}
tick(ENTER, 301) -- expired local TX: discard the edit even on a save event
assert(screen["Waiting for TX..."] and #writes == 9)
settle()
assert(screen["Zarnitsa 1"] and screen["44Hz"])
tick(PREV)
assert(screen["[EXIT]"] and tick(ENTER) ~= 0 and #writes == 9)

-- The first field reload finishes before the paired RX replies. The
-- subsequent status must refresh the rate AND its dependent Std suffix.
showStd = true
rate, ratio, writes, queue = 4, 0, {}, {}
tick = start()
settle()
assert(screen["3Hz"] and screen["Std (1:8)"])
for _, change in ipairs({{PREV, 3, "44Hz", "Std (1:4)"}, {NEXT, 4, "3Hz", "Std (1:8)"}}) do
  local count = #writes
  tick(ENTER)
  tick(change[1])
  tick(ENTER)
  settle()
  assert(pending == change[2] and not screen[change[3]])
  txReads = {}
  settle()
  assert(#txReads == 0) -- still waiting; don't poll fields or resend
  rate, pending = pending, nil
  settle()
  assert(screen[change[3]] and screen[change[4]] and #writes == count + 1)
  assert(#txReads == 2 and txReads[1] == 1 and txReads[2] == 2)
end

-- At 3 Hz the first status can precede the first SYNC announcing a ratio.
deferRatio = true
tick(NEXT)
tick(ENTER)
tick(NEXT)
tick(ENTER)
settle()
assert(screen["Std (1:8)"] and writes[3][4] == 5)
waitingRatio = true
settle()
txReads = {}
ratio, waitingRatio = writes[3][4], false
settle()
assert(screen["1:16"] and #writes == 3 and #txReads == 2)
settle()
assert(#txReads == 2) -- committed, no further reads

-- An ignored ratio edit with no warning cannot poll forever.
tick(ENTER)
tick(NEXT)
tick(ENTER)
for i=1,8 do settle() end
txReads = {}
settle()
assert(screen["1:16"] and #writes == 4 and #txReads == 0)

-- Older TX menus may have no Telem Ratio at all; never assume its ID.
ratio, queue = nil, {}
tick = start()
settle()
tick(ENTER)
tick(PREV)
tick(ENTER)
settle()
rate, pending, txReads = pending, nil, {}
settle()
assert(screen["44Hz"] and screen.Legacy and #txReads == 1 and txReads[1] == 1)
print("elrs: TX12 discovery, chunks, status, settings, readback, folders, commands, RX and exit OK")
