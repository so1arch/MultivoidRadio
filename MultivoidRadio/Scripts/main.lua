-- MultivoidRadio v0.8: сообщает DLL (через файлы рядом с игрой):
--   MultivoidRadio.state -- зажата ли ЛКМ с пультом в руках (передача),
--   MultivoidRadio.has   -- есть ли у этого игрока пульт (в инвентаре или в руках) -- нужен, чтобы СЛЫШАТЬ рацию.
-- "В руках" определяется событиями самой игры (playerHoldPost / playerUnequip у предмета), а не опросом.
-- Проверки запускаются событиями + редким страховочным таймером; объекты кэшируются.
local STATE_FILE = "MultivoidRadio.state"
local HAS_FILE   = "MultivoidRadio.has"
local REMOTE_NAME  = "prop_tvremote"
local REMOTE_CLASS = "/Game/objects/prop_tvremote.prop_tvremote_C"
local SAFETY_POLL_MS = 10000

local function writeFile(path, on)
  local f = io.open(path, "w")
  if f then f:write(on and "1" or "0"); f:close() end
end
writeFile(STATE_FILE, false)
writeFile(HAS_FILE, false)

local stateOn = false
local function setState(on)
  if on == stateOn then return end
  stateOn = on
  writeFile(STATE_FILE, on)
end

local function valid(o)
  if o == nil then return false end
  local ok, v = pcall(function() return o:IsValid() end)
  return ok and v == true
end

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

local function unwrap(self)           -- параметр хука -> объект
  local ok, o = pcall(function() return self:get() end)
  if ok then return o end
  return nil
end

local heldRemote = nil                -- пульт, который игрок сейчас держит в руках (по событиям игры)
local scheduleCheck

local done = {}
local function hook(key, path, pre, post)
  if done[key] then return end
  local ok = pcall(RegisterHook, path, pre, post)
  if ok then done[key] = true end
  print(string.format("[MultivoidRadio] hook %s: %s\n", key, tostring(ok)))
end

local function register()
  -- ЛКМ у пульта (своя реализация) -- работает только когда он в руках
  hook("remote_use", "/Game/objects/prop_tvremote.prop_tvremote_C:playerHandUse_LMB", function(self)
    local o = unwrap(self); if valid(o) then heldRemote = o end
    setState(true)
  end)
  hook("prop_release", "/Game/objects/prop.prop_C:playerHandRelease_LMB", function(self) setState(false) end)
  hook("player_release", "/Game/main/mainPlayer.mainPlayer_C:playerHandRelease_LMB", function(self) setState(false) end)
  -- взяли предмет в руки / убрали из рук (события предмета; фильтр -- только пульт)
  hook("hold_post", "/Game/objects/prop.prop_C:playerHoldPost", function(self)
    local o = unwrap(self)
    if isRemoteObj(o) then heldRemote = o; print("[MultivoidRadio] event: remote taken in hand\n"); scheduleCheck(100) end
  end)
  local function released(tag)
    return function(self)
      local o = unwrap(self)
      if isRemoteObj(o) then heldRemote = nil; print("[MultivoidRadio] event: remote " .. tag .. "\n"); scheduleCheck(100) end
    end
  end
  hook("unequip", "/Game/objects/prop.prop_C:playerUnequip", released("unequip"))
  hook("unequpped", "/Game/objects/prop.prop_C:unequpped", released("unequpped"))
  hook("throw", "/Game/main/mainPlayer.mainPlayer_C:throwHoldingProp", function(self)
    if heldRemote ~= nil then heldRemote = nil; print("[MultivoidRadio] event: throw\n"); scheduleCheck(100) end
  end)
end

