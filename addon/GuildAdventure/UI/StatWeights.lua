-- Configurable gear stat weights UI (StatWeights.h).
-- One reusable panel, two places:
--   1. Settings tab -> "Stat weights" (guild-level per-spec defaults for Leveling <60 and Level 60+)
--   2. Bot detail -> Behaviour sub-tab -> "Stat weights" toggle (per-bot overrides on top of guild spec weights)

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local Data = GA.Data
local State = GA.State
local Protocol = GA.Protocol

local StatWeights = {}
UI.StatWeights = StatWeights

StatWeights.ROW_HEIGHT = 26
StatWeights.SIDEBAR_WIDTH = 166
StatWeights.MIN_SCALED = -500
StatWeights.MAX_SCALED = 2000
StatWeights.STEP_SCALED = 10 -- 0.10

local SOURCE_TEXT = {
    default = W.COLORS.grey .. "default|r",
    guild   = W.COLORS.gold .. "guild|r",
    own     = W.COLORS.green .. "this bot|r",
}

local function FormatScaled(v)
    return string.format("%.2f", (tonumber(v) or 0) / 100)
end

local function ParseWeightText(text)
    text = string.gsub(text or "", "^%s*(.-)%s*$", "%1")
    text = string.gsub(text, ",", ".")
    local n = tonumber(text)
    if not n then
        return nil
    end
    local scaled = math.floor(n * 100 + (n >= 0 and 0.5 or -0.5))
    if scaled < StatWeights.MIN_SCALED or scaled > StatWeights.MAX_SCALED then
        return nil
    end
    return scaled
end

local function CurrentSpec(panel)
    local g = panel.scope() or 0
    if g > 0 then
        local view = State.statWeights.views[State.SWViewKey(g)]
        if view and view.meta then
            return g, view.meta.cls or 1, view.meta.tab or 0, view.meta.var or 0, view.meta.ph or 0
        end
        local bot = State.GetBot(g)
        local cls = bot and bot.class or 1
        local ph = (bot and (bot.lvl or 1) >= 60) and 1 or 0
        return g, cls, 0, 0, ph
    end
    return 0, panel.cls or 1, panel.tab or 0, panel.var or 0, panel.ph or 0
end

local function CurrentView(panel)
    local g, cls, tab, var, ph = CurrentSpec(panel)
    return State.statWeights.views[State.SWViewKey(g, cls, tab, var, ph)]
end

local function RequestData(panel, force)
    if not State.IsConnected() then
        return
    end
    local g, cls, tab, var, ph = CurrentSpec(panel)
    local key = State.SWViewKey(g, cls, tab, var, ph)
    if not State.statWeights.loaded and not panel.requestedSummary then
        panel.requestedSummary = true
        Protocol.GetStatWeightsSummary()
    end
    if force or panel.requestedKey ~= key then
        panel.requestedKey = key
        Protocol.GetStatWeights(g, cls, tab, var, ph)
    end
end

local function SendWeight(panel, st, scaled)
    local g, cls, tab, var, ph = CurrentSpec(panel)
    Protocol.SetStatWeights(g, cls, tab, var, ph, { [st] = scaled }, nil, false, false, UI.RequestCallback())
end

local function ClearWeight(panel, st)
    local g, cls, tab, var, ph = CurrentSpec(panel)
    Protocol.SetStatWeights(g, cls, tab, var, ph, nil, { st }, false, false, UI.RequestCallback())
end

