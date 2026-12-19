-- TNS|Zarnitsa 1|TNE
---- #########################################################################
---- #                                                                       #
---- # Copyright (C) OpenTX, adapted for ExpressLRS                          #
-----#                                                                       #
---- # License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html               #
---- #                                                                       #
---- #########################################################################
local TITLE = "Zarnitsa 1"
local EXITVER = "EXIT"
local deviceId = 0xEE
local handsetId = 0xEA
local deviceName = nil
local lineIndex = 1
local pageOffset = 0
local edit = nil
local fieldPopup
local fieldTimeout = 0
local loadQ = {}
local fieldChunk = 0
local fieldData = nil
local fields = {}
local devices = {}
local goodBadPkt = ""
local elrsFlags = 0
local elrsFlagsInfo = ""
local fields_count = 0
local devicesRefreshTimeout = 0
local currentFolderId = nil
local currentFolderName = nil
local commandRunningIndicator = 1
local expectChunksRemain = -1
local deviceIsELRS_TX = nil
local linkstatTimeout = 100
local titleShowWarn = nil
local titleShowWarnTimeout = 100
local exitscript = 0
local writeFailed, noProtocol
local rateReadback
local lastTxReply

local COL1
local COL2
local maxLineIndex
local textYoffset
local textSize
local barTextSpacing

