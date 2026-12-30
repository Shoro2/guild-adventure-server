-- Dungeons (the dungeon run window), Map (locked until its unlock; content arrives in M9) and Settings.

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local Data = GA.Data
local State = GA.State

-------------------------------------------------------------------------------
-- Locked / upcoming feature pages
-------------------------------------------------------------------------------

local function FeaturePage(feature, title, detail)
    local function Create(parent)
        local f = CreateFrame("Frame", nil, parent)
        f.lock = W.LockedOverlay(f)
        return f
    end
    local function Refresh(f)
        if State.HasFeature(feature) then
            f.lock:SetLock(title, "Unlocked - this screen arrives in a later milestone.", detail)
        else
            f.lock:SetLock(title, State.FeatureRequirement(feature), detail)
        end
    end
    return { create = Create, refresh = Refresh }
end

-------------------------------------------------------------------------------
-- Dungeons: the dungeon run window (docs/orders.md "The dungeon run window"). Three steps: the dungeon, the bots of
-- the group, how often and go; beside them the runs that are going. The page key stays "groups".
-------------------------------------------------------------------------------

local RUN_CHOICES = { 1, 2, 3, 5, 10, 0 } -- 0 = until it is stopped
local ROLE_TEXT = { tank = "|cff6fa8ffTank|r", heal = "|cff40ff40Healer|r", dps = "|cffd0d0d0Damage|r" }
local ENDLESS = 255

