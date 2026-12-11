-- MultivoidRadio v0.3: сообщает DLL (через файлы рядом с игрой):
--   MultivoidRadio.state -- зажата ли ЛКМ с пультом в руках (передача),
--   MultivoidRadio.has   -- есть ли у этого игрока пульт (в руках или в инвентаре) -- нужен, чтобы СЛЫШАТЬ рацию.
local STATE_FILE = "MultivoidRadio.state"
local HAS_FILE   = "MultivoidRadio.has"
local REMOTE_NAME  = "prop_tvremote"
local REMOTE_CLASS = "/Game/objects/prop_tvremote.prop_tvremote_C"

local function writeFile(path, on)
  local f = io.open(path, "w")
  if f then f:write(on and "1" or "0"); f:close() end
end
writeFile(STATE_FILE, false)
writeFile(HAS_FILE, false)

local function setState(on) writeFile(STATE_FILE, on) end

local done = {}
local function hook(key, path, fn)
  if done[key] then return end
  local ok = pcall(RegisterHook, path, fn)
  if ok then done[key] = true end
  print(string.format("[MultivoidRadio] hook %s: %s\n", key, tostring(ok)))
end

local function register()
  hook("remote_use", "/Game/objects/prop_tvremote.prop_tvremote_C:playerHandUse_LMB", function(self)
    setState(true)
  end)
  hook("prop_release", "/Game/objects/prop.prop_C:playerHandRelease_LMB", function(self) setState(false) end)
  hook("player_release", "/Game/main/mainPlayer.mainPlayer_C:playerHandRelease_LMB", function(self) setState(false) end)
end

-- ---- есть ли пульт у игрока ----
local lastHas = nil
local invLogged = 0
local function checkInventory(cls)
  local invs = FindAllOf("propInventory_C")
  if not invs then return false end
  for _, inv in ipairs(invs) do
    local isPlayer = false
    pcall(function() isPlayer = inv.Player == true end)
    if isPlayer then
      local out = {}
      local ok, r1, r2 = pcall(function() return inv:isClassInInventory(cls, true, out) end)
      if invLogged < 4 then
        invLogged = invLogged + 1
        print(string.format("[MultivoidRadio] isClassInInventory: ok=%s r1=%s r2=%s out=%s\n",
          tostring(ok), tostring(r1), tostring(r2), tostring(out.return_ or out["return"])))
      end
      if r1 == true or r2 == true or out["return"] == true or out.return_ == true then return true end
    end
  end
  return false
end

local function updateHas()
  local has = false
  local p = FindFirstOf("mainPlayer_C")
  if p and p:IsValid() then
    local ok, holdingName = pcall(function()
      local h = p.holding_actor
      if h and h:IsValid() then return h:GetFullName() end
      return nil
    end)
    if ok and holdingName and holdingName:find(REMOTE_NAME, 1, true) then
      has = true
    else
      local cls = StaticFindObject(REMOTE_CLASS)
      if cls and cls:IsValid() then
        local ok2, r = pcall(checkInventory, cls)
        has = ok2 and r == true
      end
    end
  end
  if has ~= lastHas then
    lastHas = has
    writeFile(HAS_FILE, has)
    print(string.format("[MultivoidRadio] remote available: %s\n", tostring(has)))
  end
end

LoopAsync(500, function()
  ExecuteInGameThread(function() pcall(updateHas) end)
  return false
end)

RegisterHook("/Script/Engine.PlayerController:ClientRestart", function() setState(false); register() end)
NotifyOnNewObject("/Game/objects/prop_tvremote.prop_tvremote_C", function() register() end)
print("[MultivoidRadio] lua loaded (v0.3)\n")
