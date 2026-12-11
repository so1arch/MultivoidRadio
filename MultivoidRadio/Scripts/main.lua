-- MultivoidRadio v0.4: сообщает DLL (через файлы рядом с игрой):
--   MultivoidRadio.state -- зажата ли ЛКМ с пультом в руках (передача),
--   MultivoidRadio.has   -- есть ли у этого игрока пульт (в руках ИЛИ в инвентаре) -- нужен, чтобы СЛЫШАТЬ рацию.
-- Оптимизация: объекты игрока/инвентаря кэшируются, полный поиск по всем объектам (FindAllOf) делается только
-- когда кэш пропал, и не чаще раза в 5 секунд. Обычный тик -- несколько чтений полей и один вызов проверки инвентаря.
local STATE_FILE = "MultivoidRadio.state"
local HAS_FILE   = "MultivoidRadio.has"
local REMOTE_NAME  = "prop_tvremote"
local REMOTE_CLASS = "/Game/objects/prop_tvremote.prop_tvremote_C"
local POLL_MS = 750

local function writeFile(path, on)
  local f = io.open(path, "w")
  if f then f:write(on and "1" or "0"); f:close() end
end
writeFile(STATE_FILE, false)
writeFile(HAS_FILE, false)

local stateOn = false
local function setState(on)
  if on == stateOn then return end          -- не пишем файл, если ничего не изменилось
  stateOn = on
  writeFile(STATE_FILE, on)
end

local done = {}
local function hook(key, path, fn)
  if done[key] then return end
  local ok = pcall(RegisterHook, path, fn)
  if ok then done[key] = true end
  print(string.format("[MultivoidRadio] hook %s: %s\n", key, tostring(ok)))
end

local function register()
  hook("remote_use", "/Game/objects/prop_tvremote.prop_tvremote_C:playerHandUse_LMB", function(self) setState(true) end)
  hook("prop_release", "/Game/objects/prop.prop_C:playerHandRelease_LMB", function(self) setState(false) end)
  hook("player_release", "/Game/main/mainPlayer.mainPlayer_C:playerHandRelease_LMB", function(self) setState(false) end)
end

-- ---------------- кэш объектов ----------------
local cache = { player = nil, inv = nil, cls = nil, lastScan = -100 }
local function valid(o)
  if o == nil then return false end
  local ok, v = pcall(function() return o:IsValid() end)
  return ok and v == true
end

local function refresh()
  if valid(cache.player) and valid(cache.inv) then return end
  local now = os.clock()
  if now - cache.lastScan < 5 then return end      -- полный поиск не чаще раза в 5 с
  cache.lastScan = now
  cache.player, cache.inv = nil, nil
  local invs = FindAllOf("propInventory_C")
  if invs then
    for _, inv in ipairs(invs) do
      local isPlayer = false
      pcall(function() isPlayer = (inv.Player == true) end)
      if isPlayer then
        cache.inv = inv
        local ok, owner = pcall(function() return inv.Owner end)   -- владелец инвентаря = НАСТОЯЩИЙ локальный игрок
        if ok and valid(owner) then cache.player = owner end
        break
      end
    end
  end
  if not valid(cache.player) then
    local p = FindFirstOf("mainPlayer_C")
    if valid(p) then cache.player = p end
  end
end

-- пульт ли это (по классу; результат кэшируется по адресу класса)
local classIsRemote = {}
local function isRemoteObj(o)
  if not valid(o) then return false end
  local ok, res = pcall(function()
    local c = o:GetClass()
    local key = c:GetAddress()
    local r = classIsRemote[key]
    if r == nil then
      r = (c:GetFullName():find(REMOTE_NAME, 1, true) ~= nil)
      classIsRemote[key] = r
    end
    return r
  end)
  return ok and res == true
end

local function inHands(p)
  local function get(name)
    local ok, v = pcall(function() return p[name] end)
    if ok then return v end
    return nil
  end
  if isRemoteObj(get("holding_actor")) then return "hand(holding_actor)" end
  if isRemoteObj(get("grabbing_actor")) then return "hand(grabbing_actor)" end
  local okn, nm = pcall(function() return p.holding_name:ToString() end)
  if okn and type(nm) == "string" and nm:lower():find("tvremote", 1, true) then return "hand(holding_name)" end
  return nil
end

local function inInventory()
  if not valid(cache.inv) then return nil end
  if not valid(cache.cls) then cache.cls = StaticFindObject(REMOTE_CLASS) end
  if not valid(cache.cls) then return nil end
  local out = {}
  local ok, r1, r2 = pcall(function() return cache.inv:isClassInInventory(cache.cls, true, out) end)
  if ok and (r1 == true or r2 == true or out["return"] == true or out.return_ == true) then return "inventory" end
  return nil
end

-- ---------------- опрос ----------------
local lastHas, falseStreak = nil, 0
local function describe(o)
  if not valid(o) then return "nil" end
  local ok, n = pcall(function() return o:GetClass():GetFullName() end)
  return ok and tostring(n) or "?"
end

local function updateHas()
  refresh()
  local has, why = false, nil
  local p = cache.player
  if valid(p) then
    why = inHands(p) or inInventory()
    has = (why ~= nil)
  end
  -- защита от мигания в момент перекладывания пульта рука <-> инвентарь: "нет" только после 2 проверок подряд
  if has then falseStreak = 0 else falseStreak = falseStreak + 1 end
  local effective = has or (lastHas == true and falseStreak < 2)
  if effective ~= lastHas then
    lastHas = effective
    writeFile(HAS_FILE, effective)
    if effective then
      print(string.format("[MultivoidRadio] remote available: true via %s\n", tostring(why)))
    else
      local hold, grab = "nil", "nil"
      if valid(p) then
        local ok1, h = pcall(function() return p.holding_actor end); if ok1 then hold = describe(h) end
        local ok2, g = pcall(function() return p.grabbing_actor end); if ok2 then grab = describe(g) end
      end
      print(string.format("[MultivoidRadio] remote available: false (holding=%s grabbing=%s)\n", hold, grab))
    end
  end
end

LoopAsync(POLL_MS, function()
  ExecuteInGameThread(function() pcall(updateHas) end)
  return false
end)

RegisterHook("/Script/Engine.PlayerController:ClientRestart", function() setState(false); register() end)
NotifyOnNewObject("/Game/objects/prop_tvremote.prop_tvremote_C", function() register() end)
print("[MultivoidRadio] lua loaded (v0.4)\n")