-- itemsOff: the kinds of items of the guild storage the leader took out (by entry): every other kind a run can use
-- is used, each bot what fits it (it stays for the next runs of the session); rules: the fight rules the leader
-- changed (nil: the server's).
local wizard = {
    step = 1, dungeon = nil, picked = {}, runs = 1, itemsOff = {}, rules = {},
    pendingDungeonId = nil, pendingFarmItem = nil, pendingFarmItemName = nil,
    farmItem = nil, farmItemName = nil,
}
local KIND_TEXT = { [1] = "elixir", [2] = "scroll", [3] = "for a weapon", [4] = "scope" }
local LEAD_CHOICES = { 0, 2, 4, 6, 8 }
local EMERGENCY_CHOICES = { 30, 40, 50, 60, 70 }
local PACK_CHOICES = { 0, 2, 3, 4, 5 } -- 0 = no careful pulls
-- How much the group fights on its way (the owner, 2026-11-19): 0 the bosses, 1 the rooms, 2 the rooms in big pulls.
local MODE_TEXT = {
    [0] = "Bosses: only what is in the way",
    [1] = "Clear: every room on the way",
    [2] = "Clear in big pulls",
    [3] = "Tribute run: the guards live",
}
-- The modes the dropdown offers: the tribute run only for Dire Maul North (the owner, 2026-11-21).
local TRIBUTE_DUNGEON = 38
local MODE_CHOICES = { 0, 1, 2 }
local GATHER_YARDS = { 15, 20, 25, 30, 40 }
local GATHER_COUNT = { 4, 6, 8, 10, 12 }

-- The fight rule that counts: what the leader chose, else the server's value.
local function Rule(key, fallback)
    local value = wizard.rules[key]
    if value == nil then
        value = State.dungeonPrep.rules[key]
    end
    if value == nil then
        value = fallback
    end
    return value
end

local function RunOptions()
    local out = {}
    for e in pairs(wizard.itemsOff) do
        out[#out + 1] = e
    end
    table.sort(out)
    local options = { noitems = out }
    if next(wizard.rules) then
        options.tl, options.em = Rule("tl", 4), Rule("em", 50)
        options.cp, options.cpon, options.ff = Rule("cp", 3), Rule("cpon", true), Rule("ff", true)
        -- The mode, and a big pull's yards and creatures.
        options.md, options.gr, options.gc = Rule("md", 0), Rule("gr", 25), Rule("gc", 6)
    end
    if (wizard.farmItem or 0) > 0 then
        options.fi = wizard.farmItem
    end
    return options
end

local function RunsText(n)
    return n == 0 and "Until I stop it" or (n == 1 and "1 run" or (n .. " runs"))
end

local function DungeonList()
    local list = {}
    for _, d in pairs(State.dungeons) do
        list[#list + 1] = d
    end
    -- The guild's order of the dungeons first (ord, from the server), then what cannot be run yet, by level; the raids
    -- after every dungeon (no order: the guild leader sends a raid when he wants, docs/orders.md "Raid runs").
    table.sort(list, function(a, b)
        local oa = a.raid and 2000 or ((a.ord or 0) > 0 and a.ord or 1000)
        local ob = b.raid and 2000 or ((b.ord or 0) > 0 and b.ord or 1000)
        if oa ~= ob then
            return oa < ob
        end
        if (a.min or 0) ~= (b.min or 0) then
            return (a.min or 0) < (b.min or 0)
        end
        return (a.id or 0) < (b.id or 0)
    end)
    return list
end

-- The guild leader's own character as a row of the group step: it can come along on a run, played by hand or by
-- the AI (Watch); it never leads the group (docs/orders.md "The guild leader in a dungeon run").
local function OwnRow()
    local l = State.leader
    if not l or not l.g then
        return nil
    end
    return { g = l.g, n = l.n, class = l.class, lvl = l.lvl, s = l.s, own = true }
end

-- Why a bot cannot be picked for a group right now (nil: it can).
local function BotBlocked(bot)
    if bot.own then
        if bot.s == "offline" then
            return "offline"
        elseif State.BotDungeonRun(bot.g) then
            return "on a run"
        end
        return nil
    end
    if bot.s == "benched" then
        return "benched"
    elseif bot.s == "offline" then
        return "offline"
    elseif bot.s == "controlled" then
        return "you play it"
    elseif State.BotDungeonRun(bot.g) then
        return "on a run"
    elseif not bot.gl then
        return "not in the world"
    end
end

local function PickedBots()
    local list = {}
    for _, bot in ipairs(State.SortedBots("lvl", true)) do
        if wizard.picked[bot.g] then
            list[#list + 1] = bot
        end
    end
    local own = OwnRow()
    if own and wizard.picked[own.g] then
        list[#list + 1] = own
    end
    return list
end

-- Who can be clicked in the group step: the leader's own character first, then the bots.
local function GroupCandidates()
    local list = {}
    local own = OwnRow()
    if own then
        list[1] = own
    end
    for _, bot in ipairs(State.SortedBots("lvl", true)) do
        list[#list + 1] = bot
    end
    return list
end
UI.DungeonGroupCandidates = GroupCandidates

-- The raid's "Whole guild": every candidate that can be picked now, in the list's order (the leader's own character
-- first, then the bots by level), up to the raid's size. Returns how many are picked afterwards.
function UI.PickWholeGuild()
    local dungeon = wizard.dungeon
    if not dungeon or not dungeon.raid then
        return 0
    end
    local size = dungeon.size or 40
    local count = 0
    for g in pairs(wizard.picked) do
        count = count + 1
    end
    for _, bot in ipairs(GroupCandidates()) do
        if count >= size then
            break
        end
        if not wizard.picked[bot.g] and not BotBlocked(bot) then
            wizard.picked[bot.g] = true
            count = count + 1
        end
    end
    UI.RequestRefresh()
    return count
end

local function GroupSummary(dungeon)
    local tanks, heals, damage, low = {}, {}, 0, {}
    local picked = PickedBots()
    for _, bot in ipairs(picked) do
        local role = State.BotGroupRole(bot)
        if role == "tank" then
            tanks[#tanks + 1] = bot.n
        elseif role == "heal" then
            heals[#heals + 1] = bot.n
        else
            damage = damage + 1
        end
        local pct = dungeon and not bot.own and State.BotDungeonReadiness(bot, dungeon.id)
        if pct and pct < 50 then
            low[#low + 1] = bot.n .. " " .. pct .. "%"
        end
    end
    -- (A raid's group is big: the tanks and healers by their number, not their names.)
    local function Names(list, one, many)
        if #list == 0 then
            return "|cffff8040no " .. one .. "|r"
        end
        if #picked > 5 then
            return #list .. " " .. (#list == 1 and one or many)
        end
        return one .. " " .. table.concat(list, ", ")
    end
    local text = string.format("%d of %d: %s, %s, %d damage", #picked, dungeon and dungeon.size or 5,
        Names(tanks, "tank", "tanks"), Names(heals, "healer", "healers"), damage)
    if #low > 0 then
        text = text .. "  |cffff4040not ready: " .. table.concat(low, ", ") .. "|r"
    end
    return text, #picked, #low
end

local function StartRun()
    local d = wizard.dungeon
    local picked = PickedBots()
    if not d or #picked == 0 then
        return
    end
    local guids = {}
    for i, bot in ipairs(picked) do
        guids[i] = bot.g
    end
    local msg = (wizard.farmItem or 0) > 0
        and ("The group goes into " .. (d.n or "the dungeon") .. " to farm " .. (wizard.farmItemName or ("item #" .. wizard.farmItem)) .. ".")
        or ("The group goes into " .. (d.n or "the dungeon") .. ".")
    GA.Protocol.StartDungeon(d.id, guids, wizard.runs, nil, UI.RequestCallback(msg, function(ok)
            if ok then
                wizard.step, wizard.picked = 1, {}
                wizard.farmItem, wizard.farmItemName = nil, nil
                UI.RequestRefresh()
            end
        end), RunOptions())
end

local function CreateDungeonRow(list)
    local row = CreateFrame("Button", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.name = W.Label(row, "", "GameFontNormal")
    row.name:SetPoint("LEFT", row, "LEFT", 6, 0)
    row.name:SetWidth(190)
    row.level = W.Label(row, "", "GameFontHighlightSmall")
    row.level:SetPoint("LEFT", row.name, "RIGHT", 4, 0)
    row.level:SetWidth(70)
    row.info = W.Label(row, "", "GameFontHighlightSmall")
    row.info:SetPoint("LEFT", row.level, "RIGHT", 4, 0)
    row.info:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row:SetScript("OnClick", function(self)
        local d = self.dungeon
        wizard.pendingDungeonId = nil
        wizard.pendingFarmItem = nil
        wizard.pendingFarmItemName = nil
        wizard.farmItem = nil
        wizard.farmItemName = nil
        if d and d.run ~= false and not d.lock then
            wizard.dungeon, wizard.step = d, 2
            UI.RequestRefresh()
        elseif d and d.lock then
            UI.Notify((d.n or "That dungeon") .. " is not open yet: finish " .. ((d.need or "") ~= "" and d.need or "the one before it")
                .. " first.", true)
        end
    end)
    return row
end

local function UpdateDungeonRow(row, d)
    row.dungeon = d
    local ready = 0
    for _, bot in pairs(State.bots) do
        local pct = State.BotDungeonReadiness(bot, d.id)
        if pct and pct >= 50 and not BotBlocked(bot) then
            ready = ready + 1
        end
    end
    local can = d.run ~= false and not d.lock
    row.shade:SetVertexColor(1, 1, 1, wizard.dungeon == d and 0.12 or 0.03)
    row.name:SetText((can and "|cffffd100" or "|cff808080") .. (d.n or "?") .. "|r")
    row.level:SetText(string.format("%d-%d", d.min or 0, d.max or 0))
    if d.run == false then
        row.info:SetText("|cff808080cannot be run yet|r")
    elseif d.lock then
        row.info:SetText("|cffff8040locked:|r |cff808080finish " .. ((d.need or "") ~= "" and d.need or "the one before it") .. " first|r")
    else
        row.info:SetText(string.format("%d of your bots ready%s", ready,
            (d.fin or 0) > 0 and string.format("  |cff40ff40finished %dx|r", d.fin) or "  |cff9d9d9dnot finished yet|r"))
    end
end

local function CreateBotRow(list)
    local row = CreateFrame("Button", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.mark = W.Label(row, "", "GameFontNormal")
    row.mark:SetPoint("LEFT", row, "LEFT", 6, 0)
    row.mark:SetWidth(18)
    row.icon = W.ClassIcon(row, 16)
    row.icon:SetPoint("LEFT", row.mark, "RIGHT", 2, 0)
    row.name = W.Label(row, "", "GameFontNormal")
    row.name:SetPoint("LEFT", row.icon, "RIGHT", 6, 0)
    row.name:SetWidth(120)
    row.level = W.Label(row, "", "GameFontHighlightSmall")
    row.level:SetPoint("LEFT", row.name, "RIGHT", 2, 0)
    row.level:SetWidth(30)
    row.role = W.Label(row, "", "GameFontHighlightSmall")
    row.role:SetPoint("LEFT", row.level, "RIGHT", 2, 0)
    row.role:SetWidth(60)
    row.info = W.Label(row, "", "GameFontHighlightSmall")
    row.info:SetPoint("LEFT", row.role, "RIGHT", 2, 0)
    row.info:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row:SetScript("OnClick", function(self)
        local bot = self.bot
        if not bot then
            return
        end
        if wizard.picked[bot.g] then
            wizard.picked[bot.g] = nil
        elseif not BotBlocked(bot) then
            local _, count = GroupSummary(wizard.dungeon)
            if count < (wizard.dungeon and wizard.dungeon.size or 5) then
                wizard.picked[bot.g] = true
            else
                UI.Notify("The group is full.", true)
            end
        end
        UI.RequestRefresh()
    end)
    return row
end

local function UpdateBotRow(row, bot)
    row.bot = bot
    local picked = wizard.picked[bot.g]
    local blocked = BotBlocked(bot)
    local d = wizard.dungeon
    row.shade:SetVertexColor(1, 1, 1, picked and 0.14 or 0.03)
    row.mark:SetText(picked and "|cff40ff40X|r" or "")
    row.icon:SetClass(bot.class)
    row.name:SetText((blocked and "|cff808080" or Data.ClassColorCode(bot.class)) .. (bot.n or "?") .. "|r"
        .. (bot.own and " |cffffd100(you)|r" or ""))
    row.level:SetText(tostring(bot.lvl or 0))
    row.role:SetText(ROLE_TEXT[State.BotGroupRole(bot)] or ROLE_TEXT.dps)
    if blocked then
        row.info:SetText("|cff808080" .. blocked .. "|r")
    elseif bot.own then
        row.info:SetText("|cff40ff40your own character|r: play it yourself or let it play (Watch)")
    else
        local pct = d and State.BotDungeonReadiness(bot, d.id)
        local inSet = d and State.BotRoleReadiness(bot, d.id)
        local text = pct and ((pct >= 50 and "|cff40ff40" or "|cffff4040") .. pct .. "% ready|r") or "|cff808080out of its reach|r"
        if inSet then
            text = text .. string.format(" |cff9d9d9d(in its dungeon set %d%%)|r", inSet)
        end
        row.info:SetText(text)
    end
end

local function CreateItemRow(list)
    local row = CreateFrame("Button", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.mark = W.Label(row, "", "GameFontNormal")
    row.mark:SetPoint("LEFT", row, "LEFT", 6, 0)
    row.mark:SetWidth(18)
    row.name = W.Label(row, "", "GameFontHighlightSmall")
    row.name:SetPoint("LEFT", row.mark, "RIGHT", 2, 0)
    row.name:SetWidth(210)
    row.info = W.Label(row, "", "GameFontHighlightSmall")
    row.info:SetPoint("LEFT", row.name, "RIGHT", 4, 0)
    row.info:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row:SetScript("OnClick", function(self)
        local item = self.item
        if item then
            wizard.itemsOff[item.e] = (not wizard.itemsOff[item.e]) or nil
            UI.RequestRefresh()
        end
    end)
    W.SetTooltip(row, function(self)
        return self.item and self.item.n or nil
    end, function(self)
        return { "The group uses this out of the guild storage. Click to take it out (and to put it back).",
            "Each bot uses only what fits it best: one battle and one guardian elixir, one scroll,",
            "what its weapons take; once at the start of a run and once after a wipe." }
    end)
    return row
end

local function UpdateItemRow(row, item)
    row.item = item
    local on = not wizard.itemsOff[item.e]
    row.shade:SetVertexColor(1, 1, 1, on and 0.14 or 0.03)
    row.mark:SetText(on and "|cff40ff40X|r" or "")
    row.name:SetText((on and "|cffffffff" or "|cffb0b0b0") .. (item.n or "?") .. "|r")
    row.info:SetText(string.format("%d in the storage, %s%s", item.amt or 0, KIND_TEXT[item.k] or "?",
        (item.lvl or 0) > 1 and (", from level " .. item.lvl) or ""))
end

-- One line of the preparation step's talents: a bot of the group and what it goes as.
local function CreateTalentLine(parent, index)
    local line = CreateFrame("Frame", nil, parent)
    line:SetHeight(24)
    line.name = W.Label(line, "", "GameFontNormalSmall")
    line.name:SetPoint("LEFT", line, "LEFT", 4, 0)
    line.name:SetWidth(110)
    line.dd = W.DropDown(line, 250, function()
        local items = {}
        for i, choice in ipairs(line.bot and not line.bot.own and UI.RunTalentChoices(line.bot) or {}) do
            items[i] = { text = choice.text, value = i, choice = choice }
        end
        return items
    end)
    line.dd:SetPoint("LEFT", line.name, "RIGHT", -10, -2)
    line.dd.onSelect = function(_, item)
        local bot, choice = line.bot, item and item.choice
        if bot and choice and not bot.own then
            GA.Protocol.SetRole(bot.g, choice.role, choice.t, UI.RequestCallback(
                (bot.n or "The bot") .. " goes " .. (choice.role == "none" and "as it levels" or ("as " .. choice.text)) .. "."))
        end
    end
    return line
end

local function TalentText(bot)
    if bot.own then
        return "As you play it (your own character)"
    end
    if not bot.dr or bot.dr == "none" or bot.dr == "" then
        return "As it levels"
    end
    return (bot.dr == "tank" and "Tank" or "Healer") .. ((bot.drn and bot.drn ~= "") and (": " .. bot.drn) or "")
end

local historyView = {
    mode = "active",       -- "active" | "history"
    filter = "all",        -- "all" | "dungeon" | "raid"
    subtab = "loot",       -- "loot" | "bosses" | "deaths"
    lootFilter = "all",    -- "all" | "won" | "storage" | "uncommon"
    selectedId = nil,
    requestedId = nil,
    askHistory = false,
}

local QUALITY_HEX = {
    [0] = "|cff9d9d9d",
    [1] = "|cffffffff",
    [2] = "|cff1eff00",
    [3] = "|cff0070dd",
    [4] = "|cffa335ee",
    [5] = "|cffff8000",
}

local function ItemQualityHex(q)
    local c = ITEM_QUALITY_COLORS and ITEM_QUALITY_COLORS[q or 1]
    if c and c.hex then
        return c.hex
    end
    return QUALITY_HEX[q or 1] or "|cffffffff"
end

local function FormatRunDuration(sec)
    sec = math.max(0, math.floor(tonumber(sec) or 0))
    local h = math.floor(sec / 3600)
    local m = math.floor((sec % 3600) / 60)
    local s = sec % 60
    if h > 0 then
        return string.format("%dh %02dm", h, m)
    elseif m > 0 then
        return string.format("%dm %02ds", m, s)
    end
    return string.format("%ds", s)
end

local function FormatClockOffset(sec)
    sec = math.max(0, math.floor(tonumber(sec) or 0))
    local h = math.floor(sec / 3600)
    local m = math.floor((sec % 3600) / 60)
    local s = sec % 60
    if h > 0 then
        return string.format("%d:%02d:%02d", h, m, s)
    end
    return string.format("%02d:%02d", m, s)
end

local function FormatRunStamp(unixTs)
    unixTs = tonumber(unixTs) or 0
    if unixTs <= 0 then
        return ""
    end
    if date then
        local today = date("%Y-%m-%d")
        local day = date("%Y-%m-%d", unixTs)
        if day == today then
            return "Today " .. date("%H:%M", unixTs)
        end
        return date("%Y-%m-%d %H:%M", unixTs)
    end
    return Data.FormatAgo(math.max(0, time() - unixTs))
end

local function OutcomeBadge(out)
    if out == 0 then
        return "|cff40ff40[LIVE]|r"
    elseif out == 1 then
        return "|cff40ff40Clear|r"
    elseif out == 2 then
        return "|cffff4040Wiped|r"
    elseif out == 3 then
        return "|cff9d9d9dStopped|r"
    elseif out == 5 then
        return "|cffffd100Partial|r"
    end
    return "|cffff8040Failed|r"
end

local ROLL_LABEL = { [1] = "Need", [2] = "Greed", [3] = "DE" }
local ROLE_SHORT = { [1] = "|cff6fa8ffTank|r", [2] = "|cff40ff40Healer|r", [0] = "|cffd0d0d0DPS|r" }

local function ParseRosterLines(ros)
    local lines = {}
    if not ros or ros == "" then
        return lines
    end
    for token in string.gmatch(ros, "[^,]+") do
        local name, cls, role = string.match(token, "^([^:]+):(%d+):(%d+)$")
        if name then
            local c = tonumber(cls) or 0
            local r = tonumber(role) or 0
            lines[#lines + 1] = Data.ClassColorCode(c) .. name .. "|r  " .. (ROLE_SHORT[r] or ROLE_SHORT[0])
        end
    end
    return lines
end

local function CreateRunRow(list)
    local row = CreateFrame("Frame", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.shade:SetVertexColor(1, 1, 1, 0.04)
    row.stop = W.Button(row, "Stop", 48, 20, function(self)
        local run = self:GetParent().run
        if run then
            UI.Confirm("End the run in " .. (run.dn or "the dungeon") .. " now? The group leaves it at once.", function()
                GA.Protocol.StopDungeon(run.g, true, UI.RequestCallback("The run ends."))
            end)
        end
    end)
    row.stop:SetPoint("TOPRIGHT", row, "TOPRIGHT", -4, -4)
    row.last = W.Button(row, "Last run", 64, 20, function(self)
        local run = self:GetParent().run
        if run then
            GA.Protocol.StopDungeon(run.g, false, UI.RequestCallback("The run that is going is the last."))
        end
    end)
    row.last:SetPoint("RIGHT", row.stop, "LEFT", -3, 0)
    row.log = W.Button(row, "Log", 38, 20, function(self)
        local run = self:GetParent().run
        if run then
            UI.OpenDungeonHistory(run.rid or 0)
        end
    end)
    row.log:SetPoint("RIGHT", row.last, "LEFT", -3, 0)
    W.SetTooltip(row.log, "Run loot & stats", "Opens the live loot, boss timeline, gold and death log for this run.")
    row.watch = W.Button(row, "Watch tank", 86, 20, function(self)
        UI.WatchRunTank(self:GetParent().run)
    end)
    row.watch:SetPoint("RIGHT", row.log, "LEFT", -3, 0)
    W.SetTooltip(row.watch, "Watch the raid tank", "Switch to the tank with the AI playing. In combat, click again to cancel the queued switch.")
    row.title = W.Label(row, "", "GameFontNormal")
    row.title:SetPoint("TOPLEFT", row, "TOPLEFT", 6, -5)
    row.title:SetPoint("RIGHT", row.log, "LEFT", -4, 0)
    row.detail = W.Label(row, "", "GameFontHighlightSmall")
    row.detail:SetPoint("TOPLEFT", row, "TOPLEFT", 6, -27) -- below the buttons, which reach down to -24
    row.detail:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row.detail:SetJustifyV("TOP")
    return row
end

local function UpdateRunRow(row, run)
    row.run = run
    local leader = State.GetBot(run.g)
    local raid = State.IsRaidRun(run)
    row.title:ClearAllPoints()
    row.title:SetPoint("TOPLEFT", row, "TOPLEFT", 6, -5)
    row.title:SetPoint("RIGHT", raid and row.watch or row.log, "LEFT", -4, 0)
    if raid then
        local pending = UI.PendingSwap()
        row.watch:SetText(pending and pending.kind == "tank" and pending.guid == run.g and "Cancel" or "Watch tank")
        W.SetEnabled(row.watch, leader and run.ph ~= 0 and State.IsConnected() and not State.control.busy)
        row.watch:Show()
    else
        row.watch:Hide()
    end
    local isFarm = (run.fi or 0) > 0
    if isFarm then
        local farmName = (run.fin and run.fin ~= "") and run.fin or ("Item #" .. run.fi)
        row.title:SetText(string.format("|cffffd100%s|r |cff40ff40[Farm: %s]|r  %s +%d",
            run.dn or "?", farmName, leader and leader.n or "?", #(run.m or {})))
    else
        row.title:SetText(string.format("|cffffd100%s|r  %s +%d", run.dn or "?", leader and leader.n or "?", #(run.m or {})))
    end
    local where
    if run.ph == 2 then
        if isFarm and (run.ft or 0) > 0 then
            where = string.format("inside, %d of %d targets%s", run.fd or 0, run.ft or 0,
                (run.nb and run.nb ~= "") and (", next " .. run.nb) or "")
        else
            where = string.format("inside, %d of %d bosses%s", run.b or 0, run.of or 0,
                (run.nb and run.nb ~= "") and (", next " .. run.nb) or "")
        end
    elseif run.ph == 1 then
        where = "getting ready"
    else
        where = "not started (its leader is not in the world)"
    end
    local runs
    if (run.left or 1) >= ENDLESS then
        runs = string.format("run %d, until you stop it", (run.done or 0) + 1)
    else
        runs = string.format("run %d of %d", (run.done or 0) + 1, (run.done or 0) + (run.left or 1))
    end
    row.detail:SetText(string.format("%s; %s%s%s", where, runs, (run.w or 0) > 0 and (", " .. run.w .. " wipe") or "",
        (run.min or 0) > 0 and (", " .. run.min .. " min") or ""))
    row.log:ClearAllPoints()
    if (run.left or 1) > 1 then
        row.last:Show()
        row.log:SetPoint("RIGHT", row.last, "LEFT", -3, 0)
    else
        row.last:Hide()
        row.log:SetPoint("RIGHT", row.stop, "LEFT", -3, 0)
    end
end

local function CreateHistoryRunRow(list)
    local row = CreateFrame("Button", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.outcome = W.Label(row, "", "GameFontHighlightSmall", "RIGHT")
    row.outcome:SetPoint("TOPRIGHT", row, "TOPRIGHT", -6, -5)
    row.outcome:SetWidth(54)
    row.name = W.Label(row, "", "GameFontNormal")
    row.name:SetPoint("TOPLEFT", row, "TOPLEFT", 6, -4)
    row.name:SetPoint("RIGHT", row.outcome, "LEFT", -4, 0)
    row.meta = W.Label(row, "", "GameFontHighlightSmall")
    row.meta:SetPoint("TOPLEFT", row.name, "BOTTOMLEFT", 0, -2)
    row.meta:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row.sub = W.Label(row, "", "GameFontDisableSmall")
    row.sub:SetPoint("TOPLEFT", row.meta, "BOTTOMLEFT", 0, -1)
    row.sub:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row:SetScript("OnClick", function(self)
        if self.entry and self.entry.id then
            historyView.selectedId = self.entry.id
            historyView.requestedId = self.entry.id
            GA.Protocol.GetDungeonRunDetail(self.entry.id)
            UI.RequestRefresh()
        end
    end)
    return row
end

local function UpdateHistoryRunRow(row, s)
    row.entry = s
    local selected = historyView.selectedId == s.id
    if selected then
        row.shade:SetVertexColor(1, 0.82, 0, 0.16)
    elseif s.out == 0 then
        row.shade:SetVertexColor(0.25, 1, 0.25, 0.08)
    else
        row.shade:SetVertexColor(1, 1, 1, 0.03)
    end
    local nameColor = s.raid and "|cffc080ff" or "|cffffd100"
    row.name:SetText(nameColor .. (s.dn or "?") .. "|r")
    row.outcome:SetText(OutcomeBadge(s.out or 0))
    local wipesStr = (s.wt or 0) > 0 and string.format(" | |cffff6060%dW|r", s.wt) or ""
    row.meta:SetText(string.format("%s | %d/%d B%s | %d loot",
        FormatRunDuration(s.dur), s.bk or 0, s.bt or 0, wipesStr, s.lc or 0))
    row.sub:SetText(string.format("%s  |  %s", FormatRunStamp(s.st), Data.FormatMoney(s.gc or 0)))
end

local function CreateHistoryLootRow(list)
    local row = CreateFrame("Button", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.time = W.Label(row, "", "GameFontDisableSmall")
    row.time:SetPoint("LEFT", row, "LEFT", 4, 0)
    row.time:SetWidth(38)
    row.source = W.Label(row, "", "GameFontDisableSmall", "RIGHT")
    row.source:SetPoint("RIGHT", row, "RIGHT", -4, 0)
    row.source:SetWidth(88)
    row.dest = W.Label(row, "", "GameFontHighlightSmall", "LEFT")
    row.dest:SetPoint("RIGHT", row.source, "LEFT", -6, 0)
    row.dest:SetWidth(134)
    row.item = W.Label(row, "", "GameFontHighlightSmall")
    row.item:SetPoint("LEFT", row.time, "RIGHT", 4, 0)
    row.item:SetPoint("RIGHT", row.dest, "LEFT", -6, 0)
    row:SetScript("OnEnter", function(self)
        local l = self.loot
        if not l or not GameTooltip then
            return
        end
        GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
        if (l.e or 0) > 0 and GameTooltip.SetHyperlink then
            GameTooltip:SetHyperlink("item:" .. l.e .. ":0:0:0:0:0:0:0")
        else
            GameTooltip:SetText(ItemQualityHex(l.q) .. (l.n or "?") .. "|r")
        end
        GameTooltip:AddLine(" ")
        local who = (l.wn and l.wn ~= "") and (Data.ClassColorCode(l.wc or 0) .. l.wn .. "|r") or "Unknown"
        if l.dp == 1 then
            GameTooltip:AddLine("Destination: |cff88aaffGuild Storage|r (looted by " .. who .. ")", 0.9, 0.9, 0.9)
        elseif l.dp == 2 then
            GameTooltip:AddLine("Destination: |cffc080ffDisenchanted|r (by " .. who .. ")", 0.9, 0.9, 0.9)
        elseif l.dp == 3 then
            GameTooltip:AddLine("Destination: |cffffd100Sold to vendor|r (by " .. who .. ")", 0.9, 0.9, 0.9)
        elseif l.dp == 4 then
            GameTooltip:AddLine("Destination: |cff9d9d9dDeleted|r", 0.9, 0.9, 0.9)
        else
            local roll = ROLL_LABEL[l.rt or 0]
            GameTooltip:AddLine("Won by: " .. who .. (roll and (" (" .. roll .. ")") or ""), 0.9, 0.9, 0.9)
        end
        if l.src and l.src ~= "" then
            GameTooltip:AddLine("Source: " .. l.src, 0.7, 0.7, 0.7)
        end
        GameTooltip:AddLine("Run time: " .. FormatClockOffset(l.t or 0), 0.7, 0.7, 0.7)
        GameTooltip:Show()
    end)
    row:SetScript("OnLeave", function()
        if GameTooltip then
            GameTooltip:Hide()
        end
    end)
    row:SetScript("OnClick", function(self)
        local l = self.loot
        if l and (l.e or 0) > 0 and IsShiftKeyDown and IsShiftKeyDown() and GetItemInfo and ChatEdit_InsertLink then
            local _, link = GetItemInfo(l.e)
            if link then
                ChatEdit_InsertLink(link)
            end
        end
    end)
    return row
end

local function UpdateHistoryLootRow(row, l)
    row.loot = l
    row.shade:SetVertexColor(1, 1, 1, (l.q or 1) >= 4 and 0.08 or ((l.q or 1) == 3 and 0.05 or 0.025))
    row.time:SetText(FormatClockOffset(l.t or 0))
    local qty = (l.c or 1) > 1 and (" x" .. l.c) or ""
    row.item:SetText(ItemQualityHex(l.q) .. (l.n or ("Item #" .. (l.e or 0))) .. "|r" .. qty)
    local who = (l.wn and l.wn ~= "") and (Data.ClassColorCode(l.wc or 0) .. l.wn .. "|r") or "?"
    if l.dp == 1 then
        row.dest:SetText("|cff88aaffStorage|r |cff808080(" .. (l.wn or "?") .. ")|r")
    elseif l.dp == 2 then
        row.dest:SetText("|cffc080ffDisenchant|r")
    elseif l.dp == 3 then
        row.dest:SetText("|cffffd100Sold|r")
    elseif l.dp == 4 then
        row.dest:SetText("|cff808080Deleted|r")
    else
        local roll = ROLL_LABEL[l.rt or 0]
        row.dest:SetText(who .. (roll and (" |cff9d9d9d(" .. roll .. ")|r") or ""))
    end
    row.source:SetText(l.src or "")
end

local function CreateHistoryBossRow(list)
    local row = CreateFrame("Frame", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.shade:SetVertexColor(1, 1, 1, 0.03)
    row.ord = W.Label(row, "", "GameFontDisableSmall")
    row.ord:SetPoint("LEFT", row, "LEFT", 4, 0)
    row.ord:SetWidth(22)
    row.wipes = W.Label(row, "", "GameFontHighlightSmall", "RIGHT")
    row.wipes:SetPoint("RIGHT", row, "RIGHT", -6, 0)
    row.wipes:SetWidth(64)
    row.split = W.Label(row, "", "GameFontHighlightSmall", "RIGHT")
    row.split:SetPoint("RIGHT", row.wipes, "LEFT", -6, 0)
    row.split:SetWidth(58)
    row.clock = W.Label(row, "", "GameFontNormalSmall", "RIGHT")
    row.clock:SetPoint("RIGHT", row.split, "LEFT", -6, 0)
    row.clock:SetWidth(54)
    row.name = W.Label(row, "", "GameFontNormal")
    row.name:SetPoint("LEFT", row.ord, "RIGHT", 4, 0)
    row.name:SetPoint("RIGHT", row.clock, "LEFT", -6, 0)
    return row
end

local function UpdateHistoryBossRow(row, b)
    row.ord:SetText(tostring(b.ord or 0) .. ".")
    row.name:SetText("|cffffd100" .. (b.n or "?") .. "|r")
    row.clock:SetText(FormatClockOffset(b.t or 0))
    row.split:SetText("|cff80d0ff+" .. FormatRunDuration(b.split or 0) .. "|r")
    local w = b.w or 0
    row.wipes:SetText(w > 0 and ("|cffff6060" .. w .. (w == 1 and " wipe|r" or " wipes|r")) or "|cff40ff400 wipes|r")
end

local function CreateHistoryDeathRow(list)
    local row = CreateFrame("Frame", nil, list)
    row.shade = row:CreateTexture(nil, "BACKGROUND")
    row.shade:SetAllPoints(row)
    row.shade:SetTexture("Interface\\Buttons\\WHITE8X8")
    row.time = W.Label(row, "", "GameFontDisableSmall")
    row.time:SetPoint("LEFT", row, "LEFT", 4, 0)
    row.time:SetWidth(38)
    row.victim = W.Label(row, "", "GameFontHighlightSmall")
    row.victim:SetPoint("LEFT", row.time, "RIGHT", 4, 0)
    row.victim:SetWidth(94)
    row.spell = W.Label(row, "", "GameFontDisableSmall", "RIGHT")
    row.spell:SetPoint("RIGHT", row, "RIGHT", -4, 0)
    row.spell:SetWidth(98)
    row.killer = W.Label(row, "", "GameFontHighlightSmall")
    row.killer:SetPoint("LEFT", row.victim, "RIGHT", 6, 0)
    row.killer:SetPoint("RIGHT", row.spell, "LEFT", -6, 0)
    return row
end

local function UpdateHistoryDeathRow(row, d)
    row.time:SetText(FormatClockOffset(d.t or 0))
    if d.w then
        row.shade:SetVertexColor(0.85, 0.15, 0.15, 0.18)
        row.victim:SetText("|cffff4040[WIPE]|r")
        row.killer:SetText("|cffff8080" .. (d.kn and d.kn ~= "" and d.kn or "Group wiped") .. "|r")
        row.spell:SetText("")
    else
        row.shade:SetVertexColor(1, 1, 1, 0.03)
        row.victim:SetText(Data.ClassColorCode(d.vc or 0) .. (d.vn or "?") .. "|r")
        row.killer:SetText((d.kn and d.kn ~= "") and d.kn or "Unknown")
        row.spell:SetText(d.sp or "")
    end
end

local function BuildDeadliestSummary(deaths)
    local mobs = {}
    for _, d in ipairs(deaths or {}) do
        local name = d.kn and d.kn ~= "" and d.kn or nil
        if name then
            local m = mobs[name]
            if not m then
                m = { name = name, deaths = 0, wipes = 0 }
                mobs[name] = m
            end
            if d.w then
                m.wipes = m.wipes + 1
            else
                m.deaths = m.deaths + 1
            end
        end
    end
    local sorted = {}
    for _, m in pairs(mobs) do
        sorted[#sorted + 1] = m
    end
    table.sort(sorted, function(a, b)
        if a.wipes ~= b.wipes then
            return a.wipes > b.wipes
        end
        if a.deaths ~= b.deaths then
            return a.deaths > b.deaths
        end
        return a.name < b.name
    end)
    if #sorted == 0 then
        return "|cff40ff40No deaths or wipes recorded in this run.|r"
    end
    local parts = {}
    for i = 1, math.min(3, #sorted) do
        local m = sorted[i]
        local detail = m.wipes > 0 and string.format("%dD, %dW", m.deaths, m.wipes) or string.format("%dD", m.deaths)
        parts[#parts + 1] = string.format("|cffff9090%s|r (%s)", m.name, detail)
    end
    return "Deadliest: " .. table.concat(parts, "  |  ")
end

local function CreateHistoryPanel(parent)
    local h = CreateFrame("Frame", nil, parent)
    h:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, -56)
    h:SetPoint("BOTTOMRIGHT", parent, "BOTTOMRIGHT", 0, 0)

    -- Left pane: past & active runs list
    local left = W.Panel(h)
    left:SetPoint("TOPLEFT", h, "TOPLEFT", 0, 0)
    left:SetPoint("BOTTOMLEFT", h, "BOTTOMLEFT", 0, 0)
    left:SetWidth(248)
    h.left = left

    h.filterBtns = {}
    local filters = {
        { key = "all", label = "All", w = 36 },
        { key = "dungeon", label = "Dungeons", w = 72 },
        { key = "raid", label = "Raids", w = 50 },
    }
    local prevBtn = nil
    for _, def in ipairs(filters) do
        local btn = W.Button(left, def.label, def.w, 20, function()
            historyView.filter = def.key
            UI.RequestRefresh()
        end)
        if prevBtn then
            btn:SetPoint("LEFT", prevBtn, "RIGHT", 3, 0)
        else
            btn:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -6)
        end
        btn.filterKey = def.key
        h.filterBtns[#h.filterBtns + 1] = btn
        prevBtn = btn
    end
    h.refreshBtn = W.Button(left, "Refresh", 62, 20, function()
        GA.Protocol.GetDungeonHistory(0)
        if historyView.selectedId then
            GA.Protocol.GetDungeonRunDetail(historyView.selectedId)
        end
    end)
    h.refreshBtn:SetPoint("TOPRIGHT", left, "TOPRIGHT", -6, -6)

    h.runList = W.ScrollList(left, { rowHeight = 46, createRow = CreateHistoryRunRow, updateRow = UpdateHistoryRunRow })
    h.runList:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -30)
    h.runList:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 6)
    h.noHistory = W.Label(left, "No dungeon or raid runs recorded yet.", "GameFontDisableSmall", "CENTER")
    h.noHistory:SetPoint("CENTER", left, "CENTER", 0, 0)

    -- Right pane: selected run summary, boss timeline bar, and Loot / Bosses / Deaths tabs
    local right = W.Panel(h)
    right:SetPoint("TOPLEFT", left, "TOPRIGHT", 6, 0)
    right:SetPoint("BOTTOMRIGHT", h, "BOTTOMRIGHT", 0, 0)
    h.right = right

    h.emptyDetail = W.Label(right, "Select a run on the left to inspect its loot, boss timeline, gold and deaths.",
        "GameFontDisableSmall", "CENTER")
    h.emptyDetail:SetPoint("CENTER", right, "CENTER", 0, 0)

    local det = CreateFrame("Frame", nil, right)
    det:SetAllPoints(right)
    h.detail = det

    -- Summary inset
    local sumBox = W.Panel(det, 0.45)
    sumBox:SetPoint("TOPLEFT", det, "TOPLEFT", 6, -6)
    sumBox:SetPoint("TOPRIGHT", det, "TOPRIGHT", -6, -6)
    sumBox:SetHeight(64)
    h.sumTitle = W.Label(sumBox, "", "GameFontNormal")
    h.sumTitle:SetPoint("TOPLEFT", sumBox, "TOPLEFT", 8, -6)
    h.sumOutcome = W.Label(sumBox, "", "GameFontHighlightSmall", "RIGHT")
    h.sumOutcome:SetPoint("TOPRIGHT", sumBox, "TOPRIGHT", -8, -6)
    h.sumTitle:SetPoint("RIGHT", h.sumOutcome, "LEFT", -8, 0)

    h.sumSub = W.Label(sumBox, "", "GameFontDisableSmall")
    h.sumSub:SetPoint("TOPLEFT", h.sumTitle, "BOTTOMLEFT", 0, -3)
    h.rosterBtn = CreateFrame("Button", nil, sumBox)
    h.rosterBtn:SetHeight(14)
    h.rosterBtn:SetWidth(90)
    h.rosterBtn:SetPoint("TOPRIGHT", h.sumOutcome, "BOTTOMRIGHT", 0, -3)
    h.rosterLabel = W.Label(h.rosterBtn, "", "GameFontHighlightSmall", "RIGHT")
    h.rosterLabel:SetAllPoints(h.rosterBtn)
    W.SetTooltip(h.rosterBtn, "Run roster", function()
        local d = State.dungeonRunDetail
        local lines = d and d.summary and ParseRosterLines(d.summary.ros) or {}
        if #lines == 0 then
            return "No roster details stored for this run."
        end
        return lines
    end)

    h.sumKpi = W.Label(sumBox, "", "GameFontHighlightSmall")
    h.sumKpi:SetPoint("TOPLEFT", h.sumSub, "BOTTOMLEFT", 0, -4)
    h.sumKpi:SetPoint("RIGHT", sumBox, "RIGHT", -8, 0)

    -- Boss timeline strip with clickable/hoverable boss kill markers
    local tlBox = W.Panel(det, 0.35)
    tlBox:SetPoint("TOPLEFT", sumBox, "BOTTOMLEFT", 0, -4)
    tlBox:SetPoint("TOPRIGHT", sumBox, "BOTTOMRIGHT", 0, -4)
    tlBox:SetHeight(34)
    h.tlLabel = W.Label(tlBox, "Boss timeline", "GameFontDisableSmall")
    h.tlLabel:SetPoint("TOPLEFT", tlBox, "TOPLEFT", 8, -3)
    h.tlEnd = W.Label(tlBox, "00:00", "GameFontDisableSmall", "RIGHT")
    h.tlEnd:SetPoint("TOPRIGHT", tlBox, "TOPRIGHT", -8, -3)
    h.tlStart = W.Label(tlBox, "00:00", "GameFontDisableSmall")
    h.tlStart:SetPoint("BOTTOMLEFT", tlBox, "BOTTOMLEFT", 8, 5)
    local track = CreateFrame("Frame", nil, tlBox)
    track:SetPoint("LEFT", h.tlStart, "RIGHT", 6, 0)
    track:SetPoint("RIGHT", tlBox, "RIGHT", -10, 0)
    track:SetPoint("BOTTOM", tlBox, "BOTTOM", 0, 7)
    track:SetHeight(8)
    local trackBg = track:CreateTexture(nil, "BACKGROUND")
    trackBg:SetAllPoints(track)
    trackBg:SetTexture("Interface\\Buttons\\WHITE8X8")
    trackBg:SetVertexColor(0.22, 0.22, 0.28, 0.9)
    h.tlTrack = track
    h.tlMarkers = {}
    for i = 1, 16 do
        local m = CreateFrame("Button", nil, track)
        m:SetWidth(10)
        m:SetHeight(12)
        m.tex = m:CreateTexture(nil, "OVERLAY")
        m.tex:SetAllPoints(m)
        m.tex:SetTexture("Interface\\Buttons\\WHITE8X8")
        m.tex:SetVertexColor(1, 0.82, 0, 1)
        m:SetScript("OnEnter", function(self)
            local b = self.boss
            if not b or not GameTooltip then
                return
            end
            self.tex:SetVertexColor(0.3, 1, 0.3, 1)
            GameTooltip:SetOwner(self, "ANCHOR_TOP")
            GameTooltip:SetText(string.format("#%d %s", b.ord or 0, b.n or "?"), 1, 0.82, 0)
            GameTooltip:AddLine("Kill time: " .. FormatClockOffset(b.t or 0), 1, 1, 1)
            GameTooltip:AddLine("Split: +" .. FormatRunDuration(b.split or 0), 0.5, 0.85, 1)
            local w = b.w or 0
            GameTooltip:AddLine("Wipes before kill: " .. tostring(w), w > 0 and 1 or 0.4, w > 0 and 0.4 or 1, 0.4)
            GameTooltip:Show()
        end)
        m:SetScript("OnLeave", function(self)
            self.tex:SetVertexColor(1, 0.82, 0, 1)
            if GameTooltip then
                GameTooltip:Hide()
            end
        end)
        m:Hide()
        h.tlMarkers[i] = m
    end

    -- Sub-tab bar: Loot | Bosses | Deaths & Wipes + Loot Filter cycle button
    local tabBar = CreateFrame("Frame", nil, det)
    tabBar:SetPoint("TOPLEFT", tlBox, "BOTTOMLEFT", 0, -5)
    tabBar:SetPoint("TOPRIGHT", tlBox, "BOTTOMRIGHT", 0, -5)
    tabBar:SetHeight(22)
    h.tabLoot = W.Button(tabBar, "Loot", 86, 20, function()
        historyView.subtab = "loot"
        UI.RequestRefresh()
    end)
    h.tabLoot:SetPoint("LEFT", tabBar, "LEFT", 0, 0)
    h.tabBosses = W.Button(tabBar, "Bosses", 88, 20, function()
        historyView.subtab = "bosses"
        UI.RequestRefresh()
    end)
    h.tabBosses:SetPoint("LEFT", h.tabLoot, "RIGHT", 4, 0)
    h.tabDeaths = W.Button(tabBar, "Deaths & Wipes", 116, 20, function()
        historyView.subtab = "deaths"
        UI.RequestRefresh()
    end)
    h.tabDeaths:SetPoint("LEFT", h.tabBosses, "RIGHT", 4, 0)

    local LOOT_FILTER_CYCLE = { "all", "won", "storage", "uncommon" }
    local LOOT_FILTER_LABEL = {
        all = "Filter: All",
        won = "Filter: Won",
        storage = "Filter: Storage",
        uncommon = "Filter: Green+",
    }
    h.lootFilterBtn = W.Button(tabBar, "Filter: All", 96, 20, function()
        local cur = historyView.lootFilter
        local nextKey = LOOT_FILTER_CYCLE[1]
        for i, k in ipairs(LOOT_FILTER_CYCLE) do
            if k == cur then
                nextKey = LOOT_FILTER_CYCLE[(i % #LOOT_FILTER_CYCLE) + 1]
                break
            end
        end
        historyView.lootFilter = nextKey
        UI.RequestRefresh()
    end)
    h.lootFilterBtn:SetPoint("RIGHT", tabBar, "RIGHT", 0, 0)
    h.lootFilterLabels = LOOT_FILTER_LABEL
    W.SetTooltip(h.lootFilterBtn, "Filter dropped loot", "Cycles between All loot, Won by bot, Guild Storage, and Uncommon+ items.")

    -- Content lists
    h.lootList = W.ScrollList(det, { rowHeight = 22, createRow = CreateHistoryLootRow, updateRow = UpdateHistoryLootRow })
    h.lootList:SetPoint("TOPLEFT", tabBar, "BOTTOMLEFT", 0, -4)
    h.lootList:SetPoint("BOTTOMRIGHT", det, "BOTTOMRIGHT", -6, 6)
    h.noLoot = W.Label(det, "No loot drops matching this filter.", "GameFontDisableSmall", "CENTER")
    h.noLoot:SetPoint("CENTER", h.lootList, "CENTER", 0, 0)

    h.bossList = W.ScrollList(det, { rowHeight = 22, createRow = CreateHistoryBossRow, updateRow = UpdateHistoryBossRow })
    h.bossList:SetPoint("TOPLEFT", tabBar, "BOTTOMLEFT", 0, -4)
    h.bossList:SetPoint("BOTTOMRIGHT", det, "BOTTOMRIGHT", -6, 6)
    h.noBosses = W.Label(det, "No boss kills recorded in this run yet.", "GameFontDisableSmall", "CENTER")
    h.noBosses:SetPoint("CENTER", h.bossList, "CENTER", 0, 0)

    h.deadliest = W.Label(det, "", "GameFontHighlightSmall")
    h.deadliest:SetPoint("TOPLEFT", tabBar, "BOTTOMLEFT", 4, -5)
    h.deadliest:SetPoint("RIGHT", det, "RIGHT", -8, 0)
    h.deathList = W.ScrollList(det, { rowHeight = 22, createRow = CreateHistoryDeathRow, updateRow = UpdateHistoryDeathRow })
    h.deathList:SetPoint("TOPLEFT", h.deadliest, "BOTTOMLEFT", -4, -4)
    h.deathList:SetPoint("BOTTOMRIGHT", det, "BOTTOMRIGHT", -6, 6)

    return h
end

local function RefreshHistoryPanel(h)
    for _, btn in ipairs(h.filterBtns) do
        if btn.filterKey == historyView.filter then
            btn:LockHighlight()
        else
            btn:UnlockHighlight()
        end
    end
    local filtered = {}
    for _, s in ipairs(State.dungeonHistory or {}) do
        local keep = historyView.filter == "all"
            or (historyView.filter == "raid" and s.raid)
            or (historyView.filter == "dungeon" and not s.raid)
        if keep then
            filtered[#filtered + 1] = s
        end
    end
    if (#filtered > 0) and (not historyView.selectedId or historyView.selectedId == 0) then
        historyView.selectedId = filtered[1].id
    end
    if historyView.selectedId and historyView.selectedId > 0 and historyView.requestedId ~= historyView.selectedId and State.IsConnected() then
        historyView.requestedId = historyView.selectedId
        GA.Protocol.GetDungeonRunDetail(historyView.selectedId)
    end
    h.runList:SetItems(filtered)
    if #filtered == 0 then
        h.noHistory:Show()
    else
        h.noHistory:Hide()
    end

    local det = State.dungeonRunDetail
    if not det or not det.summary or (historyView.selectedId and det.summary.id ~= historyView.selectedId) then
        h.detail:Hide()
        h.emptyDetail:SetText((historyView.selectedId and historyView.selectedId > 0 and State.IsConnected())
            and "Loading run details..."
            or "Select a run on the left to inspect its loot, boss timeline, gold and deaths.")
        h.emptyDetail:Show()
        return
    end
    h.emptyDetail:Hide()
    h.detail:Show()

    local s = det.summary
    local tag = s.raid and "|cffc080ff[Raid]|r " or ""
    h.sumTitle:SetText(tag .. "|cffffd100" .. (s.dn or "?") .. "|r")
    h.sumOutcome:SetText(OutcomeBadge(s.out or 0))
    local endNote = (s.ot and s.ot ~= "" and s.out ~= 0) and ("  |  " .. s.ot) or ""
    h.sumSub:SetText(string.format("Leader: %s  |  %s%s", s.ln or "?", FormatRunStamp(s.st), endNote))
    h.rosterLabel:SetText(string.format("|cff88aaff%d %s|r", s.rc or 0, (s.rc or 0) == 1 and "player" or "players"))

    local deathText = (s.wt or 0) > 0
        and string.format("|cffff6060%d (%dW)|r", s.dt or 0, s.wt or 0)
        or tostring(s.dt or 0)
    h.sumKpi:SetText(string.format("Time: |cffffffff%s|r   Bosses: |cffffffff%d/%d|r   Trash: |cffffffff%d|r   Deaths: %s   Gold: %s",
        FormatRunDuration(s.dur), s.bk or 0, s.bt or 0, s.tk or 0, deathText, Data.FormatMoney(s.gc or 0)))

    -- Boss splits + visual timeline markers
    local bossesWithSplits = {}
    local prevT = 0
    for i, b in ipairs(det.bosses or {}) do
        local t = b.t or 0
        local row = { ord = b.ord or i, e = b.e, n = b.n, t = t, w = b.w or 0, split = math.max(0, t - prevT) }
        prevT = t
        bossesWithSplits[#bossesWithSplits + 1] = row
    end
    local totalDur = math.max(1, s.dur or 0, prevT)
    h.tlEnd:SetText(FormatClockOffset(totalDur))
    h.tlLabel:SetText(string.format("Boss timeline (%d %s)", #bossesWithSplits, #bossesWithSplits == 1 and "marker" or "markers"))
    local trackW = h.tlTrack:GetWidth()
    if not trackW or trackW < 40 then
        trackW = 360
    end
    local lastPx = -99
    for i, marker in ipairs(h.tlMarkers) do
        local b = bossesWithSplits[i]
        if b then
            marker.boss = b
            local frac = math.max(0.02, math.min(0.98, (b.t or 0) / totalDur))
            local px = math.floor(frac * trackW)
            if px - lastPx < 10 then
                px = math.min(trackW - 6, lastPx + 10)
            end
            lastPx = px
            marker:ClearAllPoints()
            marker:SetPoint("CENTER", h.tlTrack, "LEFT", px, 0)
            marker:Show()
        else
            marker.boss = nil
            marker:Hide()
        end
    end

    -- Sub-tab labels & active highlight
    local allLoot = det.loot or {}
    local allDeaths = det.deaths or {}
    h.tabLoot:SetText(string.format("Loot (%d)", #allLoot))
    h.tabBosses:SetText(string.format("Bosses (%d/%d)", #bossesWithSplits, s.bt or 0))
    h.tabDeaths:SetText(string.format("Deaths (%d/%dW)", s.dt or 0, s.wt or 0))
    local sub = historyView.subtab
    for _, pair in ipairs({ { h.tabLoot, "loot" }, { h.tabBosses, "bosses" }, { h.tabDeaths, "deaths" } }) do
        if pair[2] == sub then
            pair[1]:LockHighlight()
        else
            pair[1]:UnlockHighlight()
        end
    end

    h.lootList:Hide()
    h.noLoot:Hide()
    h.lootFilterBtn:Hide()
    h.bossList:Hide()
    h.noBosses:Hide()
    h.deadliest:Hide()
    h.deathList:Hide()

    if sub == "loot" then
        h.lootFilterBtn:SetText(h.lootFilterLabels[historyView.lootFilter] or "Filter: All")
        h.lootFilterBtn:Show()
        local lf = historyView.lootFilter
        local shown = {}
        for _, l in ipairs(allLoot) do
            local ok = lf == "all"
                or (lf == "won" and (l.dp or 0) == 0)
                or (lf == "storage" and (l.dp or 0) == 1)
                or (lf == "uncommon" and (l.q or 0) >= 2)
            if ok then
                shown[#shown + 1] = l
            end
        end
        h.lootList:Show()
        h.lootList:SetItems(shown)
        if #shown == 0 then
            h.noLoot:Show()
        end
    elseif sub == "bosses" then
        h.bossList:Show()
        h.bossList:SetItems(bossesWithSplits)
        if #bossesWithSplits == 0 then
            h.noBosses:Show()
        end
    else
        h.deadliest:SetText(BuildDeadliestSummary(allDeaths))
        h.deadliest:Show()
        h.deathList:Show()
        h.deathList:SetItems(allDeaths)
    end
end

local function CreateDungeons(parent)
    local f = CreateFrame("Frame", nil, parent)
    -- (Each time the tab is opened the dungeons and the runs are asked for anew: what is open changes with every
    -- finished run, and a block the server pushed during a loading screen never arrived.)
    f:SetScript("OnShow", function(self)
        self.askAgain = true
    end)
    f.title = W.Label(f, "Dungeon runs", "GameFontNormalLarge")
    f.title:SetPoint("TOPLEFT", f, "TOPLEFT", 8, -8)
    f.steps = W.Label(f, "", "GameFontHighlight")
    f.steps:SetPoint("LEFT", f.title, "RIGHT", 16, 0)
    f.modeHistoryBtn = W.Button(f, "History & Loot", 112, 20, function()
        historyView.mode = "history"
        historyView.askHistory = true
        UI.RequestRefresh()
    end)
    f.modeHistoryBtn:SetPoint("TOPRIGHT", f, "TOPRIGHT", -8, -6)
    W.SetTooltip(f.modeHistoryBtn, "Run History & Loot", "Inspect dropped loot, winners, Guild Storage deposits, gold, boss timeline markers, and deaths/wipes for active and past runs.")
    f.modeActiveBtn = W.Button(f, "Start & Active", 104, 20, function()
        historyView.mode = "active"
        UI.RequestRefresh()
    end)
    f.modeActiveBtn:SetPoint("RIGHT", f.modeHistoryBtn, "LEFT", -4, 0)
    f.clearFarm = W.Button(f, "Full run", 64, 18, function()
        wizard.farmItem = nil
        wizard.farmItemName = nil
        wizard.runs = 1
        UI.RequestRefresh()
    end)
    f.clearFarm:SetPoint("RIGHT", f.modeActiveBtn, "LEFT", -8, 0)
    W.SetTooltip(f.clearFarm, "Switch to full run", "Clears the item farm target so the group kills every boss in the dungeon.")
    f.clearFarm:Hide()
    f.farmBadge = W.Label(f, "", "GameFontHighlightSmall")
    f.farmBadge:SetPoint("RIGHT", f.clearFarm, "LEFT", -6, 0)
    f.farmBadge:Hide()
    f.hint = W.Label(f, "", "GameFontDisableSmall")
    f.hint:SetPoint("TOPLEFT", f.title, "BOTTOMLEFT", 0, -6)
    f.hint:SetPoint("RIGHT", f, "RIGHT", -8, 0)
    f.hint:SetJustifyV("TOP")

    f.historyPanel = CreateHistoryPanel(f)
    f.historyPanel:Hide()

    -- Left: the three steps. Right: the runs that are going.
    local left = W.Panel(f)
    left:SetPoint("TOPLEFT", f, "TOPLEFT", 0, -56)
    left:SetPoint("BOTTOMRIGHT", f, "BOTTOM", 60, 0)
    local right = W.Panel(f)
    right:SetPoint("TOPLEFT", left, "TOPRIGHT", 6, 0)
    right:SetPoint("BOTTOMRIGHT", f, "BOTTOMRIGHT", 0, 0)
    f.left, f.right = left, right

    f.dungeons = W.ScrollList(left, { rowHeight = 22, createRow = CreateDungeonRow, updateRow = UpdateDungeonRow })
    f.dungeons:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -6)
    f.dungeons:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 6)

    f.bots = W.ScrollList(left, { rowHeight = 22, createRow = CreateBotRow, updateRow = UpdateBotRow })
    f.bots:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -6)
    f.bots:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 58)

    f.summary = W.Label(left, "", "GameFontHighlightSmall")
    f.summary:SetPoint("BOTTOMLEFT", left, "BOTTOMLEFT", 8, 34)
    f.summary:SetPoint("RIGHT", left, "RIGHT", -8, 0)
    f.back = W.Button(left, "Back", 70, 22, function()
        wizard.pendingDungeonId = nil
        wizard.step = math.max(1, wizard.step - 1)
        UI.RequestRefresh()
    end)
    f.back:SetPoint("BOTTOMLEFT", left, "BOTTOMLEFT", 6, 6)
    f.next = W.Button(left, "Next", 90, 22, function()
        if wizard.step == 2 or wizard.step == 3 then
            wizard.step = wizard.step + 1
            UI.RequestRefresh()
        elseif wizard.step == 4 then
            StartRun()
        end
    end)
    f.next:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 6)
    -- Step 2 of a raid: the whole guild joins (the owner, 2026-11-27: [quote left out]): the leader's own character and every bot that can be picked now, up to
    -- the raid's size.
    f.wholeGuild = W.Button(left, "Whole guild", 100, 22, function()
        UI.PickWholeGuild()
    end)
    f.wholeGuild:SetPoint("RIGHT", f.next, "LEFT", -6, 0)
    W.SetTooltip(f.wholeGuild, "Whole guild", function()
        return { "Puts the whole guild into the raid: your own character and every bot",
            "that is in the world and not on another run, up to the raid's size.",
            "Click a row afterwards to take it out again." }
    end)
    f.wholeGuild:Hide()

    -- Step 3: the preparation. Talents per bot, what the group may use out of the guild storage, how it fights.
    f.prep = CreateFrame("Frame", nil, left)
    f.prep:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -6)
    f.prep:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 58)
    f.prepTalents = W.Label(f.prep, "Talents for the run", "GameFontNormalSmall")
    f.prepTalents:SetPoint("TOPLEFT", f.prep, "TOPLEFT", 4, -2)
    f.talentLines = {}
    for i = 1, 5 do
        local line = CreateTalentLine(f.prep, i)
        line:SetPoint("TOPLEFT", f.prep, "TOPLEFT", 0, -16 - (i - 1) * 24)
        line:SetPoint("RIGHT", f.prep, "RIGHT", 0, 0)
        f.talentLines[i] = line
    end
    f.prepItems = W.Label(f.prep, "", "GameFontNormalSmall")
    f.prepItems:SetPoint("TOPLEFT", f.prep, "TOPLEFT", 4, -142)
    f.items = W.ScrollList(f.prep, { rowHeight = 18, createRow = CreateItemRow, updateRow = UpdateItemRow })
    f.items:SetPoint("TOPLEFT", f.prep, "TOPLEFT", 0, -158)
    f.items:SetPoint("BOTTOMRIGHT", f.prep, "BOTTOMRIGHT", 0, 62)
    f.noItems = W.Label(f.prep, "The guild storage holds nothing a run can use (elixirs, scrolls, stones, oils, scopes).",
        "GameFontDisableSmall")
    f.noItems:SetPoint("TOPLEFT", f.prep, "TOPLEFT", 6, -162)
    f.noItems:SetPoint("RIGHT", f.prep, "RIGHT", -6, 0)
    f.noItems:SetJustifyV("TOP")
    -- How the group fights: two lines of two choices.
    local function RuleDropDown(label, width, choices, textOf, onPick)
        local text = W.Label(f.prep, label, "GameFontNormalSmall")
        local dd = W.DropDown(f.prep, width, function()
            local items = {}
            for _, value in ipairs(choices) do
                items[#items + 1] = { text = textOf(value), value = value }
            end
            return items
        end)
        dd:SetPoint("LEFT", text, "RIGHT", -8, -2)
        dd.onSelect = function(value)
            onPick(value)
            UI.RequestRefresh()
        end
        dd.textOf = textOf
        return text, dd
    end
    f.leadLabel, f.leadDD = RuleDropDown("Wait for the tank", 70, LEAD_CHOICES, function(v)
        return v == 0 and "off" or (v .. " s")
    end, function(v)
        wizard.rules.tl = v
    end)
    f.leadLabel:SetPoint("BOTTOMLEFT", f.prep, "BOTTOMLEFT", 4, 34)
    f.emergencyLabel, f.emergencyDD = RuleDropDown("Pull heal below", 70, EMERGENCY_CHOICES, function(v)
        return v .. " %"
    end, function(v)
        wizard.rules.em = v
    end)
    f.emergencyLabel:SetPoint("LEFT", f.leadLabel, "LEFT", 210, 0)
    W.SetTooltip(f.emergencyLabel, "Pull heal threshold", {
        "Emergency heal threshold during tank-lead / careful pulls.",
        "While the tank is pulling and before mobs touch the group, healers hold heals unless someone drops below this HP %.",
        "Normal combat healing is never restricted.",
    })
    W.SetTooltip(f.emergencyDD, "Pull heal threshold", {
        "Emergency heal threshold during tank-lead / careful pulls.",
        "While the tank is pulling and before mobs touch the group, healers hold heals unless someone drops below this HP %.",
        "Normal combat healing is never restricted.",
    })
    f.packLabel, f.packDD = RuleDropDown("Careful pulls", 110, PACK_CHOICES, function(v)
        return v == 0 and "off" or ("from " .. v .. " mobs")
    end, function(v)
        wizard.rules.cpon = v ~= 0
        if v ~= 0 then
            wizard.rules.cp = v
        end
    end)
    f.packLabel:SetPoint("BOTTOMLEFT", f.prep, "BOTTOMLEFT", 4, 6)
    f.fleeBox = W.CheckBox(f.prep, "Focus mobs that run away", function(self)
        wizard.rules.ff = W.IsChecked(self) and true or false
        UI.RequestRefresh()
    end)
    f.fleeBox:SetPoint("LEFT", f.packLabel, "LEFT", 206, 0)

    -- Step 4: how often, and what happens.
    f.start = CreateFrame("Frame", nil, left)
    f.start:SetPoint("TOPLEFT", left, "TOPLEFT", 6, -6)
    f.start:SetPoint("BOTTOMRIGHT", left, "BOTTOMRIGHT", -6, 58)
    f.startText = W.Label(f.start, "", "GameFontHighlight")
    f.startText:SetPoint("TOPLEFT", f.start, "TOPLEFT", 4, -4)
    f.startText:SetPoint("RIGHT", f.start, "RIGHT", -4, 0)
    f.startText:SetJustifyV("TOP")
    f.runsLabel = W.Label(f.start, "How often", "GameFontNormalSmall")
    f.runsLabel:SetPoint("TOPLEFT", f.startText, "BOTTOMLEFT", 0, -16)
    f.runsDD = W.DropDown(f.start, 130, function()
        local items = {}
        for _, n in ipairs(RUN_CHOICES) do
            items[#items + 1] = { text = RunsText(n), value = n }
        end
        return items
    end)
    f.runsDD:SetPoint("LEFT", f.runsLabel, "RIGHT", -6, -2)
    f.runsDD.onSelect = function(value)
        wizard.runs = value
        UI.RequestRefresh()
    end
    local function StartDropDown(label, width, choices, textOf, key)
        local text = W.Label(f.start, label, "GameFontNormalSmall")
        local dd = W.DropDown(f.start, width, function()
            local items = {}
            for _, value in ipairs(choices) do
                items[#items + 1] = { text = textOf(value), value = value }
            end
            return items
        end)
        dd:SetPoint("LEFT", text, "RIGHT", -6, -2)
        dd.onSelect = function(value)
            wizard.rules[key] = value
            UI.RequestRefresh()
        end
        dd.textOf = textOf
        return text, dd
    end
    f.modeLabel, f.modeDD = StartDropDown("How it fights", 200, MODE_CHOICES, function(v)
        return MODE_TEXT[v] or "?"
    end, "md")
    f.modeLabel:SetPoint("TOPLEFT", f.runsLabel, "BOTTOMLEFT", 0, -16)
    f.gatherLabel, f.gatherDD = StartDropDown("Big pull: within", 70, GATHER_YARDS, function(v)
        return v .. " yd"
    end, "gr")
    f.gatherLabel:SetPoint("TOPLEFT", f.modeLabel, "BOTTOMLEFT", 0, -16)
    f.countLabel, f.countDD = StartDropDown("up to", 90, GATHER_COUNT, function(v)
        return v .. " mobs"
    end, "gc")
    f.countLabel:SetPoint("LEFT", f.gatherLabel, "LEFT", 170, 0)
    f.modeHelp = W.Label(f.start, "", "GameFontDisableSmall")
    f.modeHelp:SetPoint("TOPLEFT", f.gatherLabel, "BOTTOMLEFT", 0, -12)
    f.modeHelp:SetPoint("RIGHT", f.start, "RIGHT", -4, 0)
    f.modeHelp:SetJustifyV("TOP")
    f.flow = W.Label(f.start, "The group is taken into the dungeon from wherever its bots are; tanks and healers change to "
        .. "their dungeon talents and sets. 30 seconds after the last boss everybody goes to their hearthstone place. With "
        .. "more runs the dungeon is reset and the group goes in again.", "GameFontDisableSmall")
    f.flow:SetPoint("TOPLEFT", f.modeHelp, "BOTTOMLEFT", 0, -12)
    f.flow:SetPoint("RIGHT", f.start, "RIGHT", -4, 0)
    f.flow:SetJustifyV("TOP")

    f.runsTitle = W.Label(right, "Runs that are going", "GameFontNormal")
    f.runsTitle:SetPoint("TOPLEFT", right, "TOPLEFT", 8, -8)
    f.raidPrep = W.Button(right, "Prepare the guild", 124, 20, function()
        UI.ShowRaidPreparation(wizard.dungeon and wizard.dungeon.id)
    end)
    f.raidPrep:SetPoint("TOPRIGHT", right, "TOPRIGHT", -8, -5)
    W.SetTooltip(f.raidPrep, "Prepare the guild for a raid", {
        "The guild works out what a raid needs (elixirs, potions, scrolls, stones, oils,",
        "materials for enchantments), gathers and crafts what is missing, and keeps",
        "at it until everything is there.",
    })
    f.runs = W.ScrollList(right, { rowHeight = 50, createRow = CreateRunRow, updateRow = UpdateRunRow })
    f.runs:SetPoint("TOPLEFT", right, "TOPLEFT", 6, -28)
    f.runs:SetPoint("BOTTOMRIGHT", right, "BOTTOMRIGHT", -6, 6)
    f.noRuns = W.Label(right, "No group is on a dungeon run.", "GameFontDisableSmall", "CENTER")
    f.noRuns:SetPoint("CENTER", right, "CENTER", 0, 0)
    return f
end

local function RefreshDungeons(f)
    if State.IsConnected() and ((not State.dungeonsLoaded and not f.asked) or f.askAgain) then
        f.asked, f.askAgain = true, nil
        GA.Protocol.Get("dungeons")
        GA.Protocol.Get("dungeonruns")
        GA.Protocol.GetRaidPreparation(wizard.dungeon and wizard.dungeon.id)
        if historyView.mode == "history" then
            historyView.askHistory = true
        end
    end
    local isHistory = historyView.mode == "history"
    if isHistory then
        f.modeHistoryBtn:LockHighlight()
        f.modeActiveBtn:UnlockHighlight()
        f.steps:Hide()
        f.farmBadge:Hide()
        f.clearFarm:Hide()
        f.left:Hide()
        f.right:Hide()
        f.historyPanel:Show()
        f.hint:SetText("Run chronicle: inspect dropped loot (won by bot vs. Guild Storage), looted gold, boss kill timeline markers, trash count, and deaths/wipes for live and past runs.")
        if State.IsConnected() and (not State.dungeonHistoryLoaded or historyView.askHistory) then
            historyView.askHistory = false
            GA.Protocol.GetDungeonHistory(0)
            if historyView.selectedId and historyView.selectedId > 0 then
                historyView.requestedId = historyView.selectedId
                GA.Protocol.GetDungeonRunDetail(historyView.selectedId)
            end
        end
        RefreshHistoryPanel(f.historyPanel)
        return
    end
    f.modeActiveBtn:LockHighlight()
    f.modeHistoryBtn:UnlockHighlight()
    f.steps:Show()
    f.left:Show()
    f.right:Show()
    f.historyPanel:Hide()
    -- (What the storage holds changes: asked for anew whenever the preparation step is opened.)
    if wizard.step == 3 and f.prepStep ~= 3 and State.IsConnected() then
        GA.Protocol.Get("dungeonprep")
    end
    f.prepStep = wizard.step
    local d = wizard.dungeon
    -- (A dungeon list that came anew: the chosen record is the new one.)
    if d and State.dungeons[d.id] then
        d = State.dungeons[d.id]
        wizard.dungeon = d
    end
    if wizard.step > 1 and not d then
        wizard.step = 1
    end
    local own = OwnRow()
    for g in pairs(wizard.picked) do
        -- The leader's own row first: State.GetBot gives the leader's bot record too (LEADER^ldr), which is "controlled"
        -- while the owner plays him and would unpick him at every refresh.
        local bot = (own and own.g == g and own) or State.GetBot(g)
        if not bot or BotBlocked(bot) then
            wizard.picked[g] = nil
        end
    end
    local step = wizard.step
    local names = { "1 Dungeon", "2 Group", "3 Preparation", "4 Start" }
    for i = 1, 4 do
        names[i] = (i == step and "|cffffd100" or "|cff808080") .. names[i] .. "|r"
    end
    f.steps:SetText(table.concat(names, "  >  "))

    f.dungeons:Hide()
    f.bots:Hide()
    f.prep:Hide()
    f.start:Hide()
    f.summary:SetText("")
    f.back:Hide()
    f.next:Hide()
    f.wholeGuild:Hide()
    if (wizard.farmItem or 0) > 0 and step > 1 then
        f.farmBadge:SetText("|cff40ff40Farm target: " .. (wizard.farmItemName or ("Item #" .. wizard.farmItem)) .. "|r")
        f.farmBadge:Show()
        f.clearFarm:Show()
    else
        f.farmBadge:Hide()
        f.clearFarm:Hide()
    end
    if step == 1 then
        f.hint:SetText("Choose the dungeon or raid. The guild plays the dungeons in their order: a run that brings the end boss "
            .. "down opens the next one. The raids (last) are open: a raid group of up to 40 bots goes in once a week.")
        f.dungeons:Show()
        f.dungeons:SetItems(DungeonList())
    else
        local text, count, low = GroupSummary(d)
        f.summary:SetText(text)
        f.back:Show()
        f.next:Show()
        if step == 2 then
            f.hint:SetText(d.raid and string.format("%s (raid, level %d-%d): click the bots of the raid, up to %d. A raid wants "
                .. "several tanks (the first leads) and a healer for every four or five others, by their dungeon role. Your own "
                .. "character (first row) can come along.", d.n or "?", d.min or 0, d.max or 0, d.size or 40)
                or string.format("%s (level %d-%d): click the bots of the group, up to %d. A tank and a healer by their "
                .. "dungeon role (bot detail, Dungeon role) or their talents make the run safe. Your own character (first row) "
                .. "can come along.", d.n or "?", d.min or 0, d.max or 0, d.size or 5))
            f.bots:Show()
            f.bots:SetItems(GroupCandidates())
            if d.raid then
                f.wholeGuild:Show()
            end
            f.next:SetText("Next")
            -- (A bot leads the group: the leader's own character alone is no group.)
            W.SetEnabled(f.next, count - ((own and wizard.picked[own.g]) and 1 or 0) > 0)
        elseif step == 3 then
            f.hint:SetText("Preparation: what each bot goes as, what the group may use out of the guild storage, and how it "
                .. "fights. Nothing here has to be changed.")
            f.prep:Show()
            local picked = PickedBots()
            for i, line in ipairs(f.talentLines) do
                local bot = picked[i]
                line.bot = bot
                if bot then
                    line.name:SetText(Data.ClassColorCode(bot.class) .. (bot.n or "?") .. "|r")
                    line.dd:SetSelected(nil, TalentText(bot))
                    line:Show()
                else
                    line:Hide()
                end
            end
            local items = State.dungeonPrep.items
            local chosen = 0
            for _, item in ipairs(items) do
                chosen = chosen + (wizard.itemsOff[item.e] and 0 or 1)
            end
            f.prepItems:SetText(string.format("From the guild storage (%d of %d kinds are used; click to take one out)", chosen, #items))
            f.items:SetItems(items)
            if #items == 0 then
                f.noItems:Show()
            else
                f.noItems:Hide()
            end
            local lead, emergency = Rule("tl", 4), Rule("em", 50)
            local pack = Rule("cpon", true) and Rule("cp", 3) or 0
            f.leadDD:SetSelected(lead, f.leadDD.textOf(lead))
            f.emergencyDD:SetSelected(emergency, f.emergencyDD.textOf(emergency))
            f.packDD:SetSelected(pack, f.packDD.textOf(pack))
            f.fleeBox:SetChecked(Rule("ff", true) and true or false)
            f.next:SetText("Next")
            W.SetEnabled(f.next, count > 0)
        else
            f.hint:SetText("How often the group runs the dungeon, then go.")
            f.start:Show()
            local tribute = d.id == TRIBUTE_DUNGEON
            MODE_CHOICES[4] = tribute and 3 or nil
            if not tribute and wizard.rules.md == 3 then
                wizard.rules.md = nil
            end
            local mode, yards, count = Rule("md", 0), Rule("gr", 25), Rule("gc", 6)
            if mode == 3 and not tribute then
                mode = 0
            end
            f.modeDD:SetSelected(mode, f.modeDD.textOf(mode))
            f.gatherDD:SetSelected(yards, f.gatherDD.textOf(yards))
            f.countDD:SetSelected(count, f.countDD.textOf(count))
            if mode == 2 then
                f.gatherLabel:Show()
                f.gatherDD:Show()
                f.countLabel:Show()
                f.countDD:Show()
            else
                f.gatherLabel:Hide()
                f.gatherDD:Hide()
                f.countLabel:Hide()
                f.countDD:Hide()
            end
            f.modeHelp:SetText(mode == 3 and ("Keeps the guards and the other named ogres alive and kills only King Gordok: "
                    .. "the group takes Fengus's key, repairs the trap for Slip'kik, makes the ogre suit for Kromcrush and leaves "
                    .. "Cho'Rush alone. Needs from the guild storage: 1 Frost Oil, 1 Thorium Widget, 4 Bolts of Runecloth, "
                    .. "8 Rugged Leather, 2 Rune Thread.")
                or mode == 0 and "Fights only what would attack the group on its way, one pack at a time."
                or mode == 1 and "Clears every room it walks through, wide around its way in the open, one pack at a time."
                or string.format("Clears every room it walks through; the tank gathers what stands within %d yd and brings up to "
                    .. "%d mobs to the group at once.", yards, count))
            local list = {}
            for _, bot in ipairs(PickedBots()) do
                list[#list + 1] = Data.ClassColorCode(bot.class) .. (bot.n or "?") .. "|r"
            end
            if (wizard.farmItem or 0) > 0 then
                local fname = wizard.farmItemName or ("Item #" .. wizard.farmItem)
                f.startText:SetText(string.format("|cffffd100%s|r  |cff40ff40[Farm: %s]|r  with %s",
                    d.n or "?", fname, table.concat(list, ", ")))
                f.flow:SetText(string.format("Targeted item farm: the group walks straight to the bosses and mobs in %s that drop or skin %s. "
                    .. "As soon as all of them are down (and looted), the group exits and resets the dungeon for the next run.",
                    d.n or "the dungeon", fname))
            else
                f.startText:SetText(string.format("|cffffd100%s|r with %s", d.n or "?", table.concat(list, ", ")))
                f.flow:SetText("The group is taken into the dungeon from wherever its bots are; tanks and healers change to "
                    .. "their dungeon talents and sets. 30 seconds after the last boss everybody goes to their hearthstone place. With "
                    .. "more runs the dungeon is reset and the group goes in again.")
            end
            f.runsDD:SetSelected(wizard.runs, RunsText(wizard.runs))
            f.next:SetText("Start")
            W.SetEnabled(f.next, count > 0 and low == 0 and State.IsConnected())
        end
    end

    f.raidPrep:SetText(State.raidPrep.on and "|cff40ff40Preparing ...|r" or "Prepare the guild")
    f.runs:SetItems(State.dungeonRuns)
    if #State.dungeonRuns == 0 then
        f.noRuns:Show()
    else
        f.noRuns:Hide()
    end
end

-- For tests and other screens: the wizard's state, and opening the Dungeons tab with a dungeon pre-selected.
-- Passing nil / 0 resets the wizard to step 1 without changing tabs.
UI.DungeonWizard = wizard
UI.DungeonHistoryState = historyView

function UI.OpenDungeonHistory(runId)
    historyView.mode = "history"
    historyView.askHistory = true
    if runId and tonumber(runId) and tonumber(runId) > 0 then
        historyView.selectedId = tonumber(runId)
        historyView.requestedId = nil
    end
    UI.ShowPage("groups")
    UI.RequestRefresh()
    return true
end

GA.On("DUNGEON_HISTORY", function()
    if UI.CurrentPage() == "groups" and historyView.mode == "history" then
        UI.RequestRefresh()
    end
end)

function UI.OpenDungeonRun(dungeonId, farmItem, farmItemName)
    historyView.mode = "active"
    dungeonId = tonumber(dungeonId) or 0
    farmItem = tonumber(farmItem) or 0
    if dungeonId <= 0 then
        wizard.pendingDungeonId = nil
        wizard.pendingFarmItem = nil
        wizard.pendingFarmItemName = nil
        wizard.farmItem = nil
        wizard.farmItemName = nil
        wizard.dungeon = nil
        wizard.step = 1
        wizard.picked = {}
        UI.RequestRefresh()
        return false
    end

    if farmItem > 0 then
        wizard.farmItem = farmItem
        wizard.farmItemName = (farmItemName and farmItemName ~= "") and farmItemName or ("Item #" .. farmItem)
        wizard.runs = 0 -- default to "Until I stop it" for repeated targeted item farming
    else
        wizard.farmItem = nil
        wizard.farmItemName = nil
    end

    local d = State.dungeons and State.dungeons[dungeonId]
    if d then
        wizard.pendingDungeonId = nil
        wizard.pendingFarmItem = nil
        wizard.pendingFarmItemName = nil
        wizard.picked = {}
        if d.run == false then
            wizard.dungeon = nil
            wizard.step = 1
            UI.ShowPage("groups")
            UI.Notify((d.n or "That dungeon") .. " is not supported for automated runs yet.", true)
            return true
        elseif d.lock then
            wizard.dungeon = nil
            wizard.step = 1
            UI.ShowPage("groups")
            UI.Notify((d.n or "That dungeon") .. " is not open yet: finish "
                .. ((d.need or "") ~= "" and d.need or "the one before it") .. " first.", true)
            return true
        else
            wizard.dungeon = d
            wizard.step = 2
            UI.ShowPage("groups")
            UI.RequestRefresh()
            return true
        end
    end

    -- Dungeon list not loaded yet (or stale): switch to Dungeons tab so RefreshDungeons fetches it,
    -- then complete the jump when DUNGEONS arrives.
    local wasOnGroups = UI.CurrentPage() == "groups"
    wizard.dungeon = nil
    wizard.picked = {}
    wizard.step = 1
    if wasOnGroups and State.dungeonsLoaded then
        wizard.pendingDungeonId = nil
        wizard.pendingFarmItem = nil
        wizard.pendingFarmItemName = nil
        UI.RequestRefresh()
        UI.Notify("That dungeon is not available for this guild.", true)
        return false
    end
    wizard.pendingDungeonId = dungeonId
    wizard.pendingFarmItem = farmItem > 0 and farmItem or nil
    wizard.pendingFarmItemName = farmItem > 0 and farmItemName or nil
    UI.ShowPage("groups")
    if wasOnGroups and not State.dungeonsLoaded and State.IsConnected() then
        GA.Protocol.Get("dungeons")
    end
    UI.RequestRefresh()
    return true
end

GA.On("DUNGEONS", function()
    if not wizard.pendingDungeonId then
        return
    end
    local id = wizard.pendingDungeonId
    local fi = wizard.pendingFarmItem
    local fin = wizard.pendingFarmItemName
    wizard.pendingDungeonId = nil
    wizard.pendingFarmItem = nil
    wizard.pendingFarmItemName = nil
    local d = State.dungeons and State.dungeons[id]
    if d then
        UI.OpenDungeonRun(id, fi, fin)
    elseif UI.CurrentPage() == "groups" then
        UI.Notify("That dungeon is not available for this guild.", true)
    end
end)

UI.RegisterPage("groups", { tab = "groups", create = CreateDungeons, refresh = RefreshDungeons })

local map = FeaturePage("map", "World map",
    "See where every bot is and which zone it is assigned to, right on the world map.")
map.tab = "map"
UI.RegisterPage("map", map)

-------------------------------------------------------------------------------
-- Settings: two views, "Bot behaviour" (the guild's bot settings, UI/Behaviour.lua; needs the server) and "Addon"
-- (this addon's own options; works without a server connection)
-------------------------------------------------------------------------------

local SETTINGS_VIEWS = {
    { key = "behaviour", label = "Bot behaviour" },
    { key = "statweights", label = "Stat weights" },
    { key = "addon", label = "Addon" },
}

local function CreateAddonOptions(parent)
    local f = CreateFrame("Frame", nil, parent)
    local db = GA.db.ui

    local uiHeader = W.Header(f, "Interface")
    uiHeader:SetPoint("TOPLEFT", f, "TOPLEFT", 8, -8)

    local sliderName = W.Name("Slider")
    local slider = CreateFrame("Slider", sliderName, f, "OptionsSliderTemplate")
    slider:SetWidth(200)
    slider:SetHeight(16)
    slider:SetPoint("TOPLEFT", uiHeader, "BOTTOMLEFT", 6, -26)
    slider:SetMinMaxValues(0.7, 1.3)
    slider:SetValueStep(0.05)
    _G[sliderName .. "Low"]:SetText("70%")
    _G[sliderName .. "High"]:SetText("130%")
    slider.label = _G[sliderName .. "Text"]
    local function ScaleLabel(value)
        slider.label:SetText("Window scale: " .. math.floor(value * 100 + 0.5) .. "%")
    end
    slider:SetValue(db.scale or 1)
    ScaleLabel(db.scale or 1)
    slider:SetScript("OnValueChanged", function(self, value)
        ScaleLabel(value)
    end)
    -- apply on release, so the window does not move under the cursor while dragging
    slider:SetScript("OnMouseUp", function(self)
        local value = math.floor(self:GetValue() * 20 + 0.5) / 20
        UI.ApplyScale(value)
    end)
    f.slider = slider

    f.minimap = W.CheckBox(f, "Show the minimap button", function(self)
        UI.SetMinimapButtonShown(W.IsChecked(self))
    end)
    f.minimap:SetPoint("TOPLEFT", slider, "BOTTOMLEFT", -6, -24)
    f.chat = W.CheckBox(f, "Print guild events to the chat window", function(self)
        GA.db.ui.chatEvents = W.IsChecked(self)
    end)
    f.chat:SetPoint("TOPLEFT", f.minimap, "BOTTOMLEFT", 0, -4)
    f.away = W.CheckBox(f, "Show \"While you were away\" after logging in", function(self)
        GA.db.ui.awayPopup = W.IsChecked(self)
    end)
    f.away:SetPoint("TOPLEFT", f.chat, "BOTTOMLEFT", 0, -4)
    f.bugBtn = W.CheckBox(f, "Show \"Report a Bug\" button at top of screen", function(self)
        if UI.SetBugButtonShown then
            UI.SetBugButtonShown(W.IsChecked(self))
        else
            GA.db.ui.bugButtonHide = not W.IsChecked(self)
        end
    end)
    f.bugBtn:SetPoint("TOPLEFT", f.away, "BOTTOMLEFT", 0, -4)
    f.bugShot = W.CheckBox(f, "Take automatic screenshot when clicking \"Report a Bug\"", function(self)
        GA.db.ui.bugAutoScreenshot = W.IsChecked(self)
    end)
    f.bugShot:SetPoint("TOPLEFT", f.bugBtn, "BOTTOMLEFT", 0, -4)

    local connHeader = W.Header(f, "Connection")
    connHeader:SetPoint("TOPLEFT", f.bugShot, "BOTTOMLEFT", 6, -16)
    f.mode = W.Label(f, "", "GameFontHighlight")
    f.mode:SetPoint("TOPLEFT", connHeader, "BOTTOMLEFT", 0, -10)
    f.mode:SetPoint("RIGHT", f, "RIGHT", -10, 0)
    f.version = W.Label(f, "", "GameFontDisableSmall")
    f.version:SetPoint("TOPLEFT", f.mode, "BOTTOMLEFT", 0, -4)
    f.version:SetPoint("RIGHT", f, "RIGHT", -10, 0)

    f.reconnect = W.Button(f, "Reconnect", 110, 22, function()
        GA.Protocol.Connect(true)
    end)
    f.reconnect:SetPoint("TOPLEFT", f.version, "BOTTOMLEFT", 0, -12)
    f.demo = W.Button(f, "Start demo mode", 140, 22, function()
        if GA.MockServer.IsEnabled() then
            GA.MockServer.Disable()
        else
            GA.MockServer.Enable()
        end
    end)
    f.demo:SetPoint("LEFT", f.reconnect, "RIGHT", 6, 0)
    f.resetDemo = W.Button(f, "Reset demo guild", 130, 22, function()
        UI.Confirm("Reset the demo guild? All simulated progress is lost.", function()
            GA.MockServer.Reset()
        end)
    end)
    f.resetDemo:SetPoint("LEFT", f.demo, "RIGHT", 6, 0)
    f.demoHint = W.Label(f, "Demo commands: /ga mock renown <n> adds renown, /ga mock away simulates an offline window.",
        "GameFontDisableSmall")
    f.demoHint:SetPoint("TOPLEFT", f.reconnect, "BOTTOMLEFT", 0, -10)
    f.demoHint:SetPoint("RIGHT", f, "RIGHT", -10, 0)
    f.demoHint:SetHeight(28)
    f.demoHint:SetJustifyV("TOP")

    f.debug = W.CheckBox(f, "Protocol debug output in chat", function(self)
        GA.db.debug = W.IsChecked(self)
    end)
    f.debug:SetPoint("TOPLEFT", f.demoHint, "BOTTOMLEFT", -4, -12)
    return f
end

local function CreateSettings(parent)
    local page = CreateFrame("Frame", nil, parent)
    page.viewButtons = {}
    for i, view in ipairs(SETTINGS_VIEWS) do
        local button = W.Button(page, view.label, 120, 22, function()
            GA.db.ui.settingsView = view.key
            UI.RequestRefresh()
        end)
        if i == 1 then
            button:SetPoint("TOPLEFT", page, "TOPLEFT", 6, -4)
        else
            button:SetPoint("LEFT", page.viewButtons[i - 1], "RIGHT", 4, 0)
        end
        button.viewKey = view.key
        page.viewButtons[i] = button
    end
    page.behaviour = UI.CreateBehaviourPanel(page, {
        scope = function()
            return 0
        end,
        intro = "How your guild's bots play. A value set here holds for every bot of the guild; a bot can have its own "
            .. "in its Behaviour tab (Roster, the bot). Hover a setting for what it does.",
    })
    page.behaviour:SetPoint("TOPLEFT", page, "TOPLEFT", 0, -30)
    page.behaviour:SetPoint("BOTTOMRIGHT", page, "BOTTOMRIGHT", 0, 0)
    page.statweights = UI.CreateStatWeightsPanel(page, {
        scope = function()
            return 0
        end,
        guildMode = true,
        intro = "Gear stat weights per class & specialization (shared by loot rolls, guild storage, vendors, and equipping). "
            .. "Values set here apply to the whole guild; individual bots can override them in Bot detail > Behaviour > Stat weights.",
    })
    page.statweights:SetPoint("TOPLEFT", page, "TOPLEFT", 0, -30)
    page.statweights:SetPoint("BOTTOMRIGHT", page, "BOTTOMRIGHT", 0, 0)
    page.addon = CreateAddonOptions(page)
    page.addon:SetPoint("TOPLEFT", page, "TOPLEFT", 0, -30)
    page.addon:SetPoint("BOTTOMRIGHT", page, "BOTTOMRIGHT", 0, 0)
    return page
end

local MODE_TEXT = {
    connected = "|cff40ff40connected|r",
    connecting = "|cffffd100connecting...|r",
    failed = "|cffff4040no answer|r",
    missing = "|cffff4040server module not installed|r",
    badversion = "|cffff4040addon too old|r",
    idle = "|cff9d9d9dwaiting|r",
}

local function RefreshAddonOptions(f)
    local db = GA.db.ui
    f.minimap:SetChecked(not db.minimapHide)
    f.chat:SetChecked(db.chatEvents)
    f.away:SetChecked(db.awayPopup)
    f.bugBtn:SetChecked(not db.bugButtonHide)
    f.bugShot:SetChecked(db.bugAutoScreenshot ~= false)
    f.debug:SetChecked(GA.db.debug)
    local source = State.mode == "mock" and "Demo mode (simulated server)" or "Live server"
    f.mode:SetText(source .. ": " .. (MODE_TEXT[State.connection] or State.connection))
    f.version:SetText(string.format("Addon %s, protocol v%d%s", GA.VERSION, GA.PROTOCOL_VERSION,
        State.server.srv and (", server " .. State.server.srv) or ""))
    f.demo:SetText(GA.MockServer.IsEnabled() and "Leave demo mode" or "Start demo mode")
    W.SetEnabled(f.resetDemo, GA.MockServer.IsEnabled())
end

local function RefreshSettings(page)
    local raw = GA.db.ui.settingsView
    local view = (raw == "addon" or raw == "statweights") and raw or "behaviour"
    for _, button in ipairs(page.viewButtons) do
        if button.viewKey == view then
            button:LockHighlight()
        else
            button:UnlockHighlight()
        end
    end
    if view == "addon" then
        page.behaviour:Hide()
        page.statweights:Hide()
        page.addon:Show()
        RefreshAddonOptions(page.addon)
    elseif view == "statweights" then
        page.behaviour:Hide()
        page.addon:Hide()
        page.statweights:Show()
        UI.RefreshStatWeightsPanel(page.statweights)
    else
        page.statweights:Hide()
        page.addon:Hide()
        page.behaviour:Show()
        UI.RefreshBehaviourPanel(page.behaviour)
    end
end

-- The view of the Settings tab ("behaviour" or "addon"), for /ga and the tests.
function UI.ShowSettingsView(view)
    GA.db.ui.settingsView = view
    UI.ShowPage("settings")
    UI.RequestRefresh()
end

UI.RegisterPage("settings", { tab = "settings", create = CreateSettings, refresh = RefreshSettings, offline = true })

-------------------------------------------------------------------------------
-- Event notifications in chat
-------------------------------------------------------------------------------

-- Only milestones go to chat; quests, orders and info stay in the event feed.
local CHAT_EVENTS = {
    LEVEL_UP = true, DEATH = true, ZONE_CHANGE = true, ZONE_DONE = true, PROF_UP = true,
    RENOWN_LEVEL = true, UNLOCK = true, RECRUIT = true, DISMISS = true, CONTROL = true, ACHIEVEMENT = true, MILESTONE = true, PERK = true, GEAR = true,
}

GA.On("EVENT", function(event)
    if GA.db and GA.db.ui.chatEvents and event.msg and CHAT_EVENTS[event.type] then
        DEFAULT_CHAT_FRAME:AddMessage("|cff33ff99[GA]|r " .. (Data.EVENT_COLORS[event.type] or "") .. event.msg .. "|r")
    end
end)
