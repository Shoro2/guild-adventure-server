-- "Prepare the guild": the guild gets ready for a raid by itself (docs/orders.md "Prepare a raid"). The window shows what the
-- group needs, what the guild storage holds of it and what is ordered; one button starts it, the same one ends it.

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local Data = GA.Data
local State = GA.State

local ENDGAME_LEVEL = 55
local RUN_CHOICES = { 1, 2, 3, 4, 5 }
local frame
local choice = { runs = 1 }

local function Choices()
    local list = {}
    for _, d in pairs(State.dungeons) do
        if d.raid or ((d.max or 0) >= ENDGAME_LEVEL and not d.lock and d.run ~= false) then
            list[#list + 1] = d
        end
    end
    table.sort(list, function(a, b)
        if (a.raid and true or false) ~= (b.raid and true or false) then
            return a.raid and true or false
        end
        return (a.n or "") < (b.n or "")
    end)
    return list
end

-- How far a need is: "ready", "ordered" (the craft orders bring the rest), "stuck" (nobody can make it) or "open".
function UI.RaidNeedState(need)
    if (need.have or 0) >= (need.want or 0) then
        return "ready"
    elseif (need.note or "") ~= "" then
        return "stuck"
    elseif (need.have or 0) + (need.ord or 0) >= (need.want or 0) then
        return "ordered"
    end
    return "open"
end

local ORDER = { stuck = 1, open = 2, ordered = 3, ready = 4 }
local COLOR = { stuck = "|cffff4040", open = "|cffffd100", ordered = "|cffffffff", ready = "|cff40ff40" }

local function CreateRow(list)
    local row = CreateFrame("Frame", nil, list)
    row:EnableMouse(true)
    row.name = W.Label(row, "", "GameFontHighlightSmall")
    row.name:SetPoint("LEFT", row, "LEFT", 4, 0)
    row.name:SetWidth(210)
    row.count = W.Label(row, "", "GameFontHighlightSmall", "RIGHT")
    row.count:SetPoint("LEFT", row.name, "RIGHT", 4, 0)
    row.count:SetWidth(80)
    row.state = W.Label(row, "", "GameFontHighlightSmall")
    row.state:SetPoint("LEFT", row.count, "RIGHT", 12, 0)
    row.state:SetPoint("RIGHT", row, "RIGHT", -4, 0)
    row:SetScript("OnEnter", function(self)
        if self.need and (self.need.e or 0) > 0 then
            GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
            GameTooltip:SetHyperlink("item:" .. self.need.e)
            if (self.need.note or "") ~= "" then
                GameTooltip:AddLine(self.need.note, 1, 0.25, 0.25, true)
            end
            GameTooltip:Show()
        end
    end)
    row:SetScript("OnLeave", function()
        GameTooltip:Hide()
    end)
    return row
end

local function UpdateRow(row, need)
    local state = UI.RaidNeedState(need)
    row.need = need
    row.name:SetText(need.n or "?")
    row.count:SetText(COLOR[state] .. (need.have or 0) .. " / " .. (need.want or 0) .. "|r")
    row.state:SetText(state == "ready" and "|cff9d9d9din the storage|r"
        or state == "stuck" and (COLOR.stuck .. need.note .. "|r")
        or (need.ord or 0) > 0 and ((need.ord or 0) .. " ordered") or "not ordered yet")
end

local function Refresh()
    if not frame or not frame:IsShown() then
        return
    end
    local prep = State.raidPrep
    if prep.on then
        choice.d, choice.runs = prep.d, prep.runs or 1
    end
    local d = choice.d and State.dungeons[choice.d]
    frame.dungeonDD:SetSelected(choice.d, d and d.n or (prep.on and prep.dn) or "Choose a raid")
    frame.runsDD:SetSelected(choice.runs, choice.runs == 1 and "1 run" or (choice.runs .. " runs"))
    frame.dungeonDD:SetEnabled(not prep.on)
    frame.runsDD:SetEnabled(not prep.on)
    frame.go:SetText(prep.on and "Stop preparing" or "Prepare the guild")
    W.SetEnabled(frame.go, State.IsConnected() and (prep.on or choice.d ~= nil))

    local needs, ready = {}, 0
    if choice.d and prep.d == choice.d then
        for _, need in ipairs(prep.items) do
            needs[#needs + 1] = need
            ready = ready + (UI.RaidNeedState(need) == "ready" and 1 or 0)
        end
    end
    table.sort(needs, function(a, b)
        local sa, sb = ORDER[UI.RaidNeedState(a)], ORDER[UI.RaidNeedState(b)]
        if sa ~= sb then
            return sa < sb
        end
        return (a.n or "") < (b.n or "")
    end)
    frame.list:SetItems(needs)
    if #needs == 0 then
        frame.status:SetText(choice.d and prep.d ~= choice.d and "Looking at what the guild needs ..."
            or choice.d and "The guild needs nothing for it." or "Choose the raid the guild shall get ready for.")
    else
        frame.status:SetText(string.format("%s%d of %d kinds are ready.", prep.on and "|cff40ff40The guild is preparing.|r  " or "",
            ready, #needs))
    end
end

local function Ask()
    if State.IsConnected() then
        GA.Protocol.GetRaidPreparation(choice.d, choice.runs)
    end
end

local function Create()
    frame = CreateFrame("Frame", "GuildAdventureRaidPrepFrame", UIParent)
    frame:SetWidth(520)
    frame:SetHeight(430)
    frame:SetPoint("CENTER", UIParent, "CENTER", 0, 40)
    frame:SetFrameStrata("DIALOG")
    frame:SetToplevel(true)
    frame:SetBackdrop(W.BACKDROP_DIALOG)
    W.DarkenBackground(frame, 0.94)
    frame:EnableMouse(true)
    frame:SetMovable(true)
    frame:RegisterForDrag("LeftButton")
    frame:SetScript("OnDragStart", function(self)
        self:StartMoving()
    end)
    frame:SetScript("OnDragStop", function(self)
        self:StopMovingOrSizing()
        self:Raise()
    end)
    tinsert(UISpecialFrames, "GuildAdventureRaidPrepFrame")

    local title = W.Label(frame, "Prepare the guild for a raid", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", frame, "TOPLEFT", 18, -16)
    local close = CreateFrame("Button", nil, frame, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", frame, "TOPRIGHT", -6, -6)

    frame.dungeonDD = W.DropDown(frame, 210, function()
        local items = {}
        for _, d in ipairs(Choices()) do
            items[#items + 1] = { text = d.n or "?", value = d.id }
        end
        return items
    end)
    frame.dungeonDD:SetPoint("TOPLEFT", frame, "TOPLEFT", 2, -40)
    frame.dungeonDD.onSelect = function(value)
        choice.d = value
        Ask()
        Refresh()
    end
    frame.runsDD = W.DropDown(frame, 70, function()
        local items = {}
        for _, n in ipairs(RUN_CHOICES) do
            items[#items + 1] = { text = n == 1 and "1 run" or (n .. " runs"), value = n }
        end
        return items
    end)
    frame.runsDD:SetPoint("LEFT", frame.dungeonDD, "RIGHT", -24, 0)
    frame.runsDD.onSelect = function(value)
        choice.runs = value
        Ask()
        Refresh()
    end
    frame.go = W.Button(frame, "Prepare the guild", 130, 22, function()
        if State.raidPrep.on then
            GA.Protocol.StopRaidPreparation(UI.RequestCallback("The guild stops preparing."))
        elseif choice.d then
            GA.Protocol.StartRaidPreparation(choice.d, choice.runs, UI.RequestCallback("The guild prepares now."))
        end
    end)
    frame.go:SetPoint("LEFT", frame.runsDD, "RIGHT", -10, 2)

    frame.help = W.Label(frame, "The bots gather, buy and craft what is missing: elixirs, potions, scrolls, stones, oils and the materials "
        .. "for enchantments. Hunters stock up on ammunition.", "GameFontDisableSmall")
    frame.help:SetPoint("TOPLEFT", frame, "TOPLEFT", 20, -74)
    frame.help:SetWidth(480) -- (a width and no second anchor: with one the text stays on one line and is cut)
    frame.help:SetJustifyV("TOP")
    frame.status = W.Label(frame, "", "GameFontHighlightSmall")
    frame.status:SetPoint("TOPLEFT", frame, "TOPLEFT", 20, -106)
    frame.status:SetPoint("RIGHT", frame, "RIGHT", -20, 0)

    local panel = W.Panel(frame)
    panel:SetPoint("TOPLEFT", frame, "TOPLEFT", 14, -124)
    panel:SetPoint("BOTTOMRIGHT", frame, "BOTTOMRIGHT", -14, 16)
    frame.list = W.ScrollList(panel, { rowHeight = 18, createRow = CreateRow, updateRow = UpdateRow })
    frame.list:SetPoint("TOPLEFT", panel, "TOPLEFT", 6, -6)
    frame.list:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -6, 6)
    frame:Hide()
end

-- d: the dungeon to look at (optional; a preparation that is going comes first).
function UI.ShowRaidPreparation(d)
    if not frame then
        Create()
    end
    if d and not State.raidPrep.on then
        choice.d = d
    end
    if not State.dungeonsLoaded and State.IsConnected() then
        GA.Protocol.Get("dungeons")
    end
    frame:Show()
    frame:Raise()
    Ask()
    Refresh()
end

-- For tests.
UI.raidPreparation = {
    choice = choice,
    GetFrame = function()
        return frame
    end,
}

GA.On("RAID_PREP", Refresh)
GA.On("DUNGEONS", Refresh)
