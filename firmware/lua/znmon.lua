-- EdgeTX monochrome telemetry screen (128x64). Read-only, no CRSF writes.
-- Optional: explicitly list the names of compatible packed Temp sensors in
-- wire order. Four names per row, up to five rows. Use false for a gap.
-- Do NOT enable this for real temperature sensors.
local packed = {} -- example: {"T01", "T02", false, "T04"}

local sensors = {"RQly", "TQly", "1RSS", "TRSS", "RSNR", "TSNR"}
-- Private Zarnitsa CRSF rf_Mode IDs, not menu positions or measured throughput.
local rates = {[40]="24Hz SF10", [41]="14Hz SF11", [42]="7Hz SF12", [43]="44Hz SF9", [44]="3Hz SF12 BW406"}
local values, averages, samples = {}, {}, {}
local page, lastRead, lastAlarm, online, rate
local rows = math.min(5, math.ceil(#packed / 4))
local pages = 1 + rows

local function read(name)
  if not name then return nil end
  local ok, info = pcall(getFieldInfo, name)
  if not ok or type(info) ~= "table" or not info.id then return nil end
  -- A live link does not make a cached sensor value current. Never retry
  -- a failed/expired source through getValue, which loses both flags.
  local success, value, current, fresh = pcall(getSourceValue or getValue, info.id)
  if not success or type(value) ~= "number" or value ~= value then return nil end
  if getSourceValue then
    if current == true and fresh == true then return value end
  elseif value ~= 0 then
    -- Legacy getValue uses zero for missing/forbidden data as well.
    return value
  end
end

local function signed(byte)
  if byte >= 128 then return byte - 256 end
  return byte
end

local function unpackTemp(value)
  -- EdgeTX exposes tenths as a decimal. Zero can mean missing telemetry.
  if not value or value == 0 then return nil, nil end
  local word = math.floor(value * 10 + 0.5)
  if word < -32768 or word > 32767 then return nil, nil end
  return signed(word % 256), signed(math.floor(word / 256) % 256)
end

local function update(now)
  if lastRead and now >= lastRead and now - lastRead < 100 then return end
  if lastRead and (now < lastRead or now - lastRead >= 300) then
    averages, samples, lastAlarm = {}, {}, nil
  end
  lastRead = now
  local ok, rssi = pcall(getRSSI)
  online = ok and type(rssi) == "number" and rssi > 0
  if not online then
    values, averages, samples = {}, {}, {}
    return
  end
  rate = rates[read("RFMD")]
  for i, name in ipairs(sensors) do
    local v = read(name)
    if v and ((i <= 2 and v >= 0 and v <= 100)
        or (i >= 3 and i <= 4 and v < 0 and v > -128)
        or (i >= 5 and v > -128 and v <= 127)) then
      values[i] = math.floor(v + 0.5)
    else
      values[i] = nil
    end
  end
  -- Alarm only for a sustained baseline followed by a drop in the local
  -- pair's link quality. Missing sensors and packed bytes never trigger it.
  local weakest
  for i = 1, 2 do
    local v = values[i]
    if v then
      local avg = averages[i] or v
      if (samples[i] or 0) >= 10 and avg - v > 10 then
        weakest = math.min(weakest or v, v)
      end
      averages[i] = avg * 0.9 + v * 0.1
      samples[i] = math.min(10, (samples[i] or 0) + 1)
    else
      averages[i], samples[i] = nil, nil
    end
  end
  if weakest and playNumber and (not lastAlarm or now - lastAlarm >= 500) then
    playNumber(math.floor(weakest + 0.5), UNIT_PERCENT or 0)
    lastAlarm = now
  end
  for i = 1, rows * 4 do
    local pos = #sensors + i * 2
    values[pos-1], values[pos] = unpackTemp(read(packed[i]))
  end
end

local function text(x, y, value)
  lcd.drawText(x, y, value and tostring(value) or "---", 0)
end

local function drawLink()
  text(1, 0, "ZN    RX       TX")
  for i, label in ipairs({"LQ %", "dBm", "SNR"}) do
    text(1, i * 13, label)
    for side = 1, 2 do
      local x = 36 + (side - 1) * 51
      local v = values[2 * (i - 1) + side]
      text(x, i * 13, v)
      if v and i == 1 and v > 0 then
        lcd.drawFilledRectangle(x, 22, math.max(1, math.floor(v * 0.39)), 2)
      end
    end
  end
  text(1, 55, rate or "RFMD ---")
  if rows > 0 then
    -- Leave a pixel after the 14-character BW406 label on a 128px LCD.
    local compact = rate == rates[44]
    text(compact and 86 or 72, 55, compact and "+/-Temp" or "+/- Temp")
  end
end

local function drawPacked()
  text(1, 0, "Temp " .. page .. "/" .. rows .. "  raw")
  for i = 1, 8 do
    local x = ((i - 1) % 4) * 32
    local y = i <= 4 and 14 or 39
    text(x, y, "#" .. i)
    local v = values[#sensors + (page - 1) * 8 + i]
    if v == -128 then v = nil end
    text(x, y + 10, v)
  end
end

local function init()
  values, averages, samples = {}, {}, {}
  page, lastRead, lastAlarm, online = 0, nil, nil, false
end

local function run(event)
  if event and event ~= 0 then
    if event == EVT_VIRTUAL_NEXT or event == EVT_PLUS_BREAK or event == EVT_ROT_RIGHT or event == EVT_DOWN_BREAK then
      page = (page + 1) % pages
    elseif event == EVT_VIRTUAL_PREV or event == EVT_MINUS_BREAK or event == EVT_ROT_LEFT or event == EVT_UP_BREAK then
      page = (page - 1) % pages
    end
  end
  update(getTime())
  lcd.clear()
  if not online then
    text(1, 0, "ZN / NO TELEMETRY")
  elseif page == 0 then
    drawLink()
  else
    drawPacked()
  end
  return 0
end

return {init=init, run=run}