local function RowTooltip(row)
    local r = row.item and row.item.row
    if not r then
        return nil
    end
    local lines = {}
    if r.h and r.h ~= "" then
        lines[#lines + 1] = r.h
    end
    lines[#lines + 1] = " "
    lines[#lines + 1] = "Server default: " .. (r.hasd and FormatScaled(r.def) or "0.00 (unlisted)")
    if r.hasg then
        lines[#lines + 1] = "Guild spec value: " .. FormatScaled(r.gv)
    end
    if r.hasb then
        lines[#lines + 1] = "This bot's value: " .. FormatScaled(r.bv)
    end
    lines[#lines + 1] = W.COLORS.grey .. "Range: -5.00 to 20.00 (negative penalizes off-stats). Key: " .. (r.k or "") .. "|r"
    return lines
end

local function BuildListItems(view, g, changedOnly, showAll)
    local items = {}
    if not view or not view.rows then
        return items
    end
    local byGroup = {}
    for _, r in ipairs(view.rows) do
        local own = (g == 0 and r.hasg) or (g > 0 and r.hasb)
        local relevant = r.hasd or r.hasg or r.hasb or (r.eff or 0) ~= 0
        local shown = (not changedOnly or own) and (showAll or relevant)
        if shown then
            local grp = r.grp or "Other"
            byGroup[grp] = byGroup[grp] or {}
            byGroup[grp][#byGroup[grp] + 1] = r
        end
    end
    for _, grp in ipairs(Data.STAT_WEIGHT_GROUPS) do
        local list = byGroup[grp]
        if list and #list > 0 then
            items[#items + 1] = { header = grp }
            for _, r in ipairs(list) do
                items[#items + 1] = { row = r }
            end
        end
    end
    return items
end

local function CreateRow(parent, panel)
    local row = CreateFrame("Frame", nil, parent)
    row.panel = panel
    row:EnableMouse(true)
    W.SetTooltip(row, function()
        local r = row.item and row.item.row
        return r and (r.n or r.k) or nil
    end, function()
        return RowTooltip(row)
    end)

    row.header = W.Label(row, "", "GameFontNormal")
    row.header:SetPoint("LEFT", row, "LEFT", 4, -2)
    row.header:SetPoint("RIGHT", row, "RIGHT", -4, -2)

    row.label = W.Label(row, "", "GameFontHighlightSmall")
    row.label:SetPoint("LEFT", row, "LEFT", 6, 0)
    row.label:SetWidth(190)
    row.label:SetWordWrap(false)

    row.minus = W.Button(row, "-", 22, 20, function()
        local r = row.item and row.item.row
        if r then
            local nextVal = math.max(StatWeights.MIN_SCALED, (r.eff or 0) - StatWeights.STEP_SCALED)
            SendWeight(panel, r.st, nextVal)
        end
    end)
    row.minus:SetPoint("LEFT", row, "LEFT", 204, 0)

    row.edit = W.EditBox(row, 64, false, 10)
    row.edit:SetPoint("LEFT", row.minus, "RIGHT", 6, 0)
    row.edit:SetScript("OnEnterPressed", function(self)
        self:ClearFocus()
        local r = row.item and row.item.row
        if not r then
            return
        end
        local scaled = ParseWeightText(self:GetText())
        if scaled == nil then
            UI.Notify(string.format("%s takes a number from -5.00 to 20.00.", r.n or r.k), true)
            UI.RequestRefresh()
            return
        end
        SendWeight(panel, r.st, scaled)
    end)
    row.edit:SetScript("OnEscapePressed", function(self)
        self:ClearFocus()
        UI.RequestRefresh()
    end)

    row.plus = W.Button(row, "+", 22, 20, function()
        local r = row.item and row.item.row
        if r then
            local nextVal = math.min(StatWeights.MAX_SCALED, (r.eff or 0) + StatWeights.STEP_SCALED)
            SendWeight(panel, r.st, nextVal)
        end
    end)
    row.plus:SetPoint("LEFT", row.edit, "RIGHT", 4, 0)

    row.source = W.Label(row, "", "GameFontDisableSmall", "RIGHT")
    row.source:SetPoint("RIGHT", row, "RIGHT", -64, 0)
    row.source:SetWidth(58)

    row.reset = W.Button(row, "Reset", 54, 20, function()
        local r = row.item and row.item.row
        if r then
            ClearWeight(panel, r.st)
        end
    end)
    row.reset:SetPoint("RIGHT", row, "RIGHT", -4, 0)
    W.SetTooltip(row.reset, "Reset", function()
        return panel.scope() == 0 and "Back to the server's default." or "Back to the guild's spec value."
    end)

    return row
end

local function UpdateRow(row, item)
    row.item = item
    if item.header then
        row.header:SetText(item.header)
        row.header:Show()
        row.label:Hide()
        row.minus:Hide()
        row.edit:Hide()
        row.plus:Hide()
        row.source:Hide()
        row.reset:Hide()
        return
    end
    local r = item.row
    local panel = row.panel
    local g = panel.scope() or 0
    local connected = State.IsConnected()
    row.header:Hide()
    row.label:SetText(r.n or r.k or "?")
    row.label:Show()
    row.minus:Show()
    row.edit:Show()
    row.plus:Show()
    W.SetEditText(row.edit, FormatScaled(r.eff))
    W.SetEditEnabled(row.edit, connected)
    W.SetEnabled(row.minus, connected and (r.eff or 0) > StatWeights.MIN_SCALED)
    W.SetEnabled(row.plus, connected and (r.eff or 0) < StatWeights.MAX_SCALED)
    row.source:SetText(SOURCE_TEXT[r.src or "default"] or "")
    row.source:Show()
    local own = (g == 0 and r.hasg) or (g > 0 and r.hasb)
    row.reset:Show()
    W.SetEnabled(row.reset, connected and own)
end

local function SpecButton(panel, index)
    local button = panel.specButtons[index]
    if not button then
        button = W.Button(panel.sidebar, "", StatWeights.SIDEBAR_WIDTH - 4, 22, function(self)
            panel.tab = self.specTab
            panel.var = self.specVar
            RequestData(panel, true)
            UI.RequestRefresh()
        end)
        button:SetPoint("TOPLEFT", panel.sidebar, "TOPLEFT", 2, -34 - (index - 1) * 24)
        button:SetNormalFontObject(GameFontNormalSmall)
        button:SetHighlightFontObject(GameFontHighlightSmall)
        panel.specButtons[index] = button
    end
    return button
end

function UI.CreateStatWeightsPanel(parent, opts)
    opts = opts or {}
    local panel = CreateFrame("Frame", nil, parent)
    panel.scope = opts.scope or function()
        return 0
    end
    panel.cls = 1
    panel.tab = 0
    panel.var = 0
    panel.ph = 0
    panel.specButtons = {}

    panel.intro = W.Label(panel, opts.intro or "", "GameFontDisableSmall")
    panel.intro:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -4)
    panel.intro:SetPoint("RIGHT", panel, "RIGHT", -8, 0)
    panel.intro:SetHeight(24)
    panel.intro:SetJustifyV("TOP")

    local guildMode = opts.guildMode ~= false
    panel.guildMode = guildMode

    local listLeft = 6
    if guildMode then
        panel.sidebar = CreateFrame("Frame", nil, panel)
        panel.sidebar:SetPoint("TOPLEFT", panel, "TOPLEFT", 6, -32)
        panel.sidebar:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", 6, 30)
        panel.sidebar:SetWidth(StatWeights.SIDEBAR_WIDTH)

        panel.classDD = W.DropDown(panel.sidebar, StatWeights.SIDEBAR_WIDTH - 24, function()
            local items = {}
            for _, cid in ipairs(Data.CLASS_ORDER) do
                items[#items + 1] = {
                    text = Data.ClassColorCode(cid) .. Data.ClassName(cid) .. "|r",
                    value = cid,
                }
            end
            return items
        end)
        panel.classDD:SetPoint("TOPLEFT", panel.sidebar, "TOPLEFT", -14, -2)
        panel.classDD.onSelect = function(cid)
            panel.cls = cid
            local specs = Data.SPEC_PROFILES[cid]
            panel.tab = specs and specs[1] and specs[1].tab or 0
            panel.var = specs and specs[1] and specs[1].var or 0
            RequestData(panel, true)
            UI.RequestRefresh()
        end

        panel.phaseHeader = W.Label(panel.sidebar, "Phase", "GameFontNormalSmall")
        panel.phaseHeader:SetPoint("TOPLEFT", panel.sidebar, "TOPLEFT", 4, -142)

        panel.phase0 = W.Button(panel.sidebar, "Leveling (< 60)", StatWeights.SIDEBAR_WIDTH - 4, 22, function()
            panel.ph = 0
            RequestData(panel, true)
            UI.RequestRefresh()
        end)
        panel.phase0:SetPoint("TOPLEFT", panel.phaseHeader, "BOTTOMLEFT", -2, -4)
        panel.phase0:SetNormalFontObject(GameFontNormalSmall)
        panel.phase0:SetHighlightFontObject(GameFontHighlightSmall)

        panel.phase1 = W.Button(panel.sidebar, "Level 60+", StatWeights.SIDEBAR_WIDTH - 4, 22, function()
            panel.ph = 1
            RequestData(panel, true)
            UI.RequestRefresh()
        end)
        panel.phase1:SetPoint("TOPLEFT", panel.phase0, "BOTTOMLEFT", 0, -2)
        panel.phase1:SetNormalFontObject(GameFontNormalSmall)
        panel.phase1:SetHighlightFontObject(GameFontHighlightSmall)

        listLeft = StatWeights.SIDEBAR_WIDTH + 14
    end

    panel.specTitle = W.Label(panel, "", "GameFontNormal")
    panel.specTitle:SetPoint("TOPLEFT", panel, "TOPLEFT", listLeft + 4, -34)
    panel.specTitle:SetWidth(260)

    panel.changed = W.CheckBox(panel, "Changed only", function()
        UI.RequestRefresh()
    end)
    panel.changed:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -228, -30)

    panel.showAll = W.CheckBox(panel, "Show all stats", function()
        UI.RequestRefresh()
    end)
    panel.showAll:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -104, -30)

    panel.list = W.ScrollList(panel, {
        rowHeight = StatWeights.ROW_HEIGHT,
        createRow = function(p)
            return CreateRow(p, panel)
        end,
        updateRow = UpdateRow,
    })
    panel.list:SetPoint("TOPLEFT", panel, "TOPLEFT", listLeft, -56)
    panel.list:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -6, 30)

    panel.empty = W.Label(panel, "", "GameFontDisable")
    panel.empty:SetPoint("CENTER", panel.list, "CENTER", 0, 0)

    panel.count = W.Label(panel, "", "GameFontDisableSmall")
    panel.count:SetPoint("BOTTOMLEFT", panel, "BOTTOMLEFT", 8, 8)

    panel.resetAll = W.Button(panel, guildMode and "Reset all..." or "Reset bot", 104, 22, function()
        local g, cls, tab, var, ph = CurrentSpec(panel)
        if g == 0 then
            UI.Confirm("Reset every guild stat weight across all classes back to the server's defaults?", function()
                Protocol.SetStatWeights(0, cls, tab, var, ph, nil, nil, false, true, UI.RequestCallback("All guild stat weights reset."))
            end)
        else
            UI.Confirm("Reset this bot's own stat weights back to the guild's spec values?", function()
                Protocol.SetStatWeights(g, cls, tab, var, ph, nil, nil, true, false, UI.RequestCallback("Bot stat weights reset."))
            end)
        end
    end)
    panel.resetAll:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -6, 4)

    if guildMode then
        panel.resetSpec = W.Button(panel, "Reset spec", 96, 22, function()
            local _, cls, tab, var, ph = CurrentSpec(panel)
            Protocol.SetStatWeights(0, cls, tab, var, ph, nil, nil, true, false, UI.RequestCallback("Spec stat weights reset."))
        end)
        panel.resetSpec:SetPoint("RIGHT", panel.resetAll, "LEFT", -6, 0)
    end

    return panel
end

function UI.RefreshStatWeightsPanel(panel)
    if not panel then
        return
    end
    RequestData(panel, false)
    local g, cls, tab, var, ph = CurrentSpec(panel)
    local view = CurrentView(panel)
    local sw = State.statWeights

    if panel.guildMode then
        panel.classDD:SetSelected(cls, Data.ClassColorCode(cls) .. Data.ClassName(cls) .. "|r")
        local specs = Data.SPEC_PROFILES[cls] or {}
        for i, sp in ipairs(specs) do
            local btn = SpecButton(panel, i)
            btn.specTab = sp.tab
            btn.specVar = sp.var
            local n = sw.guildCounts[State.SWSpecKey(cls, sp.tab, sp.var, ph)] or 0
            local label = sp.name .. (n > 0 and (" (" .. n .. ")") or "")
            local selected = sp.tab == tab and sp.var == var
            btn:SetText(selected and (W.COLORS.white .. label .. "|r") or label)
            if selected then btn:LockHighlight() else btn:UnlockHighlight() end
            btn:Show()
        end
        for i = #specs + 1, #panel.specButtons do
            panel.specButtons[i]:Hide()
        end
        if ph == 0 then
            panel.phase0:LockHighlight()
            panel.phase1:UnlockHighlight()
        else
            panel.phase0:UnlockHighlight()
            panel.phase1:LockHighlight()
        end
    end

    local phaseLabel = ph == 1 and "Level 60+" or "Leveling (< 60)"
    local specLabel = Data.ClassColorCode(cls) .. Data.ClassName(cls) .. " — " .. Data.SpecProfileName(cls, tab, var) .. "|r  "
        .. W.COLORS.grey .. "(" .. phaseLabel .. ")|r"
    panel.specTitle:SetText(specLabel)

    local items = BuildListItems(view, g, W.IsChecked(panel.changed), W.IsChecked(panel.showAll))
    panel.list:SetItems(items)

    if not State.IsConnected() then
        panel.empty:SetText("Connect to the Guild Adventure server to configure stat weights.")
    elseif not sw.on then
        panel.empty:SetText("Custom stat weights are disabled on this server (GuildAdventure.StatWeights.Enable = 0).")
    elseif not view then
        panel.empty:SetText("Loading stat weights...")
    elseif #items == 0 then
        panel.empty:SetText(W.IsChecked(panel.changed) and "No customized weights in this view." or "No stats to display.")
    else
        panel.empty:SetText("")
    end

    local ownCount = 0
    if view and view.rows then
        for _, r in ipairs(view.rows) do
            if (g == 0 and r.hasg) or (g > 0 and r.hasb) then
                ownCount = ownCount + 1
            end
        end
    end
    local connected = State.IsConnected() and sw.on
    if g == 0 then
        local totalGuild = State.StatWeightCountForGuildTotal()
        panel.count:SetText(string.format("%d customized for this spec (%d across all specs)", ownCount, totalGuild))
        W.SetEnabled(panel.resetSpec, connected and ownCount > 0)
        W.SetEnabled(panel.resetAll, connected and totalGuild > 0)
    else
        panel.count:SetText(string.format("%d set for this bot only", ownCount))
        W.SetEnabled(panel.resetAll, connected and ownCount > 0)
    end
end

GA.On("STAT_WEIGHTS", function()
    UI.RequestRefresh()
end)
