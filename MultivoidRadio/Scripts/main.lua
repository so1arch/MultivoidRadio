-- MultivoidRadio v0.1.1: сообщает DLL, зажата ли ЛКМ с рацией (пультом от ТВ) в руках.
local STATE_FILE = "MultivoidRadio.state"   -- рядом с VotV-Win64-Shipping.exe

local function setState(on)
  local f = io.open(STATE_FILE, "w")
  if f then f:write(on and "1" or "0"); f:close() end
end
setState(false)

local done = {}
local function hook(key, path, fn)
  if done[key] then return end
  local ok = pcall(RegisterHook, path, fn)
  if ok then done[key] = true end
  print(string.format("[MultivoidRadio] hook %s: %s\n", key, tostring(ok)))
end

local function register()
  -- у пульта своя реализация ЛКМ, поэтому хук на prop_C для него не срабатывает
  hook("remote_use", "/Game/objects/prop_tvremote.prop_tvremote_C:playerHandUse_LMB", function(self)
    print("[MultivoidRadio] LMB DOWN on remote\n")
    setState(true)
  end)
  -- отпускание ЛКМ: любой предмет (выключить передачу всегда безопасно)
  hook("prop_release", "/Game/objects/prop.prop_C:playerHandRelease_LMB", function(self)
    setState(false)
  end)
  hook("player_release", "/Game/main/mainPlayer.mainPlayer_C:playerHandRelease_LMB", function(self)
    setState(false)
  end)
end

RegisterHook("/Script/Engine.PlayerController:ClientRestart", function() setState(false); register() end)
NotifyOnNewObject("/Game/objects/prop_tvremote.prop_tvremote_C", function() register() end)
print("[MultivoidRadio] lua loaded (v0.1.1)\n")
