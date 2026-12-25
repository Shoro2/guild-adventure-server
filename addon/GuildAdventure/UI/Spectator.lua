-- The raid tank uses the player's own Watch session. Other bots can be viewed remotely.
local GA = GuildAdventure
local UI, W = GA.UI, GA.UI.W
local hud, current, collapsed, reopen
local watchedTank, hiddenTank, subscribedWelcome
local gold, white, muted = "|cffffd36e", "|cfff5f4e9", "|cffacbdcc"

function UI.Observe(guid)
    if guid == hiddenTank and current and current.self then
        hiddenTank = nil
        UI.RenderObserver(current)
        return
    end
    GA.Protocol.Request("OBSERVE", { g = guid }, UI.RequestCallback())
end

-- A relog rebuilds the UI. Wait for both the confirmed Watch state and
-- the run list, in either order. A closed panel stays closed on run updates.
local function syncTankView()
    local state = GA.State
    local g = state.control.g
    local run = g and state.BotDungeonRun(g)
    if not state.IsConnected() or not state.IsWatching() or state.control.busy
        or not state.IsRaidRun(run) or run.g ~= g then
        watchedTank = nil
        if current and current.self and state.IsConnected() and not state.control.busy then
            UI.Observe(0)
        end
        return
    end
    -- Every HELLO clears the server subscription. The new WELCOME
    -- replaces state.server even on a loading screen with the same player.
    if watchedTank ~= g or subscribedWelcome ~= state.server then
        watchedTank, subscribedWelcome = g, state.server
        UI.Observe(g)
    end
end

local function label(parent, x, y, width, font, align)
    local f = W.Label(parent, "", font or "GameFontHighlightSmall", align)
    f:SetPoint("TOPLEFT", parent, "TOPLEFT", x, -y)
    f:SetWidth(width)
    f:SetHeight(15)
    f:SetWordWrap(false)
    return f
end

local function strip(parent, x, y, width, height, r, g, b)
    local t = parent:CreateTexture(nil, "BACKGROUND")
    t:SetTexture("Interface\\Buttons\\WHITE8X8")
    t:SetPoint("TOPLEFT", parent, "TOPLEFT", x, -y)
    t:SetWidth(width)
    t:SetHeight(height)
    t:SetVertexColor(r, g, b, 0.94)
    return t
end

local function member(parent)
    local row = CreateFrame("Button", nil, parent)
    row:SetWidth(79)
    row:SetHeight(22)
    strip(row, 0, 0, 79, 21, 0.13, 0.15, 0.19)
    row.hp = strip(row, 0, 0, 79, 17, 0.13, 0.46, 0.32)
    row.mana = strip(row, 0, 17, 79, 4, 0.18, 0.52, 1)
    row.hp:SetDrawLayer("ARTWORK")
    row.mana:SetDrawLayer("ARTWORK")
    row.name = label(row, 0, 1, 79, nil, "CENTER")
    row:SetHighlightTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight")
    row:SetScript("OnClick", function(self)
        if current and current.self then
            if self.guid and GA.State.GetBot(self.guid) then UI.ShowBot(self.guid) end
            return
        end
        if self.guid and current and self.guid ~= current.g and self.guid ~= GA.State.control.leader then
            UI.Observe(self.guid)
        end
    end)
    row:SetScript("OnEnter", function(self)
        GameTooltip:SetOwner(self, "ANCHOR_LEFT")
        GameTooltip:SetText(self.tip)
        GameTooltip:Show()
    end)
    row:SetScript("OnLeave", function() GameTooltip:Hide() end)
    return row
end

local function createView()
    local f = W.Panel(UIParent, 0.88)
    f:SetWidth(348)
    f:SetPoint("RIGHT", UIParent, "RIGHT", -18, 0)
    f:SetFrameStrata("MEDIUM")
    f:SetMovable(true)
    f:SetClampedToScreen(true)
    f:EnableMouse(true)
    f:RegisterForDrag("LeftButton")
    f:SetScript("OnDragStart", function(self) self:StartMoving() end)
    f:SetScript("OnDragStop", function(self) self:StopMovingOrSizing() end)
    f.title = label(f, 12, 9, 235, "GameFontNormal")
    f.time = label(f, 218, 9, 56, nil, "RIGHT")
    f.fold = W.Button(f, "-", 24, 19, function()
        collapsed = not collapsed
        if current then UI.RenderObserver(current) end
    end)
    f.fold:SetPoint("TOPRIGHT", f, "TOPRIGHT", -36, -7)
    f.close = W.Button(f, "X", 24, 19, function()
        if current and current.self then
            -- Keep the AI's target mirrored while the player uses the guild window.
            hiddenTank = current.g
            f:Hide()
        else
            UI.Observe(0)
        end
    end)
    f.close:SetPoint("TOPRIGHT", f, "TOPRIGHT", -10, -7)
    W.SetTooltip(f.close, "Stop spectating", "Return to your character.")
    f.target = label(f, 12, 29, 324)
    f.zone = label(f, 12, 48, 324, "GameFontNormalSmall")
    f.stats = label(f, 12, 65, 324)
    f.boss, f.rows, f.drops = {}, {}, {}
    for i = 1, 2 do f.boss[i] = label(f, 12 + (i-1)*164, 83, 163) end
    for i = 1, 40 do f.rows[i] = member(f) end
    f.loot = W.Panel(f, 0.84)
    f.loot:SetWidth(348)
    f.loot:SetPoint("TOPLEFT", f, "BOTTOMLEFT", 0, -2)
    label(f.loot, 12, 7, 315, "GameFontNormalSmall"):SetText("Recent epic drops")
    for i = 1, 3 do
        f.drops[i] = { item = label(f.loot, 12, 9 + 17*i, 226),
                       owner = label(f.loot, 239, 9 + 17*i, 97, nil, "RIGHT") }
    end
    return f
