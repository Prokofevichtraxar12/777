-- TNS|Zarnitsa 1 Stats|TNE
-- EdgeTX /SCRIPTS/TOOLS/znstat.lua. Run alone: Pop consumes the Lua CRSF
-- queue on some radios. No telemetry writes, sensor setup or background task.
local rates = {[40]="24Hz SF10", [41]="14Hz SF11", [42]="7Hz SF12", [43]="44Hz SF9", [44]="3Hz SF12"}
local links = {[0]="DOWN", "NO MATCH", "UP"}
local ratios = {[0]="---", [1]="OFF", [2]="1:2", [4]="1:4", [8]="1:8",
                [16]="1:16", [32]="1:32", [64]="1:64", [128]="1:128"}
-- These are reported map shapes, not the position of the mode switch.
local maps = {[3]="BASE", [4]="BASE+POOL", [5]="POOL",
              [6]="FIRST", [7]="SECOND", [8]="ALTERNATE"}
local frame, received, lastRun, flushing
local spacing = math.floor((LCD_H or 64) / 6)

local function valid(d)
  -- Extended dest, origin, ZN, format, link, RFMD, ratio, mode, version,
  -- blocked bins, 24-bit mask (little endian), age seconds (big endian).
  if type(d) ~= "table" or #d ~= 16 or d[1] ~= 0xEA or d[2] ~= 0xEE
      or d[3] ~= 0x5A or d[4] ~= 0x4E or d[5] ~= 1 then return false end
  for i = 6, 16 do
    local b = d[i]
    if type(b) ~= "number" or b < 0 or b > 255 or b % 1 ~= 0 then return false end
  end
  return links[d[6]] and ratios[d[8]] and d[9] <= 8 and d[10] <= 15 and d[11] <= 24
      and (d[6] == 0 or d[8] > 1) and (d[9] == 0 or d[6] == 2)
end

local function poll(now)
  -- Bound work per invocation. Discard any backlog on entry or after a pause:
  -- Pop has no receipt timestamp, so buffered data cannot establish freshness.
  for i = 1, 8 do
    local command, data = crossfireTelemetryPop()
    if not command then
      flushing = false
      return
    end
    if not flushing and command == 0x76 and valid(data) then
      frame, received = data, now
    end
  end
  flushing, frame = true, nil
end

local function init()
  frame, received, lastRun, flushing = nil, nil, getTime(), true
  if crossfireTelemetryPop then poll(lastRun) end
end

local function line(row, text)
  lcd.drawText(1, row * spacing, text, 0)
end

local function run(event)
  if event == nil or event == EVT_VIRTUAL_EXIT or event == EVT_EXIT_BREAK then return 2 end
  lcd.clear()
  if not crossfireTelemetryPop then
    frame, flushing = nil, true
    line(0, "ZN / NO CRSF API")
    return 0
  end
  local now = getTime()
  if now < lastRun or now - lastRun >= 300 then flushing, frame = true, nil end
  lastRun = now
  poll(now)
  if not frame or now - received >= 300 then
    line(0, "ZN / NO TX DATA")
    return 0
  end

  local d = frame
  line(0, "ZN / TLM " .. links[d[6]])
  line(1, "TX " .. (rates[d[7]] or "---") .. "  " .. ratios[d[8]])
  local mode = d[9]
  if mode < 2 then
    line(2, mode == 1 and "RX report waiting" or "RX map unavailable")
  else
    local age = d[15] * 256 + d[16] + math.floor((now - received) / 100)
    line(2, "RX report " .. (age >= 65535 and "65535+" or age) .. "s")
    if mode == 2 then
      line(3, "Map stale")
    else
      line(3, "Map " .. maps[mode])
      -- Base-only and static plans use sentinel values, not per-bin masks.
      local label = (mode == 4 or mode == 5) and "Mask" or "Raw"
      line(4, string.format("%s %02X%02X%02X v%d", label, d[14], d[13], d[12], d[10]))
      line(5, "Blocked " .. d[11])
    end
  end
  return 0
end

return {init=init, run=run}