local function allocateFields()
  -- fields table is real fields, then the Other Devices item, then devices, then Exit/Back
  fields = {}
  for i=1, fields_count do
    fields[i] = { }
  end
  fields[#fields+1] = {id=fields_count+1, name="Other Devices", parent=255, type=16}
  fields[#fields+1] = {name=EXITVER, type=14}
end

local function createDeviceFields() -- put other devices in the field list
  -- move back button to the end of the list, so it will always show up at the bottom.
  fields[fields_count + #devices + 2] = fields[#fields]
  for i=1, #devices do
    local parent = (devices[i].id == deviceId) and 255 or (fields_count+1)
    fields[fields_count + 1 + i] = {id=devices[i].id, name=devices[i].name, parent=parent, type=15}
  end
end

local function reloadAllField()
  fieldTimeout = 0
  fieldChunk = 0
  fieldData = nil
  -- loadQ is actually a stack
  loadQ = {}
  for fieldId = fields_count, 1, -1 do
    loadQ[#loadQ+1] = fieldId
  end
end

local function getField(line)
  local counter = 1
  for i = 1, #fields do
    local field = fields[i]
    if field.name and currentFolderId == field.parent and not field.hidden then
      if counter < line then
        counter = counter + 1
      else
        return field
      end
    end
  end
end

local function incrField(step)
  local field = getField(lineIndex)
  local min, max = 0, 0
  if field.type <= 8 then
    min = field.min or 0
    max = field.max or 0
    step = (field.step or 1) * step
  elseif field.type == 9 then
    min = 0
    max = #field.values - 1
  end

  local newval = field.value
  repeat
    newval = newval + step
    if newval < min then
      newval = min
    elseif newval > max then
      newval = max
    end

    -- keep looping until a non-blank selection value is found
    if field.values == nil or #field.values[newval+1] ~= 0 then
      field.value = newval
      return
    end
  until (newval == min or newval == max)
end

-- Select the next or previous editable field
local function selectField(step)
  local newLineIndex = lineIndex
  local field
  repeat
    newLineIndex = newLineIndex + step
    if newLineIndex <= 0 then
      newLineIndex = #fields
    elseif newLineIndex == 1 + #fields then
      newLineIndex = 1
      pageOffset = 0
    end
    field = getField(newLineIndex)
  until newLineIndex == lineIndex or (field and field.name)
  lineIndex = newLineIndex
  if lineIndex > maxLineIndex + pageOffset then
    pageOffset = lineIndex - maxLineIndex
  elseif lineIndex <= pageOffset then
    pageOffset = lineIndex - 1
  end
end

local function fieldGetStrOrOpts(data, offset, isOpts)
  -- For isOpts: Split a table of byte values (string) with ; separator into a table
  -- Else just read a string until the first null byte
  local r = isOpts and {}
  local opt = ''
  local vcnt = 0
  repeat
    local b = data[offset]
    offset = offset + 1

    if r and (b == 59 or b == 0) then -- ';'
      r[#r+1] = opt
      if opt ~= '' then
        vcnt = vcnt + 1
        opt = ''
      end
    elseif b ~= 0 then
      local arrow = b == 192 and (CHAR_UP or (__opentx and __opentx.CHAR_UP))
          or b == 193 and (CHAR_DOWN or (__opentx and __opentx.CHAR_DOWN))
      opt = opt .. (arrow or string.char(b))
    end
  until b == 0

  return (r or opt), offset, vcnt
end

local function getDevice(id)
  for _, device in ipairs(devices) do
    if device.id == id then
      return device
    end
  end
end

local function fieldGetValue(data, offset, size)
  local result = 0
  for i=0, size-1 do
    result = result * 256 + data[offset + i]
  end
  return result
end

local function reloadCurField()
  local field = getField(lineIndex)
  fieldTimeout = 0
  fieldChunk = 0
  fieldData = nil
  loadQ[#loadQ+1] = field.id
end

-- UINT8/INT8/UINT16/INT16 + FLOAT + TEXTSELECT
local function fieldUnsignedLoad(field, data, offset, size, unitoffset)
  field.value = fieldGetValue(data, offset, size)
  field.min = fieldGetValue(data, offset+size, size)
  field.max = fieldGetValue(data, offset+2*size, size)
  --field.default = fieldGetValue(data, offset+3*size, size)
  field.unit = fieldGetStrOrOpts(data, offset+(unitoffset or (4*size)))
  -- Only store the size if it isn't 1 (covers most fields / selection)
  if size ~= 1 then
    field.size = size
  end
end

local function fieldUnsignedToSigned(field, size)
  local range = 256 ^ size
  if field.value >= range/2 then field.value = math.floor(field.value - range) end
  if field.min >= range/2 then field.min = math.floor(field.min - range) end
  if field.max >= range/2 then field.max = math.floor(field.max - range) end
end

local function fieldSignedLoad(field, data, offset, size, unitoffset)
  fieldUnsignedLoad(field, data, offset, size, unitoffset)
  fieldUnsignedToSigned(field, size)
end

local function fieldIntLoad(field, data, offset)
  -- Type is U8/I8/U16/I16, use that to determine the size and signedness
  local loadFn = (field.type % 2 == 0) and fieldUnsignedLoad or fieldSignedLoad
  loadFn(field, data, offset, math.floor(field.type / 2) + 1)
end

local function fieldIntSave(field)
  local value = field.value
  local size = field.size or 1
  -- Big-endian two's complement, including on Lua builds without bit32.
  local frame = { deviceId, handsetId, field.id }
  for i = size, 1, -1 do
    frame[3+i] = value % 256
    value = math.floor(value / 256)
  end
  return crossfireTelemetryPush(0x2D, frame)
end

local function drawRow(x, y, text, attr, limit)
  if not lcd.RGB then
    local width = (limit or LCD_W) - x
    if #text * 6 > width then
      attr = attr + (SMLSIZE or 0)
      text = string.sub(text, 1, math.floor(width / (SMLSIZE and 5 or 6)))
    end
  end
  lcd.drawText(x, y, text, attr)
end

local function fieldIntDisplay(field, y, attr)
  drawRow(COL2, y, field.value .. field.unit, attr)
end

-- -- FLOAT
local function fieldFloatLoad(field, data, offset)
  fieldSignedLoad(field, data, offset, 4, 21)
  field.prec = data[offset+16]
  if field.prec > 3 then
    field.prec = 3
  end
  field.step = fieldGetValue(data, offset+17, 4)

  -- precompute the format string to preserve the precision
  field.fmt = "%." .. tostring(field.prec) .. "f"
  -- Convert precision to a divider
  field.prec = 10 ^ field.prec
end

local function fieldFloatDisplay(field, y, attr)
  drawRow(COL2, y, string.format(field.fmt, field.value / field.prec) .. field.unit, attr)
end

-- TEXT SELECTION
local function fieldTextSelLoad(field, data, offset)
  local vcnt
  field.values, offset, vcnt = fieldGetStrOrOpts(data, offset, true)
  -- 'Disable' the line if values only has one option in the list
  field.value = data[offset]
  field.grey = vcnt <= 1 or not field.values[field.value+1]
  -- min max and default (offset+1 to 3) are not used on selections
  field.unit = fieldGetStrOrOpts(data, offset+4)
end

local function fieldTextSelDisplay_color(field, y, attr, color)
  local val = field.values[field.value+1] or "ERR"
  lcd.drawText(COL2, y, val, attr + color)
  local strPix = lcd.sizeText and lcd.sizeText(val) or (10 * #val)
  lcd.drawText(COL2 + strPix, y, field.unit, color)
end

local function fieldTextSelDisplay_bw(field, y, attr)
  local value = field.values[field.value+1]
  drawRow(COL2, y, value and value ~= "" and value .. field.unit or "---", attr)
end

-- STRING
local function fieldStringLoad(field, data, offset)
  field.value, offset = fieldGetStrOrOpts(data, offset)
  if #data >= offset then
    field.maxlen = data[offset]
  end
  -- Never clip a digit off an RC age. Compact only pairs that wouldn't
  -- fit, borrowing label space for the longest ">99999/>99999" reading.
  local cell = SMLSIZE and 5 or 6
  if not lcd.RGB and field.type == 12 and #field.value * cell > LCD_W - COL2
      and field.parent and fields[field.parent].name == "RC age (ms)" then
    field.value = string.gsub(field.value, " / ", "/")
    local x = LCD_W - #field.value * cell
    if x <= #field.name * 6 then
      field.name = string.gsub(field.name, " / ", "/")
    end
    field.valueX = math.min(COL2, math.max(#field.name * 6 + 1, x))
  end
end

local function fieldStringDisplay(field, y, attr)
  drawRow(field.valueX or COL2, y, field.value, attr)
end

local function fieldFolderOpen(field)
  currentFolderId = field.id
  currentFolderName = string.match(field.name, "^(.-)%s*%(.*%)$") or field.name

  local backFld = fields[#fields]
  backFld.name = "----BACK----"
  -- Store the lineIndex and pageOffset to return to in the backFld
  backFld.li = lineIndex
  backFld.po = pageOffset
  backFld.parent = currentFolderId
  backFld.grandParent = fields[currentFolderId].parent

  lineIndex = 1
  pageOffset = 0
end

local function fieldFolderDeviceOpen(field)
  -- Make sure device fields are in the folder when it opens
  createDeviceFields()
  return fieldFolderOpen(field)
end

local function fieldFolderDisplay(field,y ,attr)
  drawRow(COL1, y, "> " .. field.name, attr + BOLD)
end

local function fieldCommandLoad(field, data, offset)
  field.status = data[offset]
  field.timeout = data[offset+1]
  field.info = fieldGetStrOrOpts(data, offset+2)
end

local function fieldCommandSave(field)
  if field.status ~= 0 then return end
  if crossfireTelemetryPush(0x2D, { deviceId, handsetId, field.id, 1 }) then
    field.status = 1
    fieldPopup = field
    fieldTimeout = getTime() + field.timeout
  else
    writeFailed = true
  end
end

local function fieldCommandDisplay(field, y, attr)
    drawRow(10, y, "[" .. field.name .. "]", attr + BOLD)
end

local function fieldBackExec(field)
  if field.grandParent then -- Back from Sub-menu
    fieldFolderOpen(fields[field.grandParent])
  elseif field.parent then
    lineIndex = field.li or 1
    pageOffset = field.po or 0

    field.name = EXITVER
    field.parent = nil
    field.li = nil
    field.po = nil
    currentFolderId = nil
    currentFolderName = nil
  else -- Executing EXIT
    exitscript = 1
  end
end

local function changeDeviceId(devId) --change to selected device ID
  local device = getDevice(devId)
  if not device then return end
  if deviceId == devId and fields_count == device.fldcnt and #fields > 0 then return end

  deviceId = devId
  elrsFlags, titleShowWarn, goodBadPkt = 0, nil, ""
  lineIndex, pageOffset, edit, fieldPopup, rateReadback = 1, 0, nil, nil, nil
  currentFolderId = nil
  currentFolderName = nil
  fields_count = device.fldcnt
  deviceIsELRS_TX = device.isElrs and devId == 0xEE or nil -- ELRS and ID is TX module
  deviceName = deviceIsELRS_TX and TITLE or device.name
  lastTxReply = nil

  allocateFields()
  reloadAllField()
end

local function fieldDeviceIdSelect(field)
  return changeDeviceId(field.id)
end

local function parseDeviceInfoMessage(data)
  local id = data[2]
  local newName, offset = fieldGetStrOrOpts(data, 3)
  -- NUL-terminated name, serial, hardware, software, count and version.
  if #data < offset + 13 or newName == "" then return end
  local device = getDevice(id)
  if device == nil then
    device = { id = id }
    devices[#devices + 1] = device
  end
  device.name = newName
  device.fldcnt = data[offset + 12]
  device.isElrs = fieldGetValue(data, offset, 4) == 0x454C5253 -- SerialNumber = 'E L R S'

  if deviceId == id then
    changeDeviceId(id)
  end
  -- DeviceList change while in Other Devices, refresh list
  if currentFolderId == fields_count + 1 then
    createDeviceFields()
  end
end

local functions = {
  { load=fieldIntLoad, save=fieldIntSave, display=fieldIntDisplay }, --1 UINT8(0)
  { load=fieldIntLoad, save=fieldIntSave, display=fieldIntDisplay }, --2 INT8(1)
  { load=fieldIntLoad, save=fieldIntSave, display=fieldIntDisplay }, --3 UINT16(2)
  { load=fieldIntLoad, save=fieldIntSave, display=fieldIntDisplay }, --4 INT16(3)
  nil,
  nil,
  nil,
  nil,
  { load=fieldFloatLoad, save=fieldIntSave, display=fieldFloatDisplay },  --9 FLOAT(8)
  { load=fieldTextSelLoad, save=fieldIntSave, display=nil }, --10 SELECT(9)
  { load=fieldStringLoad, save=nil, display=fieldStringDisplay }, --11 STRING(10) editing NOTIMPL
  { load=nil, save=fieldFolderOpen, display=fieldFolderDisplay }, --12 FOLDER(11)
  { load=fieldStringLoad, save=nil, display=fieldStringDisplay }, --13 INFO(12)
  { load=fieldCommandLoad, save=fieldCommandSave, display=fieldCommandDisplay }, --14 COMMAND(13)
  { load=nil, save=fieldBackExec, display=fieldCommandDisplay }, --15 back/exit(14)
  { load=nil, save=fieldDeviceIdSelect, display=fieldCommandDisplay }, --16 device(15)
  { load=nil, save=fieldFolderDeviceOpen, display=fieldFolderDisplay }, --17 deviceFOLDER(16)
}

local function decodeField(id, data, offset)
  local field = {id=id, type=data[offset+1] % 128}
  field.parent = data[offset] ~= 0 and data[offset] or nil
  field.hidden = data[offset+1] >= 128
  local handler = functions[field.type+1]
  -- Types 14+ are local navigation actions, never wire commands.
  if field.type > 13 or not handler or (field.parent and field.parent > fields_count) then
    return {hidden=true}
  end
  field.name, offset = fieldGetStrOrOpts(data, offset+2)
  if handler.load then handler.load(field, data, offset) end
  if field.type < 9 and (field.min >= field.max or field.value < field.min or field.value > field.max) then
    field.grey = true
  end
  return field
end

local function isRateSelection(field)
  return field.type == 9 and (field.name == "Packet Rate" or field.name == "Telem Ratio")
end

local function parseParameterInfoMessage(data)
  local fieldId = (fieldPopup and fieldPopup.id) or loadQ[#loadQ]
  if not fieldId or data[2] ~= deviceId or data[3] ~= fieldId or #data < 5 then return end
  local chunksRemain = data[4]
  if fieldData and chunksRemain ~= expectChunksRemain then
    -- A setting may change lengths during a refresh. Start over rather
    -- than joining chunks from two different versions.
    fieldChunk, fieldData = 0, nil
    return
  end
  local offset
  -- If data is chunked, copy it to persistent buffer
  if chunksRemain > 0 or fieldChunk > 0 then
    fieldData = fieldData or {}
    if #fieldData + #data - 4 > 256 then
      fieldChunk, fieldData = 0, nil
      return
    end
    for i=5, #data do
      fieldData[#fieldData + 1] = data[i]
      data[i] = nil
    end
    offset = 1
  else
    -- All data arrived in one chunk, operate directly on data
    fieldData = data
    offset = 5
  end

  if chunksRemain > 0 then
    fieldChunk = fieldChunk + 1
    expectChunksRemain = chunksRemain - 1
  else
    -- Commit only complete fields. A truncated string or missing number
    -- leaves the request on the stack for retry, not a half-editable row.
    local ok, field = pcall(decodeField, fieldId, fieldData, offset)
    fieldChunk, fieldData = 0, nil
    if not ok then return end
    if fieldPopup then
      if field.type ~= 13 then return end
      if field.status == 0 then
        fieldPopup = nil
        reloadAllField()
      else
        fieldPopup = field
      end
    else
      loadQ[#loadQ] = nil
      if rateReadback and fieldId == rateReadback.id and field.value == rateReadback.value
          and elrsFlags % 32 < 16 then
        rateReadback = nil
      end
    end
    fields[fieldId] = field
    if deviceIsELRS_TX then lastTxReply = getTime() end

    -- Return value is if the screen should be updated
    -- If deviceId is TX module, then the Bad/Good drives the update; for other
    -- devices update each new item. and always update when the queue empties
    return deviceId ~= 0xEE or #loadQ == 0
  end
end

local function parseElrsInfoMessage(data)
  if data[2] ~= deviceId or #data < 7 then return end

  local badPkt = data[3]
  local goodPkt = (data[4]*256) + data[5]
  local newFlags = data[6]
  elrsFlagsInfo = fieldGetStrOrOpts(data, 7)
  if deviceIsELRS_TX then lastTxReply = getTime() end
  -- If flags are changing, reset the warning timeout to display/hide message immediately
  if newFlags ~= elrsFlags then
    elrsFlags = newFlags
    titleShowWarnTimeout = 0
  end
  local state = (elrsFlags % 2 == 1 and "C") or "-"
  goodBadPkt = string.format("%u/%u %s", badPkt, goodPkt, state)
  -- The TX may still be waiting for its paired RX on the first readback.
  -- Once warning bit 4 clears, refresh both selections: the Std suffix
  -- depends on the live rate. Discover IDs from this TX, never resend a write.
  if rateReadback and not edit and not fieldPopup and #loadQ == 0 and newFlags % 32 < 16 then
    for id = fields_count, 1, -1 do
      local field = fields[id]
      if field.parent == rateReadback.parent and isRateSelection(field) then
        loadQ[#loadQ+1] = id
      end
    end
    fieldTimeout = 0
    rateReadback.polls = rateReadback.polls - 1
    if rateReadback.polls == 0 then rateReadback = nil end
  end
end

local function parseElrsV1Message(data)
  if (data[1] ~= 0xEA) or (data[2] ~= 0xEE) then
    return
  end

  fieldPopup = {id = 0, status = 2, timeout = 0xFF, info = "Unsupported firmware"}
  fieldTimeout = getTime() + 0xFFFF
end

local function validFrame(data)
  if type(data) ~= "table" or #data < 2 or #data > 60 or
      (data[1] ~= handsetId and data[1] ~= 0) then return false end
  for i=2, #data do
    local b = data[i]
    if type(b) ~= "number" or b < 0 or b > 255 or b % 1 ~= 0 then return false end
  end
  return true
end

local function refreshNext(skipPush)
  local forceRedraw
  for i=1,8 do
    local command, data = crossfireTelemetryPop()
    if not command then break end
    if validFrame(data) then
      if command == 0x29 then
        pcall(parseDeviceInfoMessage, data)
        forceRedraw = true
      elseif command == 0x2B then
        if parseParameterInfoMessage(data) then forceRedraw = true end
        if #loadQ > 0 or fieldChunk > 0 then
          fieldTimeout = 0 -- request next chunk immediately
        elseif fieldPopup then
          fieldTimeout = getTime() + fieldPopup.timeout
        end
      elseif command == 0x2D then
        parseElrsV1Message(data)
      elseif command == 0x2E then
        pcall(parseElrsInfoMessage, data)
        forceRedraw = true
      end
    end
  end

  local time = getTime()
  -- With local status polling active, drop a disconnected TX's menu and
  -- any uncommitted edit. Never issue a deferred write on reconnection.
  if lastTxReply and not fieldPopup and (time < lastTxReply or time - lastTxReply >= 300) then
    fields, devices, loadQ = {}, {}, {}
    fields_count, currentFolderId, currentFolderName = 0, nil, nil
    fieldChunk, fieldData = 0, nil
    edit, lastTxReply, deviceIsELRS_TX, rateReadback = nil, nil, nil, nil
    devicesRefreshTimeout = 0
  end
  if skipPush then return end

  if fieldPopup then
    if time > fieldTimeout and fieldPopup.status ~= 3 and fieldPopup.id ~= 0 then
      crossfireTelemetryPush(0x2D, { deviceId, handsetId, fieldPopup.id, 6 }) -- lcsQuery
      fieldTimeout = time + fieldPopup.timeout
    end
  elseif time >= devicesRefreshTimeout and #fields == 0 then
    forceRedraw = true -- handles initial screen draw
    devicesRefreshTimeout = time + 100 -- 1s
    noProtocol = crossfireTelemetryPush(0x28, { 0x00, handsetId }) == nil
  elseif time > linkstatTimeout then
    if deviceIsELRS_TX then
      crossfireTelemetryPush(0x2D, { deviceId, handsetId, 0x0, 0x0 }) --request linkstat
    else
      goodBadPkt = ""
    end
    linkstatTimeout = time + 100
  elseif time > fieldTimeout and fields_count ~= 0 then
    if #loadQ > 0 then
      crossfireTelemetryPush(0x2C, { deviceId, handsetId, loadQ[#loadQ], fieldChunk })
      fieldTimeout = time + (deviceIsELRS_TX and 50 or 500) -- 0.5s for local / 5s for remote devices
    end
  end

  if time > titleShowWarnTimeout then
    -- if elrsFlags bit set is bit higher than bit 0 and bit 1, it is warning flags
    titleShowWarn = (elrsFlags > 3 and elrsFlagsInfo ~= "" and not titleShowWarn) or nil
    titleShowWarnTimeout = time + 100
    forceRedraw = true
  end

  return forceRedraw
end

local lcd_title -- holds function that is color/bw version
local function lcd_title_color()
  lcd.clear()

  local EBLUE = lcd.RGB(0x43, 0x61, 0xAA)
  local EGREEN = lcd.RGB(0x9f, 0xc7, 0x6f)
  local EGREY1 = lcd.RGB(0x91, 0xb2, 0xc9)
  local EGREY2 = lcd.RGB(0x6f, 0x62, 0x7f)

  -- Field display area (white w/ 2px green border)
  lcd.setColor(CUSTOM_COLOR, EGREEN)
  lcd.drawRectangle(0, 0, LCD_W, LCD_H, CUSTOM_COLOR)
  lcd.drawRectangle(1, 0, LCD_W - 2, LCD_H - 1, CUSTOM_COLOR)
  -- title bar
  lcd.drawFilledRectangle(0, 0, LCD_W, barHeight, CUSTOM_COLOR)
  lcd.setColor(CUSTOM_COLOR, EGREY1)
  lcd.drawFilledRectangle(LCD_W - textSize, 0, textSize, barHeight, CUSTOM_COLOR)
  lcd.setColor(CUSTOM_COLOR, EGREY2)
  lcd.drawRectangle(LCD_W - textSize, 0, textSize, barHeight - 1, CUSTOM_COLOR)
  lcd.drawRectangle(LCD_W - textSize, 1 , textSize - 1, barHeight - 2, CUSTOM_COLOR) -- left and bottom line only 1px, make it look bevelled
  lcd.setColor(CUSTOM_COLOR, BLACK)
  if titleShowWarn then
    lcd.drawText(COL1 + 1, barTextSpacing, elrsFlagsInfo, CUSTOM_COLOR)
  else
    lcd.drawText(COL1 + 1, barTextSpacing, deviceName, CUSTOM_COLOR)
    lcd.drawText(LCD_W / 2, barTextSpacing, currentFolderName or "", CENTER + BOLD + CUSTOM_COLOR)
    lcd.drawText(LCD_W - 5, barTextSpacing, goodBadPkt, RIGHT + BOLD + CUSTOM_COLOR)
  end
  -- progress bar
  if #loadQ > 0 and fields_count > 0 then
    local barW = (COL2-4) * (fields_count - #loadQ) / fields_count
    lcd.setColor(CUSTOM_COLOR, EBLUE)
    lcd.drawFilledRectangle(2, barTextSpacing/2+textSize, barW, barTextSpacing, CUSTOM_COLOR)
    lcd.setColor(CUSTOM_COLOR, WHITE)
    lcd.drawFilledRectangle(2+barW, barTextSpacing/2+textSize, COL2-2-barW, barTextSpacing, CUSTOM_COLOR)
  end
end

local function lcd_title_bw()
  lcd.clear()
  local barHeight = 9
  lcd.drawFilledRectangle(0, 0, LCD_W, barHeight, GREY_DEFAULT)
  if #loadQ > 0 and fields_count > 0 then
    lcd.drawGauge(0, 0, COL2, barHeight, fields_count - #loadQ, fields_count, INVERS)
  elseif titleShowWarn then
    drawRow(COL1, 1, elrsFlagsInfo, INVERS)
    return
  else
    drawRow(COL1, 1, currentFolderName or deviceName, INVERS, LCD_W - #goodBadPkt * 6 - 1)
  end
  lcd.drawText(LCD_W - 1, 1, goodBadPkt, RIGHT + INVERS)
end

local function lcd_warn()
  lcd.drawText(COL1, textSize*2, "Error:")
  lcd.drawText(COL1, textSize*3, elrsFlagsInfo)
  lcd.drawText(LCD_W/2, textSize*5, "[OK]", BLINK + INVERS + CENTER)
end

local function reloadRelatedFields(field)
  -- Reload the parent folder to update the description
  if field.parent then
    loadQ[#loadQ+1] = field.parent
  end

  -- Reload all editable fields at the same level as well as the parent item
  for fieldId = fields_count, 1, -1 do
    -- Skip this field, will be added to end
    local fldTest = fields[fieldId]
    local fldType = fldTest.type or 99 -- type could be nil if still loading
    if fieldId ~= field.id
      and fldTest.parent == field.parent
      and (fldType < 11 or fldType == 12 or fldType == 13) then -- ignores FOLDER/devices/EXIT
      loadQ[#loadQ+1] = fieldId
    end
  end

  -- Reload this field
  loadQ[#loadQ+1] = field.id
  -- with a short delay to allow the module EEPROM to commit
  fieldTimeout = getTime() + 20
  -- Also push the next bad/good update further out
  linkstatTimeout = fieldTimeout + 100
end

local function handleDevicePageEvent(event)
  -- Until all fields arrive, hidden rows can move the cursor to a different
  -- setting. Never allow a write or command on an incomplete menu.
  if #loadQ > 0 or #fields == 0 then
    if event == EVT_VIRTUAL_EXIT then exitscript = 1 end
    return
  end

  if event == EVT_VIRTUAL_EXIT then -- Cancel edit / go up a folder / reload all
    if edit then
      edit = nil
      reloadCurField()
    else
      if currentFolderId == nil then
        if deviceId ~= 0xEE then
          changeDeviceId(0xEE)
        else
          reloadAllField()
        end
        crossfireTelemetryPush(0x28, { 0x00, handsetId })
      else
        fieldBackExec(fields[#fields])
      end
    end
  elseif event == EVT_VIRTUAL_ENTER then -- toggle editing/selecting current field
    if elrsFlags > 0x1F then
      if crossfireTelemetryPush(0x2D, { deviceId, handsetId, 0x2E, 0x00 }) then
        elrsFlags, titleShowWarn = 0, nil
      else
        writeFailed = true
      end
    else
      local field = getField(lineIndex)
      if field and not field.grey then
        -- Editable fields
        if field.type < 10 then
          if not edit then
            edit = true
          elseif functions[field.type+1].save(field) then
            edit = nil
            if deviceIsELRS_TX and isRateSelection(field) then
              -- A ratio edit can take three SYNCs (up to 8 s at 3 Hz)
              -- without a wait flag. Bound retries on the 1 s status poll.
              rateReadback = {id=field.id, parent=field.parent, value=field.value,
                              polls=field.name == "Telem Ratio" and 10 or 1}
            end
            reloadRelatedFields(field)
          else
            writeFailed = true
          end
        elseif functions[field.type+1].save then
          functions[field.type+1].save(field)
        end
      end
    end
  elseif edit then
    if event == EVT_VIRTUAL_NEXT then
      incrField(1)
    elseif event == EVT_VIRTUAL_PREV then
      incrField(-1)
    end
  else
    if event == EVT_VIRTUAL_NEXT then
      selectField(1)
    elseif event == EVT_VIRTUAL_PREV then
      selectField(-1)
    end
  end
end

-- Main
local function runDevicePage(event)
  handleDevicePageEvent(event)

  lcd_title()

  if #devices > 1 then -- show other device folder
    fields[fields_count+1].parent = nil
  end
  if elrsFlags > 0x1F then
    lcd_warn()
  else
    for y = 1, maxLineIndex do
      local field = getField(pageOffset+y)
      if not field then
        break
      elseif field.name ~= nil then
        local attr = lineIndex == (pageOffset+y)
          and ((edit and BLINK or 0) + INVERS)
          or 0
        local color = field.grey and COLOR_THEME_DISABLED or 0
        if field.type < 11 or field.type == 12 then -- if not folder, command, or back
          drawRow(COL1, y*textSize+textYoffset, field.name, color, COL2)
        end
        if functions[field.type+1].display then
          functions[field.type+1].display(field, y*textSize+textYoffset, attr, color)
        end
      end
    end
  end
end

local function popupCompat(t, m, e)
  -- Only use 2 of 3 arguments for older platforms
  return popupConfirmation(t, e)
end

local function runPopupPage(event)
  local result
  if fieldPopup.status == 3 then -- confirmation required
    result = popupCompat(fieldPopup.info, "Press OK to confirm", event)
    if result == "OK" then
      if crossfireTelemetryPush(0x2D, { deviceId, handsetId, fieldPopup.id, 4 }) then
        fieldTimeout = getTime() + fieldPopup.timeout
        fieldPopup.status = 4
      else
        writeFailed = true
      end
    end
  else
    if fieldChunk == 0 then
      commandRunningIndicator = (commandRunningIndicator % 4) + 1
    end
    local info = fieldPopup.info ~= "" and fieldPopup.info or "Waiting..."
    result = popupCompat(info .. " [" .. string.sub("|/-\\", commandRunningIndicator, commandRunningIndicator) .. "]", "Press RTN to exit", event)
  end
  if event == EVT_VIRTUAL_EXIT or result == "CANCEL" then
    if fieldPopup.id == 0 then
      exitscript = 1
    elseif crossfireTelemetryPush(0x2D, { deviceId, handsetId, fieldPopup.id, 5 }) then
      fieldPopup = nil
      reloadAllField()
    else
      writeFailed = true
    end
  end
end

local function touch2evt(event, touchState)
  -- Convert swipe events to normal events Left/Right/Up/Down -> EXIT/ENTER/PREV/NEXT
  -- PREV/NEXT are swapped if editing
  -- TAP is converted to ENTER
  touchState = touchState or {}
  return (touchState.swipeLeft and EVT_VIRTUAL_EXIT)
    or (touchState.swipeRight  and EVT_VIRTUAL_ENTER)
    or (touchState.swipeUp     and (edit and EVT_VIRTUAL_NEXT or EVT_VIRTUAL_PREV))
    or (touchState.swipeDown   and (edit and EVT_VIRTUAL_PREV or EVT_VIRTUAL_NEXT))
    or (event == EVT_TOUCH_TAP and EVT_VIRTUAL_ENTER)
end

local function setLCDvar()
  -- Set the title function depending on if LCD is color, and free the other function and
  -- set textselection unit function
  if (lcd.RGB ~= nil) then
    lcd_title = lcd_title_color
    functions[10].display = fieldTextSelDisplay_color
  else
    lcd_title = lcd_title_bw
    functions[10].display = fieldTextSelDisplay_bw
    touch2evt = nil
  end
  lcd_title_color = nil
  lcd_title_bw = nil
  fieldTextSelDisplay_bw = nil
  fieldTextSelDisplay_color = nil
  -- Determine if popupConfirmation takes 3 arguments or 2
  local _, _, major = getVersion()
  if major ~= 1 then
    popupCompat = popupConfirmation
  end

  if (lcd.RGB ~= nil) then
    local ver, radio, maj, minor, rev, osname = getVersion()

    if osname ~= nil and osname == "EdgeTX" then
      textWidth, textSize = lcd.sizeText("Qg") -- determine standard font height for EdgeTX
    else
      textSize = 21                            -- use this for OpenTX
    end

    COL1 = 3
    COL2 = LCD_W/2
    barTextSpacing = 4
    barHeight = textSize + barTextSpacing + barTextSpacing
    textYoffset = 2 * barTextSpacing + 2
    maxLineIndex = math.floor(((LCD_H - barHeight - textYoffset) / textSize)) - 1
  else
    if LCD_W == 212 then
      COL2 = 110
    else
      COL2 = 70
    end
    if LCD_H == 96 then
      maxLineIndex = 9
    else
      maxLineIndex = 6
    end
    COL1 = 0
    textYoffset = 3
    textSize = 8
  end
end

local function waiting(event, message)
  lcd.clear()
  lcd.drawText(2, 0, TITLE, INVERS)
  lcd.drawText(2, textSize*2, message, 0)
  lcd.drawText(2, textSize*4, "Check model RF: CRSF", 0)
  lcd.drawText(2, textSize*6, "RTN: exit", 0)
  return event == EVT_VIRTUAL_EXIT and 1 or 0
end

-- Init
local function init()
  setLCDvar()
  setLCDvar = nil
end

-- Main
local function run(event, touchState)
  if event == nil then return 2 end
  event = (touch2evt and touch2evt(event, touchState)) or event
  if event ~= 0 then writeFailed = nil end
  if not crossfireTelemetryPush or not crossfireTelemetryPop then
    return waiting(event, "No CRSF API")
  end
  -- Don't carry a key pressed during loading into a newly completed menu.
  if event ~= EVT_VIRTUAL_EXIT and (#loadQ > 0 or #fields == 0) then event = 0 end
  -- Reserve the outgoing slot for an explicit save/confirm/cancel.
  local forceRedraw = refreshNext(event == EVT_VIRTUAL_ENTER or event == EVT_VIRTUAL_EXIT)

  if fieldPopup ~= nil then
    runPopupPage(event)
  elseif #fields == 0 then
    return waiting(event, noProtocol and "CRSF not enabled" or "Waiting for TX...")
  elseif event ~= 0 or forceRedraw or edit then
    runDevicePage(event)
  end
  if writeFailed then
    lcd.drawText(0, 0, "Not sent - retry", INVERS)
  end

  return exitscript
end

return { init=init, run=run }