-- ---------------- кэш игрока/инвентаря ----------------
local cache = { player = nil, inv = nil, cls = nil, lastScan = -100, scanGap = 5 }
local function refresh()
  if valid(cache.player) and valid(cache.inv) then return end
  local now = os.clock()
  if now - cache.lastScan < cache.scanGap then return end   -- не ищем слишком часто (в меню инвентаря нет)
  cache.lastScan = now
  local invs = FindAllOf("propInventory_C")
  if invs then
    for _, inv in ipairs(invs) do
      local isPlayer = false
      pcall(function() isPlayer = (inv.Player == true) end)
      if isPlayer then
        cache.inv = inv
        local ok, owner = pcall(function() return inv.Owner end)
        if ok and valid(owner) then cache.player = owner end
        break
      end
    end
  end
  if not valid(cache.player) then
    local p = FindFirstOf("mainPlayer_C")
    if valid(p) then cache.player = p end
  end
  if valid(cache.inv) then cache.scanGap = 5 else cache.scanGap = math.min(60, cache.scanGap * 2) end
end

-- ---------------- источники "пульт у игрока" ----------------
local function inHands(p)
  -- Главный источник: события игры (playerHoldPost -> в руках, playerUnequip/unequpped/throw -> убрали).
  -- Расстояние до игрока НЕ проверяем: предмет из хотбара в руках может физически лежать где угодно.
  if heldRemote ~= nil then
    if valid(heldRemote) then return "hand(event)" end
    heldRemote = nil                        -- объект уничтожен (убрали в хотбар / удалили)
  end
  if not valid(p) then return nil end
  local function get(name)
    local ok, v = pcall(function() return p[name] end)
    if ok then return v end
    return nil
  end
  if isRemoteObj(get("holding_actor")) then return "hand(holding_actor)" end
  if isRemoteObj(get("grabbing_actor")) then return "hand(grabbing_actor)" end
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

-- ---------------- проверка ----------------
local lastHas = nil
local pending, recheck = false, false

local function updateHas()
  local t0 = os.clock()
  local wasScan = (not valid(cache.player)) or (not valid(cache.inv))
  refresh()
  local p = cache.player
  local why = inHands(p) or inInventory()
  local has = (why ~= nil)
  -- "нет" фиксируем только после повторной проверки через 0.7 с (момент перекладывания рука <-> инвентарь)
  if (not has) and lastHas == true and not recheck then
    recheck = true
    scheduleCheck(700)
    return
  end
  recheck = false
  if has ~= lastHas then
    lastHas = has
    writeFile(HAS_FILE, has)
    print(string.format("[MultivoidRadio] remote available: %s%s\n", tostring(has), why and (" via " .. why) or ""))
  end
  local dt = (os.clock() - t0) * 1000
  if dt > 1.5 then print(string.format("[MultivoidRadio] slow update: %.2f ms (full scan: %s)\n", dt, tostring(wasScan))) end
end

scheduleCheck = function(delayMs)
  if pending then return end
  pending = true
  ExecuteWithDelay(delayMs or 250, function()
    ExecuteInGameThread(function()
      pending = false
      pcall(updateHas)
    end)
  end)
end

local function registerInventoryEvents()
  for _, fn in ipairs({ "addObject", "takeObj", "moveIndex", "removeVol" }) do
    local key = "inv_" .. fn
    if not done[key] then
      local ok = pcall(RegisterHook, "/Game/objects/propInventory.propInventory_C:" .. fn,
        function(self) end,
        function(self)
          local inv = unwrap(self)
          local isPlayer = false
          pcall(function() isPlayer = (inv.Player == true) end)
          if isPlayer then
            cache.inv = inv                                   -- запоминаем инвентарь игрока без поиска по всем объектам
            local ok2, owner = pcall(function() return inv.Owner end)
            if ok2 and valid(owner) then cache.player = owner end
            scheduleCheck(250)
          end
        end)
      if ok then done[key] = true end
      print(string.format("[MultivoidRadio] hook %s: %s\n", key, tostring(ok)))
    end
  end
end

LoopAsync(SAFETY_POLL_MS, function()
  ExecuteInGameThread(function() pcall(updateHas) end)
  return false
end)

RegisterHook("/Script/Engine.PlayerController:ClientRestart", function()
  setState(false); heldRemote = nil
  register(); registerInventoryEvents(); scheduleCheck(1500)
end)
NotifyOnNewObject(REMOTE_CLASS, function() register() end)
NotifyOnNewObject("/Game/objects/propInventory.propInventory_C", function() registerInventoryEvents(); scheduleCheck(1000) end)
print("[MultivoidRadio] lua loaded (v0.7)\n")
