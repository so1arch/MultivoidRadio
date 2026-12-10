-- MultivoidRadio: сообщает DLL, зажата ли ЛКМ с рацией в руках.
local STATE_FILE = "MultivoidRadio.state"   -- рядом с VotV-Win64-Shipping.exe
local RADIO_CLASS = "prop_tvremote"        -- предмет-рация (можно заменить)

local function setState(on)
  local f = io.open(STATE_FILE, "w")
  if f then f:write(on and "1" or "0"); f:close() end
end
setState(false)

local function isRadio(self)
  local ok, name = pcall(function() return self:get():GetClass():GetFullName() end)
  return ok and type(name) == "string" and name:find(RADIO_CLASS, 1, true) ~= nil
end

local registered = false
local function register()
  if registered then return end
  local ok1 = pcall(RegisterHook, "/Game/objects/prop.prop_C:playerHandUse_LMB",
    function(self) if isRadio(self) then setState(true) end end)
  local ok2 = pcall(RegisterHook, "/Game/objects/prop.prop_C:playerHandRelease_LMB",
    function(self) if isRadio(self) then setState(false) end end)
  registered = ok1 and ok2
  print(string.format("[MultivoidRadio] hooks registered: %s\n", tostring(registered)))
end

RegisterHook("/Script/Engine.PlayerController:ClientRestart", function() setState(false); register() end)
NotifyOnNewObject("/Game/objects/prop_tvremote.prop_tvremote_C", function() register() end)
print("[MultivoidRadio] lua loaded\n")