end

local function stop()
    if hud then hud:Hide() end
    hiddenTank = nil
    current = nil
    if reopen then UI.Show("roster") end
    reopen = nil
end

function UI.RenderObserver(view)
    if not view.g or view.g == 0 then
        -- An interrupted self subscription can end without a new WELCOME.
        -- Retry on the next confirmed run update and respect a hidden panel.
        local hidden = watchedTank and hiddenTank
        watchedTank = nil
        stop()
        hiddenTank = hidden
        return
    end
    if view.self and view.g == hiddenTank then current = view return end
    hiddenTank = nil
    if not hud then hud = createView() end
    if not current and not view.self and UI.IsShown() then
        reopen = true
        UI.Hide()
    end
    if not current or current.self ~= view.self then
        W.SetTooltip(hud.close, view.self and "Hide raid panel" or "Stop spectating",
            view.self and "The AI keeps playing. Use Return to leader on the control bar to leave the tank." or "Return to your character.")
    end
    current = view
    local sec = view.seconds or 0
    hud.time:SetText((view.combat and "|cffff9a74" or muted) .. string.format("%d:%02d", math.floor(sec/60), sec%60))
    hud.title:SetText((view.self and "|cff67e2bcTANK" or view.cam and "|cff67e2bcLIVE" or "|cff86c8ffREMOTE") .. "   " .. white .. (view.name or ""))
    hud.target:SetText(muted .. "Target   " .. white .. (view.target or "None") ..
        (view.thp and ("   " .. gold .. view.thp .. "%") or ""))
    hud.zone:SetText(view.run and string.format("%s    %d/%d bosses", view.zone or "Run", view.down or 0, view.total or 0)
        or (view.self and "Watching the tank" or view.cam and "Following the bot camera" or "Remote view   |   Camera requires the same area and an idle viewer"))
    hud.stats:SetText(string.format("%s%d/%d alive     %s%d deaths     %d wipes", white, view.alive or 0, view.count or 0,
        muted, view.deaths or 0, view.wipes or 0))
    hud.fold:SetText(collapsed and "+" or "-")
    local y = 85
    for i = 1, 2 do
        local boss = view["boss"..i]
        hud.boss[i]:SetText(boss and (gold .. boss .. "  " .. white .. (view["hp"..i] or 0) .. "%") or "")
        if boss then y = 103 end
    end
    local n = 0
    if not collapsed then
        for g, name, class, hp, mp, combat in string.gmatch(view.bars or "", "(%d+),([^,]+),(%d+),(%d+),(%-?%d+),(%d);") do
            if n == 40 then break end
            local row = hud.rows[n+1]
            g, hp, mp = tonumber(g), tonumber(hp), tonumber(mp)
            row.guid = g
            row:ClearAllPoints()
            row:SetPoint("TOPLEFT", hud, "TOPLEFT", 12 + (n%4)*82, -y - math.floor(n/4)*24)
            row.hp:SetWidth(math.max(1, hp*0.79))
            row.hp:SetVertexColor(hp < 35 and 0.82 or hp < 65 and 0.65 or 0.09, hp < 35 and 0.16 or 0.42, 0.25, 1)
            if hp > 0 then row.hp:Show() else row.hp:Hide() end
            if mp > 0 and hp > 0 then row.mana:SetWidth(mp*0.79) row.mana:Show() else row.mana:Hide() end
            row.name:SetText((hp == 0 and "|cffff8181" or g == view.g and gold or white) .. name)
            row.tip = name .. "   " .. (hp > 0 and (hp .. "% HP") or "Dead") ..
                (mp >= 0 and ("   " .. mp .. "% mana") or "") .. (combat == "1" and "   In combat" or "")
            row:Show()
            n = n+1
        end
    end
    for i = n+1, 40 do hud.rows[i]:Hide() end
    hud:SetHeight(y + math.ceil(n/4)*24 + 8)
    if view.run and not collapsed then
        local drops = 0
        for i = 1, 3 do
            local item = view["loot"..i]
            if item then drops = drops+1 end
            hud.drops[i].item:SetText(item and (((view["q"..i] or 4) >= 5 and "|cffff9900" or "|cffce94ff") .. item)
                or (i == 1 and (muted .. "No epic drops yet") or ""))
            hud.drops[i].owner:SetText(view["who"..i] or "")
        end
        hud.loot:SetHeight(33 + 17*math.max(drops, 1))
        hud.loot:Show()
    else
        hud.loot:Hide()
    end
    hud:Show()
end

GA.On("OBS_VIEW", UI.RenderObserver)
GA.On("CONTROL", syncTankView)
GA.On("DUNGEON_RUNS", syncTankView)
GA.On("DUNGEONS", syncTankView)
GA.On("CONNECTION", syncTankView)
GA.On("CONNECTION", function() if current and not GA.State.IsConnected() then stop() end end)
GA.On("ENTERING_WORLD", function()
    if current and not current.self then reopen = nil stop() end
end)
