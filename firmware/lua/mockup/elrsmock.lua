-- Host tests only. Encode CRSF replies from caller-provided fields, never
-- populate the handset menu or provide built-in device/sensor values.
local function bytes(...)
  local result = {}
  for _, part in ipairs({...}) do
    if type(part) == "string" then
      for i=1,#part do result[#result+1] = part:byte(i) end
      result[#result+1] = 0
    else
      result[#result+1] = part
    end
  end
  return result
end

-- As in CRSFEndpoint::sendParameter: only the first chunk begins with
-- parent/type; each response has the field ID and chunks remaining.
local function chunk(origin, id, payload, index, capacity)
  local remaining = math.ceil(#payload / capacity) - 1 - index
  assert(remaining >= 0)
  local data = {0xEA, origin, id, remaining}
  for i=index*capacity+1, math.min((index+1)*capacity, #payload) do
    data[#data+1] = payload[i]
  end
  return data
end

return {bytes=bytes, chunk=chunk}