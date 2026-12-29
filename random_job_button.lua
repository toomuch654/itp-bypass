-- random_job_button.lua
-- Steal a Brainrot: draggable button that teleports to a random open public
-- server. Installs itself on join (Volt autoexec) and queues itself through
-- queue_on_teleport so the button comes back after every hop.

local SOURCE = [==[
local SELF_SOURCE = ...
if type(SELF_SOURCE) ~= "string" or #SELF_SOURCE == 0 then return end

local HttpService = game:GetService("HttpService")
local TeleportService = game:GetService("TeleportService")
local Players = game:GetService("Players")
local UserInputService = game:GetService("UserInputService")

local GAME_PLACE = 109983668079237 -- Steal a Brainrot
if game.PlaceId ~= GAME_PLACE then return end

local player = Players.LocalPlayer
if not player then
    local waitStart = os.clock()
    repeat
        task.wait(0.1)
        player = Players.LocalPlayer
    until player or os.clock() - waitStart > 30
end
if not player then return end

local playerGui = player:WaitForChild("PlayerGui", 10)
if not playerGui then return end

local gf = (getgenv and getgenv()) or _G
local now = os.clock()
if type(gf.__RJB_BuildAt) == "number" and now - gf.__RJB_BuildAt < 1.5
    and gf.__RJB_Gui and gf.__RJB_Gui.Parent then
    return
end
gf.__RJB_BuildAt = now

if type(gf.__RJB_Cleanup) == "function" then pcall(gf.__RJB_Cleanup) end
if gf.__RJB_Gui and gf.__RJB_Gui.Parent then
    pcall(function() gf.__RJB_Gui:Destroy() end)
end

local W, H = 196, 46
local POS_FILE = "random_job_button_pos.json"
local BG = Color3.fromRGB(13, 30, 23)
local BG_HOVER = Color3.fromRGB(21, 48, 36)
local BG_BUSY = Color3.fromRGB(21, 48, 36)
local EDGE = Color3.fromRGB(255, 210, 110)
local TEXT = Color3.fromRGB(247, 245, 233)

local FONT = Enum.Font.GothamBold
pcall(function()
    local f = Enum.Font.BuilderSansBold
    if f then FONT = f end
end)

local function log(msg)
    print(("[random-job] %s"):format(tostring(msg)))
end

local function viewportSize()
    local cam = workspace.CurrentCamera
    return (cam and cam.ViewportSize) or Vector2.new(1280, 720)
end

local function loadPos()
    local pos = { x = 24, y = 220 }
    pcall(function()
        if isfile and readfile and isfile(POS_FILE) then
            local raw = tostring(readfile(POS_FILE) or "")
            raw = raw:gsub("^\239\187\191", "")
            local d = HttpService:JSONDecode(raw)
            if type(d) == "table" and tonumber(d.x) and tonumber(d.y) then
                pos.x, pos.y = tonumber(d.x), tonumber(d.y)
            end
        end
    end)
    return pos
end

local function savePos(x, y)
    pcall(function()
        if writefile then
            writefile(POS_FILE, HttpService:JSONEncode({ x = x, y = y }))
        end
    end)
end

local conns = {}
local function track(c)
    conns[#conns + 1] = c
    return c
end
gf.__RJB_Cleanup = function()
    for _, c in ipairs(conns) do
        pcall(function() c:Disconnect() end)
    end
end

local gui = Instance.new("ScreenGui")
gui.Name = "RandomJobButtonGui"
gui.ResetOnSpawn = false
gui.IgnoreGuiInset = true
gui.ZIndexBehavior = Enum.ZIndexBehavior.Sibling
gui.DisplayOrder = 2147483000
gf.__RJB_Gui = gui
gui.Parent = playerGui

local saved = loadPos()
local vp = viewportSize()
local startX = math.clamp(math.floor(saved.x), 0, math.max(0, vp.X - W))
local startY = math.clamp(math.floor(saved.y), 0, math.max(0, vp.Y - H))

local btn = Instance.new("TextButton")
btn.Name = "RandomJobButton"
btn.AnchorPoint = Vector2.new(0, 0)
btn.Position = UDim2.fromOffset(startX, startY)
btn.Size = UDim2.fromOffset(W, H)
btn.BackgroundColor3 = BG
btn.BorderSizePixel = 0
btn.AutoButtonColor = false
btn.Active = true
btn.Text = "RANDOM SERVER"
btn.TextColor3 = TEXT
btn.TextSize = 13
btn.Font = FONT
btn.ZIndex = 1
btn.Parent = gui

local corner = Instance.new("UICorner")
corner.CornerRadius = UDim.new(0, 10)
corner.Parent = btn

local stroke = Instance.new("UIStroke")
stroke.Color = EDGE
stroke.Thickness = 1.2
stroke.Transparency = 0.15
stroke.ApplyStrokeMode = Enum.ApplyStrokeMode.Border
stroke.Parent = btn

local dragging, moved = false, false
local dragStart, startPos = nil, nil

local function paint(color)
    btn.BackgroundColor3 = color
end

track(btn.InputBegan:Connect(function(input)
    if input.UserInputType == Enum.UserInputType.MouseButton1
        or input.UserInputType == Enum.UserInputType.Touch then
        dragging = true
        moved = false
        dragStart = input.Position
        startPos = btn.Position
    end
end))

track(UserInputService.InputChanged:Connect(function(input)
    if not dragging then return end
    if input.UserInputType ~= Enum.UserInputType.MouseMovement
        and input.UserInputType ~= Enum.UserInputType.Touch then return end
    local dx = input.Position.X - dragStart.X
    local dy = input.Position.Y - dragStart.Y
    if math.abs(dx) > 3 or math.abs(dy) > 3 then moved = true end
    local view = viewportSize()
    local nx = math.clamp(startPos.X.Offset + dx, 0, math.max(0, view.X - W))
    local ny = math.clamp(startPos.Y.Offset + dy, 0, math.max(0, view.Y - H))
    btn.Position = UDim2.fromOffset(math.floor(nx), math.floor(ny))
end))

track(UserInputService.InputEnded:Connect(function(input)
    if not dragging then return end
    if input.UserInputType ~= Enum.UserInputType.MouseButton1
        and input.UserInputType ~= Enum.UserInputType.Touch then return end
    dragging = false
    if moved then
        savePos(btn.Position.X.Offset, btn.Position.Y.Offset)
    end
end))

track(btn.MouseEnter:Connect(function()
    if not gf.__RJB_Busy then paint(BG_HOVER) end
end))
track(btn.MouseLeave:Connect(function()
    if not gf.__RJB_Busy then paint(BG) end
end))

local function httpGet(url)
    local ok, body = pcall(function()
        return game:HttpGet(url)
    end)
    if ok and type(body) == "string" and #body > 0 then return body end

    if type(request) == "function" then
        local rok, res = pcall(request, { Url = url, Method = "GET" })
        if rok and type(res) == "table" and type(res.Body) == "string" and #res.Body > 0 then
            return res.Body
        end
    end
    if type(http_request) == "function" then
        local rok, res = pcall(http_request, { Url = url, Method = "GET" })
        if rok and type(res) == "table" and type(res.Body) == "string" and #res.Body > 0 then
            return res.Body
        end
    end
    if type(syn) == "table" and type(syn.request) == "function" then
        local rok, res = pcall(syn.request, { Url = url, Method = "GET" })
        if rok and type(res) == "table" and type(res.Body) == "string" and #res.Body > 0 then
            return res.Body
        end
    end
    return nil, "HTTP request failed"
end

local function tryServerPage(url)
    local body, err = httpGet(url)
    if not body then return nil, err or "no response" end
    local ok, decoded = pcall(function()
        return HttpService:JSONDecode(body)
    end)
    if not ok or type(decoded) ~= "table" then return nil, "bad JSON" end
    if type(decoded.errors) == "table" then return nil, "API error/rate limit" end
    if type(decoded.data) ~= "table" then return nil, "empty response" end
    return decoded
end

local function fetchRandomServer(onProgress)
    local placeId = GAME_PLACE
    local currentJob = game.JobId
    local MAX_PAGES, PAGE_LIMIT, MIN_PLAYERS = 50, 100, 3
    local ROUND_TIME = 20
    local TARGET_CANDIDATES = 300
    local servers, seen = {}, {}
    local scanned, rounds = 0, 0
    local backoff = 2
    local lastProgressAt = 0

    local function report(found, page)
        if not onProgress then return end
        local now = os.clock()
        if now - lastProgressAt < 0.25 then return end
        lastProgressAt = now
        pcall(onProgress, found, scanned, rounds, page)
    end

    while true do
        rounds = rounds + 1
        local cursor = nil
        local roundStart = os.clock()
        local roundEndedEarly = false

        for page = 1, MAX_PAGES do
            if os.clock() - roundStart > ROUND_TIME then
                roundEndedEarly = true
                break
            end
            local url = ("https://games.roblox.com/v1/games/%d/servers/Public?sortOrder=Desc&excludeFullGames=true&limit=%d"):format(placeId, PAGE_LIMIT)
            if cursor and cursor ~= "" then
                url = url .. "&cursor=" .. HttpService:UrlEncode(tostring(cursor))
            end

            local decoded, err = nil, nil
            for attempt = 1, 4 do
                decoded, err = tryServerPage(url)
                if decoded then
                    backoff = 2
                    break
                end
                report(#servers, page)
                task.wait(backoff)
                backoff = math.min(backoff * 2, 15)
            end
            if not decoded then
                log(("server list page %d failed (round %d, %d found so far): %s"):format(page, rounds, #servers, tostring(err)))
                roundEndedEarly = true
                break
            end

            for _, srv in ipairs(decoded.data) do
                scanned = scanned + 1
                local id = srv.id
                if type(id) == "string" and #id > 0 and id ~= currentJob and not seen[id] then
                    local playing = tonumber(srv.playing) or 0
                    local maxPlayers = tonumber(srv.maxPlayers) or 0
                    if maxPlayers > 0 and playing < maxPlayers and playing > MIN_PLAYERS then
                        seen[id] = true
                        servers[#servers + 1] = {
                            id = id,
                            playing = playing,
                            maxPlayers = maxPlayers,
                            ping = tonumber(srv.ping) or 0,
                        }
                    end
                end
            end

            report(#servers, page)
            if #servers >= TARGET_CANDIDATES then break end

            cursor = decoded.nextPageCursor
            if not cursor or cursor == "" then
                roundEndedEarly = false
                break
            end
            task.wait(0.05)
        end

        if #servers > 0 then
            math.randomseed(math.floor(os.clock() * 1000000) % 2147483647 + 1)
            local pick = servers[math.random(1, #servers)]
            log(("round %d: %d server(s) with >3 open slots, %d scanned"):format(rounds, #servers, scanned))
            return pick, #servers, scanned
        end

        local waitFor = roundEndedEarly and math.min(3 + rounds, 10) or 2
        log(("round %d: no open >3 server yet (%d scanned), retrying in %ds"):format(rounds, scanned, waitFor))
        report(0, 0)
        task.wait(waitFor)
    end
end

local function luaQuote(s)
    s = s:gsub("\\", "\\\\")
    s = s:gsub("\r", "\\r")
    s = s:gsub("\n", "\\n")
    s = s:gsub("\t", "\\t")
    s = s:gsub('"', '\\"')
    return '"' .. s .. '"'
end

local function queueSelf()
    local wrapper = "local SOURCE = " .. luaQuote(SELF_SOURCE)
        .. "\nlocal loader = loadstring or load\nlocal fn = loader and loader(SOURCE)\nif type(fn) == \"function\" then fn(SOURCE) end\n"
    local q = queue_on_teleport
    if type(q) ~= "function" and type(syn) == "table" then q = syn.queue_on_teleport end
    if type(q) == "function" then
        local ok = pcall(q, wrapper)
        return ok
    end
    return false
end

local function setBusy(state, text, bg)
    gf.__RJB_Busy = state
    btn.Active = not state
    btn.Text = text
    paint(bg or (state and BG_BUSY or BG))
end

local busyToken = nil
local function resetButton()
    busyToken = nil
    setBusy(false, "RANDOM SERVER", BG)
end

local function onClick()
    if gf.__RJB_Busy then return end
    local token = {}
    busyToken = token
    setBusy(true, "FINDING SERVER...", BG_BUSY)

    task.spawn(function()
        while busyToken == token do
            local pick, info, scanned = fetchRandomServer(function(found, total, round, page)
                if busyToken == token and btn and btn.Parent then
                    btn.Text = ("SEARCHING... %d"):format(found)
                end
            end)
            if busyToken ~= token then return end
            if not pick then
                log(info or "no open public servers found")
                task.wait(1)
                continue
            end

            btn.Text = ("JOINING %s..."):format(string.sub(pick.id, 1, 8))
            local queued = queueSelf()
            gf.__RJB_PendingJob = pick.id
            log(("picked %s (%d/%d players, %d ms) from %d server(s) with >3 players (%d scanned), queued=%s -> teleporting"):format(
                pick.id, pick.playing, pick.maxPlayers, pick.ping, info, scanned or 0, tostring(queued)
            ))

            local ok, err = pcall(function()
                TeleportService:TeleportToPlaceInstance(GAME_PLACE, pick.id, player)
            end)
            if ok then
                log(("teleport requested -> %s (%d/%d players)"):format(pick.id, pick.playing, pick.maxPlayers))
                task.delay(12, function()
                    if busyToken == token and btn and btn.Parent then
                        resetButton()
                    end
                end)
                return
            end

            gf.__RJB_PendingJob = nil
            log(("teleport failed (%s) - searching for another server"):format(tostring(err)))
            btn.Text = "TELEPORT FAILED - RETRY"
            task.wait(1)
        end
    end)
end

track(btn.Activated:Connect(function()
    if not moved then onClick() end
end))

pcall(function()
    track(TeleportService.TeleportInitFailed:Connect(function(plr, result, err)
        if plr ~= player then return end
        if not gf.__RJB_Busy then return end
        gf.__RJB_PendingJob = nil
        log(("teleport init failed (%s): %s - trying again"):format(tostring(result), tostring(err)))
        resetButton()
        task.delay(0.5, function()
            if not gf.__RJB_Busy then onClick() end
        end)
    end))
end)

log("button ready")
]==]

local loader = loadstring or load
if type(loader) ~= "function" then
    loader = rawget(getfenv and getfenv() or _G, "loadstring")
end
local fn = loader and loader(SOURCE)
if type(fn) == "function" then
    fn(SOURCE)
else
    warn("[random-job] loadstring unavailable; cannot start button")
end
