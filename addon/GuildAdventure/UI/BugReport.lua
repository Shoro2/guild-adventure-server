-- In-game bug reporter: always-visible "Report a Bug" top button next to the control bar,
-- background Lua error / UI error / system message capture, optional automatic screenshot before
-- opening the dialog, instant live snapshot freeze (GADV BUG_SNAPSHOT), fast category/subcategory
-- form with acute (+10m logs) vs past-day (+incident picker) selection, and copyable .zip path result.

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local Data = GA.Data
local State = GA.State

-------------------------------------------------------------------------------
-- Categories and subcategories (shared contract with BugReportService.cpp)
-------------------------------------------------------------------------------

UI.BUG_CATEGORIES = {
    {
        key = "bot", label = "Bot Issue",
        subs = {
            { key = "combat", label = "Combat" },
            { key = "pathing", label = "Pathing" },
            { key = "travel", label = "Travel / Transport" },
            { key = "quest", label = "Quest" },
            { key = "gear_talents", label = "Gear / Talents" },
            { key = "fight_profile", label = "Fight Profile" },
            { key = "order", label = "Order" },
            { key = "profession", label = "Profession" },
            { key = "survival", label = "Rest / Survival" },
            { key = "squad", label = "Squad / Partner" },
            { key = "loot_bags", label = "Bags / Loot / Vendor" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "npc", label = "NPC Issue",
        subs = {
            { key = "evading", label = "Evading Mob" },
            { key = "balance", label = "Balance" },
            { key = "loot", label = "Loot" },
            { key = "spawn", label = "Spawn / Underground" },
            { key = "interaction", label = "Vendor / Trainer / Gossip" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "item", label = "Item Issue",
        subs = {
            { key = "model", label = "Model / Visual" },
            { key = "function", label = "Function / Use" },
            { key = "loot_storage", label = "Loot / Storage Rule" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "quest", label = "Quest Issue",
        subs = {
            { key = "function", label = "Quest Mechanics" },
            { key = "accept_turnin", label = "Won't Accept / Turn In" },
            { key = "objective", label = "Objective / Item / Object" },
            { key = "escort_event", label = "Escort / Scripted Event" },
            { key = "blocked_skipped", label = "Blocked / Skipped" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "guild", label = "Guild Issue",
        subs = {
            { key = "setting", label = "Settings" },
            { key = "order", label = "Orders / Queue" },
            { key = "progression", label = "Progression / Unlocks" },
            { key = "achievements", label = "Achievements" },
            { key = "perks", label = "Perks" },
            { key = "storage", label = "Storage" },
            { key = "economy", label = "Bank / Tax / AH / Shop" },
            { key = "craft_orders", label = "Craft / Farm Orders" },
            { key = "bounties_inbox", label = "Bounties / Inbox" },
            { key = "roster_offline", label = "Roster / Offline" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "dungeon", label = "Dungeon / Raid",
        subs = {
            { key = "encounter", label = "Encounter / Boss" },
            { key = "pathing", label = "Pathing" },
            { key = "group_instance", label = "Group / Teleport / Lock" },
            { key = "event_door", label = "Event / Door / Object" },
            { key = "roles_prep", label = "Roles / Gear / Buffs" },
            { key = "wipe_recovery", label = "Wipe / Resurrection" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "ui", label = "UI / Addon",
        subs = {
            { key = "layout", label = "Display / Layout" },
            { key = "action", label = "Button / Action Broken" },
            { key = "lua_error", label = "Lua Error" },
            { key = "stale_data", label = "Stale / Wrong Info" },
            { key = "fight_editor", label = "Fight Profile Editor" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "control", label = "Take Control",
        subs = {
            { key = "swap", label = "Swap Failed / Stuck" },
            { key = "watch", label = "Watch Mode" },
            { key = "controls_locked", label = "Controls Locked" },
            { key = "loading_dc", label = "Loading / Disconnect" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "perf", label = "Performance",
        subs = {
            { key = "server_lag", label = "Server Lag / Ticks" },
            { key = "client_fps", label = "Client FPS / Stutter" },
            { key = "disconnect", label = "Disconnect" },
            { key = "crash", label = "Crash" },
            { key = "other", label = "Other" },
        },
    },
    {
        key = "other", label = "Other",
        subs = {
            { key = "other", label = "Other" },
        },
    },
}

local TIME_SLOTS = {
    { key = "all", label = "Full day" },
    { key = "morning", label = "Morning (06-12)" },
    { key = "afternoon", label = "Afternoon (12-18)" },
    { key = "evening", label = "Evening (18-24)" },
    { key = "night", label = "Night (00-06)" },
}

local FREQUENCIES = {
    { key = "once", label = "Once" },
    { key = "sometimes", label = "Sometimes" },
    { key = "always", label = "Always" },
}

local QUICK_TAGS = {
    { key = "stuck", label = "Stuck" },
    { key = "died", label = "Died" },
    { key = "idle", label = "Idle" },
    { key = "wrong_target", label = "Wrong target" },
}

local function FindCategory(key)
    for _, c in ipairs(UI.BUG_CATEGORIES) do
        if c.key == key then
            return c
        end
    end
    return nil
end

-------------------------------------------------------------------------------
-- Background client telemetry capture (Lua errors + UI/system messages)
-------------------------------------------------------------------------------

local MAX_LUA_ERRORS = 20
local MAX_MESSAGES = 30
local luaErrors = {}
local recentMessages = {}
local errorHandlerHooked = false

local function RecordLuaError(msg)
    local text = tostring(msg or "")
    if text == "" then
        return
    end
    if string.len(text) > 260 then
        text = string.sub(text, 1, 257) .. "..."
    end
    text = string.gsub(text, "[\r\n]+", " | ")
    local stamp = date("%H:%M:%S")
    -- Deduplicate consecutive identical errors with a repeat counter.
    local last = luaErrors[#luaErrors]
    if last and last.raw == text then
        last.count = last.count + 1
        last.ts = stamp
        return
    end
    luaErrors[#luaErrors + 1] = { ts = stamp, raw = text, count = 1 }
    while #luaErrors > MAX_LUA_ERRORS do
        table.remove(luaErrors, 1)
    end
end

local function RecordClientMessage(kind, msg)
    local text = tostring(msg or "")
    if text == "" then
        return
    end
    if string.len(text) > 160 then
        text = string.sub(text, 1, 157) .. "..."
    end
    text = string.gsub(text, "[\r\n]+", " ")
    recentMessages[#recentMessages + 1] = string.format("[%s %s] %s", date("%H:%M:%S"), kind, text)
    while #recentMessages > MAX_MESSAGES do
        table.remove(recentMessages, 1)
    end
end

local function FormatLuaErrors(maxChars)
    local out, total = {}, 0
    for i = #luaErrors, 1, -1 do
        local e = luaErrors[i]
        local line = string.format("[%s]%s %s", e.ts, e.count > 1 and (" (x" .. e.count .. ")") or "", e.raw)
        if total + string.len(line) + 1 > maxChars then
            break
        end
        table.insert(out, 1, line)
        total = total + string.len(line) + 1
    end
    return table.concat(out, "\n")
end

local function FormatRecentMessages(maxChars)
    local out, total = {}, 0
    for i = #recentMessages, 1, -1 do
        local line = recentMessages[i]
        if total + string.len(line) + 1 > maxChars then
            break
        end
        table.insert(out, 1, line)
        total = total + string.len(line) + 1
    end
    return table.concat(out, "\n")
end

local function HookErrorHandler()
    if errorHandlerHooked then
        return
    end
    if type(seterrorhandler) ~= "function" or type(geterrorhandler) ~= "function" then
        return
    end
    errorHandlerHooked = true
    local prev = geterrorhandler()
    seterrorhandler(function(err, ...)
        pcall(RecordLuaError, err)
        if prev then
            return prev(err, ...)
        end
    end)
end

local captureFrame = CreateFrame("Frame")
captureFrame:RegisterEvent("UI_ERROR_MESSAGE")
captureFrame:RegisterEvent("CHAT_MSG_SYSTEM")
captureFrame:SetScript("OnEvent", function(_, event, msg)
    if event == "UI_ERROR_MESSAGE" then
        RecordClientMessage("UI_ERR", msg)
    elseif event == "CHAT_MSG_SYSTEM" then
        RecordClientMessage("SYS", msg)
    end
end)

GA.On("ERROR", function(code, msg, reason)
    RecordClientMessage("GADV_ERR", tostring(code or "") .. ": " .. tostring(msg or "") .. (reason and (" (" .. tostring(reason) .. ")") or ""))
end)
GA.On("NOTICE", function(msg, kind)
    RecordClientMessage("GA_" .. string.upper(tostring(kind or "INFO")), msg)
end)

-- Helper exposed for offline tests.
function UI.RecordBugLuaError(msg)
    RecordLuaError(msg)
end

function UI.BugCapturedErrorCount()
    return #luaErrors
end

-------------------------------------------------------------------------------
-- Client state snapshot helpers
-------------------------------------------------------------------------------

local function ParsePlayerLowGuid(hex)
    if type(hex) ~= "string" then
        return 0
    end
    local low = string.match(hex, "([0-9a-fA-F]+)$")
    if not low then
        return 0
    end
    if string.len(low) > 8 then
        low = string.sub(low, -8)
    end
    return tonumber(low, 16) or 0
end

local function SafeCall(fn, ...)
    if type(fn) ~= "function" then
        return nil
    end
    local ok, a, b, c, d, e = pcall(fn, ...)
    if ok then
        return a, b, c, d, e
    end
    return nil
end

local function CollectClientBuild()
    local ver, build, bdate, toc = SafeCall(GetBuildInfo)
    local locale = SafeCall(GetLocale) or "?"
    return string.format("wow=%s build=%s date=%s toc=%s locale=%s addon=%s",
        tostring(ver or "3.3.5a"), tostring(build or "?"), tostring(bdate or "?"),
        tostring(toc or "30300"), tostring(locale), tostring(GA.VERSION or "?"))
end

local function CollectClientUi()
    local fps = SafeCall(GetFramerate)
    local _, _, lat = SafeCall(GetNetStats)
    local page = UI.CurrentPage and UI.CurrentPage() or "closed"
    local barShown = _G.GuildAdventureControlBar and _G.GuildAdventureControlBar:IsShown() and "1" or "0"
    local watch = State.IsWatching() and "1" or "0"
    local zone = SafeCall(GetRealZoneText) or ""
    local subzone = SafeCall(GetSubZoneText) or ""
    return string.format("page=%s bar=%s watch=%s fps=%d lat=%d zone=%s/%s",
        tostring(page), barShown, watch, math.floor((fps or 0) + 0.5), tonumber(lat) or 0,
        tostring(zone), tostring(subzone))
end

local function CollectEnabledAddons()
    local n = SafeCall(GetNumAddOns)
    if not n or n <= 0 then
        return GA.ADDON_NAME
    end
    local list, total = {}, 0
    for i = 1, n do
        local name, _, _, enabled = SafeCall(GetAddOnInfo, i)
        if name and enabled then
            if total + string.len(name) + 1 > 560 then
                list[#list + 1] = "..."
                break
            end
            list[#list + 1] = name
            total = total + string.len(name) + 1
        end
    end
    return table.concat(list, ",")
end

local function CollectUnitSummary(unit)
    local name = SafeCall(UnitName, unit)
    if not name or name == "" then
        return nil
    end
    local guid = SafeCall(UnitGUID, unit) or ""
    local lvl = SafeCall(UnitLevel, unit) or 0
    local hp = SafeCall(UnitHealth, unit) or 0
    local hpMax = SafeCall(UnitHealthMax, unit) or 0
    local pct = (hpMax > 0) and math.floor((hp * 100) / hpMax + 0.5) or 0
    return { name = name, guid = guid, lvl = lvl, hpPct = pct, lowGuid = ParsePlayerLowGuid(guid) }
end

local function CollectPlayerQuests()
    local out = {}
    local n = SafeCall(GetNumQuestLogEntries)
    if not n or n <= 0 then
        return out
    end
    for i = 1, n do
        local title, level, _, _, isHeader = SafeCall(GetQuestLogTitle, i)
        if title and not isHeader then
            local link = SafeCall(GetQuestLink, i)
            local qid = link and tonumber(string.match(link, "quest:(%d+)")) or 0
            if qid and qid > 0 then
                out[#out + 1] = { id = qid, title = title, level = level or 0 }
            end
        end
    end
    return out
end

local function ResolveTargetedGuildBotGuid(targetInfo)
    if not targetInfo then
        return 0
    end
    if targetInfo.lowGuid and targetInfo.lowGuid > 0 and State.GetBot(targetInfo.lowGuid) then
        return targetInfo.lowGuid
    end
    if State.leader and State.leader.n == targetInfo.name and State.leader.g then
        return State.leader.g
    end
    for g, bot in pairs(State.bots) do
        if bot.n == targetInfo.name then
            return g
        end
    end
    return 0
end

-------------------------------------------------------------------------------
-- Form state & draft persistence
-------------------------------------------------------------------------------

local form = {
    cat = nil,
    sub = nil,
    when = "now", -- "now" | "past"
    day = "",
    slot = "all",
    incidentId = 0,
    botGuid = 0,
    questId = 0,
    itemEntry = 0,
    itemLabel = "",
    dungeonId = 0,
    freq = "",
    tags = {},
    desc = "",
    expected = "",
    screenshotNote = "",
    screenshotTaken = false,
    includeScreenshot = true,
    screenshotAt = 0,
    snapshotId = 0,
    capturedAt = 0,
    clientTarget = nil,
    clientMouseover = nil,
    clientBuild = "",
    clientUi = "",
    clientAddons = "",
    clientQuests = {},
    submitting = false,
    savedResult = nil, -- non-nil when showing confirmation view
}

UI.BugForm = form -- exposed for offline tests

local topButton
local dialog
local openTimer

local function SaveDraft()
    if not GA.db or (form.savedResult and form.savedResult.ok) then
        return
    end
    if not form.cat and not form.sub and form.desc == "" and form.expected == "" and form.freq == "" and form.when == "now" then
        GA.db.bugDraft = nil
        return
    end
    GA.db.bugDraft = {
        cat = form.cat,
        sub = form.sub,
        when = form.when,
        day = form.day,
        slot = form.slot,
        desc = form.desc,
        expected = form.expected,
        freq = form.freq,
    }
end

local function RestoreDraft()
    local d = GA.db and GA.db.bugDraft
    if not d then
        return
    end
    if d.cat and FindCategory(d.cat) then
        form.cat = d.cat
        form.sub = d.sub
    end
    if d.when == "now" or d.when == "past" then
        form.when = d.when
    end
    if type(d.day) == "string" then
        form.day = d.day
    end
    if type(d.slot) == "string" and d.slot ~= "" then
        form.slot = d.slot
    end
    if type(d.desc) == "string" then
        form.desc = d.desc
    end
    if type(d.expected) == "string" then
        form.expected = d.expected
    end
    if type(d.freq) == "string" then
        form.freq = d.freq
    end
end

local function ResetForm()
    form.cat = nil
    form.sub = nil
    form.when = "now"
    form.day = ""
    form.slot = "all"
    form.incidentId = 0
    form.questId = 0
    form.itemEntry = 0
    form.itemLabel = ""
    form.dungeonId = 0
    form.freq = ""
    form.tags = {}
    form.desc = ""
    form.expected = ""
    form.errorMsg = ""
    form.savedResult = nil
    form.submitting = false
end

local function ClearDraft()
    ResetForm()
    if GA.db then
        GA.db.bugDraft = nil
    end
end

local function SetFormEditTexts(d, desc, expected)
    desc = desc or ""
    expected = expected or ""
    d.descBox.edit.gaIgnoreDraftText = desc
    d.descBox.edit:SetText(desc)
    d.expEdit.gaIgnoreDraftText = expected
    d.expEdit:SetText(expected)
end

local function CaptureClientContext()
    form.clientTarget = CollectUnitSummary("target")
    form.clientMouseover = CollectUnitSummary("mouseover")
    form.clientBuild = CollectClientBuild()
    form.clientUi = CollectClientUi()
    form.clientAddons = CollectEnabledAddons()
    form.clientQuests = CollectPlayerQuests()

    -- Pre-select affected bot: targeted guild member -> controlled/watched bot -> leader.
    local tg = ResolveTargetedGuildBotGuid(form.clientTarget)
    if tg > 0 then
        form.botGuid = tg
    elseif State.control and State.control.g then
        form.botGuid = State.control.g
    elseif State.leader and State.leader.g then
        form.botGuid = State.leader.g
    end

    -- Pre-select active dungeon run if one is ongoing.
    if State.dungeonRuns and #State.dungeonRuns > 0 then
        form.dungeonId = State.dungeonRuns[1].d or 0
    end
end

local function RequestServerSnapshot()
    if not State.IsConnected() then
        return
    end
    local tg = ResolveTargetedGuildBotGuid(form.clientTarget)
    GA.Protocol.BugSnapshot({
        tg = tg > 0 and tg or nil,
        tn = form.clientTarget and form.clientTarget.name or nil,
        tguid = form.clientTarget and form.clientTarget.guid or nil,
        mn = form.clientMouseover and form.clientMouseover.name or nil,
        mguid = form.clientMouseover and form.clientMouseover.guid or nil,
        tab = UI.CurrentPage and UI.CurrentPage() or nil,
    })
end

-------------------------------------------------------------------------------
-- Always-visible top button next to GuildAdventureControlBar
-------------------------------------------------------------------------------

local function SaveTopButtonPosition(btn)
    local point, _, relPoint, x, y = btn:GetPoint()
    if GA.db and GA.db.ui then
        GA.db.ui.bugButtonPoint = { point, relPoint, x, y }
    end
end

local function CreateTopButton()
    if topButton then
        return topButton
    end
    local b = CreateFrame("Button", "GuildAdventureBugButton", UIParent)
    b:SetWidth(108)
    b:SetHeight(24)
    local p = GA.db and GA.db.ui and GA.db.ui.bugButtonPoint
    if p then
        b:SetPoint(p[1], UIParent, p[2], p[3], p[4])
    else
        -- ControlBar is width 440 centered at TOP (0, -12), so right edge is +220.
        -- Place Report a Bug cleanly to its right with an 8px gap (+228..+336, center +282).
        b:SetPoint("TOP", UIParent, "TOP", 282, -12)
    end
    b:SetFrameStrata("HIGH")
    b:SetToplevel(true)
    b:SetClampedToScreen(true)
    b:SetBackdrop(W.BACKDROP_PANEL)
    b:SetBackdropColor(0.18, 0.04, 0.04, 0.85)
    b:SetBackdropBorderColor(0.95, 0.35, 0.25, 1)
    b:EnableMouse(true)
    b:SetMovable(true)
    b:RegisterForDrag("LeftButton")
    b:RegisterForClicks("LeftButtonUp")

    local icon = b:CreateTexture(nil, "ARTWORK")
    icon:SetWidth(14)
    icon:SetHeight(14)
    icon:SetPoint("LEFT", b, "LEFT", 6, 0)
    icon:SetTexture("Interface\\Icons\\INV_Misc_QuestionMark")
    b.icon = icon

    local label = W.Label(b, "Report a Bug", "GameFontHighlightSmall", "LEFT")
    label:SetPoint("LEFT", icon, "RIGHT", 4, 0)
    label:SetTextColor(1, 0.86, 0.82)
    b.label = label

    b:SetScript("OnEnter", function(self)
        self:SetBackdropColor(0.32, 0.08, 0.06, 0.95)
        GameTooltip:SetOwner(self, "ANCHOR_BOTTOM")
        GameTooltip:SetText("Report a Bug", 1, 0.82, 0)
        GameTooltip:AddLine("Freezes a snapshot of your bots & logs and saves a shareable .zip file.", 0.9, 0.9, 0.9, 1)
        GameTooltip:AddLine("Drag to move. Hide in Settings > Addon. Slash: /ga bug", 0.65, 0.65, 0.65, 1)
        GameTooltip:Show()
    end)
    b:SetScript("OnLeave", function(self)
        self:SetBackdropColor(0.18, 0.04, 0.04, 0.85)
        GameTooltip:Hide()
    end)
    b:SetScript("OnDragStart", function(self)
        self.gaDragging = true
        self:StartMoving()
    end)
    b:SetScript("OnDragStop", function(self)
        self:StopMovingOrSizing()
        SaveTopButtonPosition(self)
        GA.After(0.05, function()
            self.gaDragging = false
        end)
    end)
    b:SetScript("OnClick", function(self)
        if self.gaDragging then
            return
        end
        UI.OpenBugReport()
    end)

    topButton = b
    UI.UpdateBugButton()
    return b
end

function UI.UpdateBugButton()
    if not topButton then
        return
    end
    local hide = GA.db and GA.db.ui and GA.db.ui.bugButtonHide
    if hide then
        topButton:Hide()
    else
        topButton:Show()
    end
end

function UI.SetBugButtonShown(show)
    if GA.db and GA.db.ui then
        GA.db.ui.bugButtonHide = not show
    end
    UI.UpdateBugButton()
end

-------------------------------------------------------------------------------
-- Bug Report Modal Dialog
-------------------------------------------------------------------------------

local function SetToggleStyle(btn, active)
    if active then
        btn:LockHighlight()
    else
        btn:UnlockHighlight()
    end
end

local function CreateMultilineInput(parent, width, height, maxLetters, onChange)
    local box = W.Panel(parent, 0.65)
    box:SetWidth(width)
    box:SetHeight(height)

    local scroll = CreateFrame("ScrollFrame", W.Name("BugScroll"), box)
    scroll:SetPoint("TOPLEFT", box, "TOPLEFT", 6, -6)
    scroll:SetPoint("BOTTOMRIGHT", box, "BOTTOMRIGHT", -6, 6)
    scroll:EnableMouseWheel(true)

    local eb = CreateFrame("EditBox", W.Name("BugEdit"), scroll)
    eb:SetMultiLine(true)
    eb:SetAutoFocus(false)
    eb:SetFontObject(ChatFontNormal)
    eb:SetWidth(width - 16)
    eb:SetHeight(height - 12)
    eb:SetMaxLetters(maxLetters or 1800)
    eb:SetScript("OnEscapePressed", function(self)
        self:ClearFocus()
    end)
    eb:HookScript("OnEditFocusGained", function(self)
        self.gaFocused = true
    end)
    eb:HookScript("OnEditFocusLost", function(self)
        self.gaFocused = false
    end)
    eb:SetScript("OnTextChanged", function(self)
        if onChange then
            onChange(self:GetText() or "")
        end
    end)

    scroll:SetScrollChild(eb)
    scroll:SetScript("OnMouseWheel", function(self, delta)
        local cur = self:GetVerticalScroll() or 0
        local nxt = math.max(0, cur - delta * 18)
        self:SetVerticalScroll(nxt)
    end)
    box:EnableMouse(true)
    box:SetScript("OnMouseDown", function()
        eb:SetFocus()
    end)

    box.edit = eb
    box.scroll = scroll
    return box
end

local function CharacterLabel(guid)
    if not guid or guid == 0 then
        return "All / Whole Guild"
    end
    if State.leader and State.leader.g == guid then
        return (State.leader.n or "Leader") .. " (Leader)"
    end
    local bot = State.GetBot(guid)
    if bot then
        return Data.ClassColorCode(bot.class) .. (bot.n or "?") .. "|r (Lv " .. (bot.lvl or "?") .. ")"
    end
    return "Char #" .. tostring(guid)
end

local function IncidentDate(ts)
    if not ts or ts <= 0 then
        return ""
    end
    return date("%Y-%m-%d", ts)
end

local function IncidentLabel(inc)
    if not inc then
        return "None (optional)"
    end
    local tm = inc.t and date("%H:%M", inc.t) or "?"
    local tag = (inc.tag and inc.tag ~= "") and inc.tag or (inc.k or "incident")
    return string.format("%s %s - %s (%s)", tm, inc.bn or "?", tag, inc.zn or "?")
end

local function RefreshDialog()
    if not dialog or not dialog:IsShown() then
        return
    end

    -- Confirmation view vs Form view
    if form.savedResult then
        dialog.formGroup:Hide()
        dialog.resultGroup:Show()
        local res = form.savedResult
        if res.ok then
            dialog.resTitle:SetText("|cff40ff40Bug Report Saved!|r")
            local where = res.isLocalhost and "Saved locally on your PC:" or "Saved on the server as:"
            dialog.resMeta:SetText(string.format("%s  (%d KB, %d log lines attached)", where, res.kb or 0, res.logs or 0))
            dialog.resPath:SetText(res.path or res.file or "")
            dialog.resPath:HighlightText()
            dialog.resPath:SetFocus()
            local hint = "Press Ctrl+C to copy the path above, then drag & drop this .zip file into Discord or send it to the developer."
            if res.shotInc then
                hint = hint .. "\n|cff40ff40Screenshot:|r The automatic screenshot was packed directly into this .zip archive."
            elseif res.shotDel then
                hint = hint .. "\n|cffaaaaaaScreenshot:|r The automatic screenshot was excluded and deleted."
            elseif form.includeScreenshot and form.screenshotNote ~= "" then
                hint = hint .. "\n|cffffd100Note:|r An automatic screenshot was also saved in your WoW Screenshots folder — feel free to attach it too!"
            end
            dialog.resHint:SetText(hint)
        else
            dialog.resTitle:SetText("|cffff4040Could not save Bug Report|r")
            dialog.resMeta:SetText(res.err or "Unknown error.")
            dialog.resPath:SetText("")
            dialog.resHint:SetText("Your draft is still preserved. Check server permissions or try again.")
        end
        return
    end

    dialog.resultGroup:Hide()
    dialog.formGroup:Show()

    -- Snapshot badge
    local snap = State.bugReport and State.bugReport.snapshot
    if snap and snap.id and snap.id > 0 then
        form.snapshotId = snap.id
        form.capturedAt = snap.at or time()
        dialog.snapLabel:SetText("|cff40ff40Snapshot #" .. tostring(snap.id) .. " frozen at " .. date("%H:%M:%S", form.capturedAt) .. "|r")
    elseif State.IsConnected() then
        dialog.snapLabel:SetText("|cffffd100Capturing live snapshot...|r")
    else
        dialog.snapLabel:SetText("|cffff6666Not connected — draft only (connect to save .zip)|r")
    end

    -- 1. Category buttons
    for _, btn in ipairs(dialog.catButtons) do
        SetToggleStyle(btn, form.cat == btn.catKey)
    end

    -- 2. Subcategory buttons
    local catDef = form.cat and FindCategory(form.cat)
    local subs = catDef and catDef.subs or {}
    if catDef then
        dialog.subHint:Hide()
    else
        dialog.subHint:Show()
    end
    for i, btn in ipairs(dialog.subButtons) do
        local sub = subs[i]
        if sub then
            btn.subKey = sub.key
            btn:SetText(sub.label)
            SetToggleStyle(btn, form.sub == sub.key)
            btn:Show()
        else
            btn:Hide()
        end
    end

    -- 3. Timing buttons & Past controls
    SetToggleStyle(dialog.nowBtn, form.when == "now")
    SetToggleStyle(dialog.pastBtn, form.when == "past")
    if form.when == "past" then
        dialog.pastRow:Show()
        local days = (snap and snap.days) or {}
        if form.day == "" then
            form.day = days[1] or date("%Y-%m-%d")
        end
        dialog.dayDD:SetSelected(form.day, form.day)
        local slotLabel = "Full day"
        for _, s in ipairs(TIME_SLOTS) do
            if s.key == form.slot then
                slotLabel = s.label
            end
        end
        dialog.slotDD:SetSelected(form.slot, slotLabel)
        local incObj = nil
        for _, inc in ipairs((State.bugReport and State.bugReport.incidents) or {}) do
            if inc.id == form.incidentId then
                incObj = inc
                break
            end
        end
        dialog.incDD:SetSelected(form.incidentId, IncidentLabel(incObj))
    else
        dialog.pastRow:Hide()
    end

    -- 4. Context row (Character + category-specific target/quest/item/dungeon)
    dialog.botDD:SetSelected(form.botGuid, CharacterLabel(form.botGuid))

    if form.cat ~= "npc" then dialog.npcCtx:Hide() end
    if form.cat ~= "quest" then dialog.questCtx:Hide() end
    if form.cat ~= "item" then dialog.itemCtx:Hide() end
    if form.cat ~= "dungeon" then dialog.dungeonCtx:Hide() end

    if form.cat == "npc" then
        dialog.npcCtx:Show()
        local tname = (snap and snap.tn and snap.tn ~= "" and snap.tn) or (form.clientTarget and form.clientTarget.name) or "None"
        local tentry = (snap and snap.te) or 0
        dialog.npcLabel:SetText("Target: |cffffffff" .. tname .. "|r" .. (tentry > 0 and (" [" .. tentry .. "]") or ""))
    elseif form.cat == "quest" then
        dialog.questCtx:Show()
        local qText = form.questId > 0 and ("Quest #" .. tostring(form.questId)) or "Pick active quest..."
        for _, q in ipairs(form.clientQuests) do
            if q.id == form.questId then
                qText = "[" .. q.id .. "] " .. q.title
                break
            end
        end
        dialog.questDD:SetSelected(form.questId, qText)
        W.SetEditText(dialog.questEdit, form.questId > 0 and tostring(form.questId) or "")
    elseif form.cat == "item" then
        dialog.itemCtx:Show()
        W.SetEditText(dialog.itemEdit, form.itemEntry > 0 and tostring(form.itemEntry) or "")
        dialog.itemName:SetText(form.itemLabel ~= "" and form.itemLabel or "|cff9d9d9dShift-click item or enter ID|r")
    elseif form.cat == "dungeon" then
        dialog.dungeonCtx:Show()
        local d = form.dungeonId > 0 and State.dungeons and State.dungeons[form.dungeonId]
        dialog.dungeonDD:SetSelected(form.dungeonId, d and d.n or (form.dungeonId > 0 and ("Dungeon #" .. form.dungeonId) or "Pick dungeon / raid..."))
    end

    -- 5. Optional pills (text EditBoxes are synced on Open/Clear so background refreshes never clobber typing)
    for _, btn in ipairs(dialog.freqButtons) do
        SetToggleStyle(btn, form.freq == btn.freqKey)
    end
    for _, cb in ipairs(dialog.tagBoxes) do
        cb:SetChecked(form.tags[cb.tagKey] == true)
    end

    -- Include screenshot checkbox
    if dialog.includeShotBox then
        local autoEnabled = (not GA.db) or (not GA.db.ui) or (GA.db.ui.bugAutoScreenshot ~= false)
        if form.screenshotTaken then
            W.SetEnabled(dialog.includeShotBox, true)
            dialog.includeShotBox:SetChecked(form.includeScreenshot == true)
            if dialog.includeShotBox.label then
                dialog.includeShotBox.label:SetText("Include screenshot")
                dialog.includeShotBox.label:SetTextColor(1, 0.82, 0)
            end
        else
            W.SetEnabled(dialog.includeShotBox, false)
            dialog.includeShotBox:SetChecked(false)
            if dialog.includeShotBox.label then
                dialog.includeShotBox.label:SetText(autoEnabled and "Include screenshot (none taken)" or "Include screenshot (disabled in Settings > Addon)")
                dialog.includeShotBox.label:SetTextColor(0.55, 0.55, 0.55)
            end
        end
    end

    -- Footer status & Submit button state
    local parts = {}
    if #luaErrors > 0 then
        parts[#parts + 1] = "|cffff8844" .. #luaErrors .. " Lua error(s)|r"
    else
        parts[#parts + 1] = "0 Lua errors"
    end
    if form.screenshotTaken then
        if form.includeScreenshot then
            parts[#parts + 1] = "Screenshot included"
        else
            parts[#parts + 1] = "|cffffaa44Screenshot will be deleted|r"
        end
    end
    if form.submitting then
        dialog.footerStatus:SetText("|cffffd100Building bug report .zip archive...|r")
    elseif form.errorMsg and form.errorMsg ~= "" then
        dialog.footerStatus:SetText("|cffff5555" .. form.errorMsg .. "|r")
    else
        dialog.footerStatus:SetText("|cffaaaaaa" .. table.concat(parts, "  •  ") .. "|r")
    end

    local trimmed = string.gsub(form.desc or "", "^%s*(.-)%s*$", "%1")
    local ready = (not form.submitting) and State.IsConnected() and form.cat ~= nil and form.sub ~= nil and trimmed ~= ""
    W.SetEnabled(dialog.submitBtn, ready)
end

local function SubmitForm()
    if form.submitting then
        return
    end
    if not State.IsConnected() then
        UI.Notify("Not connected to the server: your draft is saved locally.", true)
        return
    end
    local desc = string.gsub(form.desc or "", "^%s*(.-)%s*$", "%1")
    if not form.cat or not form.sub or desc == "" then
        UI.Notify("Please choose a category, subcategory and write a short description.", true)
        return
    end

    local tagList = {}
    for _, t in ipairs(QUICK_TAGS) do
        if form.tags[t.key] then
            tagList[#tagList + 1] = t.key
        end
    end

    local tinfo = ""
    if form.clientTarget then
        tinfo = string.format("target=%s(lv%d,%d%%,%s)", form.clientTarget.name, form.clientTarget.lvl or 0,
            form.clientTarget.hpPct or 0, form.clientTarget.guid or "")
    end
    if form.clientMouseover then
        tinfo = tinfo .. (tinfo ~= "" and "; " or "") .. string.format("mouseover=%s(lv%d,%s)",
            form.clientMouseover.name, form.clientMouseover.lvl or 0, form.clientMouseover.guid or "")
    end

    form.submitting = true
    RefreshDialog()

    local wantShot = form.screenshotTaken and (form.includeScreenshot == true)
    local dropShot = form.screenshotTaken and (not wantShot)

    GA.Protocol.SubmitBugReport({
        sid = form.snapshotId or 0,
        cat = form.cat,
        sub = form.sub,
        when = form.when,
        day = form.when == "past" and form.day or nil,
        slot = form.when == "past" and form.slot or nil,
        inc = (form.when == "past" and form.incidentId > 0) and form.incidentId or nil,
        bot = form.botGuid > 0 and form.botGuid or nil,
        q = form.questId > 0 and form.questId or nil,
        it = form.itemEntry > 0 and form.itemEntry or nil,
        d = form.dungeonId > 0 and form.dungeonId or nil,
        freq = form.freq ~= "" and form.freq or nil,
        tags = #tagList > 0 and table.concat(tagList, ",") or nil,
        desc = desc,
        exp = form.expected ~= "" and form.expected or nil,
        shot = wantShot and form.screenshotNote or nil,
        incshot = wantShot,
        delshot = dropShot,
        shotAt = (form.screenshotTaken and form.screenshotAt > 0) and form.screenshotAt or nil,
        cb = form.clientBuild,
        ui = form.clientUi,
        addons = form.clientAddons,
        tinfo = tinfo ~= "" and tinfo or nil,
        errs = FormatLuaErrors(3600),
        msgs = FormatRecentMessages(1600),
    }, function(ok, code, msg, reason)
        if not ok then
            form.submitting = false
            form.errorMsg = GA.Protocol.ErrorText(code, msg, reason)
            UI.Notify(form.errorMsg, true)
            RefreshDialog()
        end
    end)
end

local function CreateDialog()
    if dialog then
        return dialog
    end
    local f = CreateFrame("Frame", "GuildAdventureBugReportFrame", UIParent)
    f:SetWidth(640)
    f:SetHeight(586)
    f:SetPoint("CENTER", UIParent, "CENTER", 0, 10)
    f:SetFrameStrata("DIALOG")
    f:SetToplevel(true)
    f:SetClampedToScreen(true)
    f:SetBackdrop(W.BACKDROP_DIALOG)
    W.DarkenBackground(f, 0.72)
    f:EnableMouse(true)
    f:SetMovable(true)
    f:RegisterForDrag("LeftButton")
    f:SetScript("OnDragStart", function(self) self:StartMoving() end)
    f:SetScript("OnDragStop", function(self) self:StopMovingOrSizing() end)
    tinsert(UISpecialFrames, "GuildAdventureBugReportFrame")

    f.title = W.Label(f, "Report a Bug", "GameFontNormalLarge")
    f.title:SetPoint("TOPLEFT", f, "TOPLEFT", 18, -14)
    f.snapLabel = W.Label(f, "", "GameFontHighlightSmall")
    f.snapLabel:SetPoint("LEFT", f.title, "RIGHT", 12, -1)

    local close = CreateFrame("Button", W.Name("BugClose"), f, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", f, "TOPRIGHT", -6, -6)

    ---------------------------------------------------------------------------
    -- Form Group
    ---------------------------------------------------------------------------
    local fg = CreateFrame("Frame", nil, f)
    fg:SetPoint("TOPLEFT", f, "TOPLEFT", 16, -38)
    fg:SetPoint("BOTTOMRIGHT", f, "BOTTOMRIGHT", -16, 14)
    f.formGroup = fg

    -- Step 1: Category (5x2 grid)
    local catHeader = W.Header(fg, "1. Category")
    catHeader:SetPoint("TOPLEFT", fg, "TOPLEFT", 0, 0)
    f.catButtons = {}
    local catCols, catW, catH, catGapX, catGapY = 5, 116, 22, 6, 4
    for i, cat in ipairs(UI.BUG_CATEGORIES) do
        local col = (i - 1) % catCols
        local row = math.floor((i - 1) / catCols)
        local btn = W.Button(fg, cat.label, catW, catH, function()
            form.cat = cat.key
            if #cat.subs == 1 then
                form.sub = cat.subs[1].key
            else
                -- Clear subcategory if it doesn't belong to the newly chosen category
                local keep = false
                for _, s in ipairs(cat.subs) do
                    if s.key == form.sub then
                        keep = true
                        break
                    end
                end
                if not keep then
                    form.sub = nil
                end
            end
            SaveDraft()
            RefreshDialog()
        end)
        btn:SetPoint("TOPLEFT", catHeader, "BOTTOMLEFT", col * (catW + catGapX), -6 - row * (catH + catGapY))
        btn.catKey = cat.key
        f.catButtons[i] = btn
    end

    -- Step 2: Subcategory (up to 12 buttons, 4x3 grid)
    local subHeader = W.Header(fg, "2. Subcategory")
    subHeader:SetPoint("TOPLEFT", catHeader, "BOTTOMLEFT", 0, -64)
    f.subHint = W.Label(fg, "|cff9d9d9dSelect a category above first.|r", "GameFontHighlightSmall")
    f.subHint:SetPoint("TOPLEFT", subHeader, "BOTTOMLEFT", 2, -8)

    f.subButtons = {}
    local subCols, subW, subH, subGapX, subGapY = 4, 146, 20, 6, 4
    for i = 1, 12 do
        local col = (i - 1) % subCols
        local row = math.floor((i - 1) / subCols)
        local btn = W.Button(fg, "", subW, subH, function(self)
            form.sub = self.subKey
            SaveDraft()
            RefreshDialog()
        end)
        btn:SetPoint("TOPLEFT", subHeader, "BOTTOMLEFT", col * (subW + subGapX), -6 - row * (subH + subGapY))
        btn:Hide()
        f.subButtons[i] = btn
    end

    -- Step 3: When did it happen?
    local whenHeader = W.Header(fg, "3. When did it happen?")
    whenHeader:SetPoint("TOPLEFT", subHeader, "BOTTOMLEFT", 0, -84)

    f.nowBtn = W.Button(fg, "Happening right now (+10m logs)", 244, 22, function()
        form.when = "now"
        SaveDraft()
        RefreshDialog()
    end)
    f.nowBtn:SetPoint("TOPLEFT", whenHeader, "BOTTOMLEFT", 0, -6)

    f.pastBtn = W.Button(fg, "In the past (choose date)", 200, 22, function()
        form.when = "past"
        SaveDraft()
        RefreshDialog()
    end)
    f.pastBtn:SetPoint("LEFT", f.nowBtn, "RIGHT", 8, 0)

    -- Past date / window / incident row
    local pastRow = CreateFrame("Frame", nil, fg)
    pastRow:SetPoint("TOPLEFT", f.nowBtn, "BOTTOMLEFT", 0, -4)
    pastRow:SetWidth(604)
    pastRow:SetHeight(28)
    f.pastRow = pastRow

    local dayLbl = W.Label(pastRow, "Date:", "GameFontHighlightSmall")
    dayLbl:SetPoint("LEFT", pastRow, "LEFT", 0, 2)
    f.dayDD = W.DropDown(pastRow, 112, function()
        local snap = State.bugReport and State.bugReport.snapshot
        local days = (snap and snap.days) or {}
        if #days == 0 then
            days = { date("%Y-%m-%d") }
        end
        local items = {}
        for _, d in ipairs(days) do
            items[#items + 1] = { text = d, value = d }
        end
        return items
    end)
    f.dayDD:SetPoint("LEFT", dayLbl, "RIGHT", -12, -2)
    f.dayDD.onSelect = function(val)
        form.day = val
        form.incidentId = 0
        SaveDraft()
        RefreshDialog()
    end

    local slotLbl = W.Label(pastRow, "Time:", "GameFontHighlightSmall")
    slotLbl:SetPoint("LEFT", f.dayDD, "RIGHT", -6, 2)
    f.slotDD = W.DropDown(pastRow, 134, function()
        local items = {}
        for _, s in ipairs(TIME_SLOTS) do
            items[#items + 1] = { text = s.label, value = s.key }
        end
        return items
    end)
    f.slotDD:SetPoint("LEFT", slotLbl, "RIGHT", -12, -2)
    f.slotDD.onSelect = function(val)
        form.slot = val
        SaveDraft()
        RefreshDialog()
    end

    local incLbl = W.Label(pastRow, "Incident:", "GameFontHighlightSmall")
    incLbl:SetPoint("LEFT", f.slotDD, "RIGHT", -6, 2)
    f.incDD = W.DropDown(pastRow, 174, function()
        local items = { { text = "None (optional)", value = 0 } }
        for _, inc in ipairs((State.bugReport and State.bugReport.incidents) or {}) do
            if form.day == "" or IncidentDate(inc.t) == form.day then
                items[#items + 1] = { text = IncidentLabel(inc), value = inc.id, tooltip = inc.sum }
            end
        end
        return items
    end)
    f.incDD:SetPoint("LEFT", incLbl, "RIGHT", -12, -2)
    f.incDD.onSelect = function(val)
        form.incidentId = val or 0
        RefreshDialog()
    end

    -- Step 4: Context (Affected Bot + category-specific picker)
    local ctxHeader = W.Header(fg, "4. Context (auto-filled)")
    ctxHeader:SetPoint("TOPLEFT", pastRow, "BOTTOMLEFT", 0, -4)

    local botLbl = W.Label(fg, "Character:", "GameFontHighlightSmall")
    botLbl:SetPoint("TOPLEFT", ctxHeader, "BOTTOMLEFT", 0, -10)
    f.botDD = W.DropDown(fg, 145, function()
        local items = { { text = "All / Whole Guild", value = 0 } }
        if State.leader and State.leader.g then
            items[#items + 1] = { text = CharacterLabel(State.leader.g), value = State.leader.g }
        end
        for _, bot in ipairs(State.SortedBots("name", false)) do
            items[#items + 1] = { text = CharacterLabel(bot.g), value = bot.g }
        end
        return items
    end)
    f.botDD:SetPoint("LEFT", botLbl, "RIGHT", -10, -2)
    f.botDD.onSelect = function(val)
        form.botGuid = val or 0
        RefreshDialog()
    end

    -- Category-specific right-hand context panels
    f.npcCtx = CreateFrame("Frame", nil, fg)
    f.npcCtx:SetPoint("LEFT", f.botDD, "RIGHT", 4, 2)
    f.npcCtx:SetWidth(330)
    f.npcCtx:SetHeight(24)
    f.npcLabel = W.Label(f.npcCtx, "", "GameFontHighlightSmall")
    f.npcLabel:SetPoint("LEFT", f.npcCtx, "LEFT", 0, 0)
    f.npcLabel:SetWidth(230)
    f.npcPickBtn = W.Button(f.npcCtx, "Use Target", 82, 20, function()
        CaptureClientContext()
        RequestServerSnapshot()
        RefreshDialog()
    end)
    f.npcPickBtn:SetPoint("RIGHT", f.npcCtx, "RIGHT", 0, 0)

    f.questCtx = CreateFrame("Frame", nil, fg)
    f.questCtx:SetPoint("LEFT", f.botDD, "RIGHT", 4, 2)
    f.questCtx:SetWidth(330)
    f.questCtx:SetHeight(24)
    f.questDD = W.DropDown(f.questCtx, 170, function()
        local items = { { text = "None / manual ID", value = 0 } }
        for _, q in ipairs(form.clientQuests) do
            items[#items + 1] = { text = "[" .. q.id .. "] " .. q.title, value = q.id }
        end
        return items
    end)
    f.questDD:SetPoint("LEFT", f.questCtx, "LEFT", -12, -2)
    f.questDD.onSelect = function(val)
        form.questId = val or 0
        RefreshDialog()
    end
    local qidLbl = W.Label(f.questCtx, "ID:", "GameFontHighlightSmall")
    qidLbl:SetPoint("LEFT", f.questDD, "RIGHT", -6, 2)
    f.questEdit = W.EditBox(f.questCtx, 66, true, 7)
    f.questEdit:SetPoint("LEFT", qidLbl, "RIGHT", 6, 0)
    f.questEdit:SetScript("OnTextChanged", function(self)
        form.questId = self:GetNumber() or 0
    end)

    f.itemCtx = CreateFrame("Frame", nil, fg)
    f.itemCtx:SetPoint("LEFT", f.botDD, "RIGHT", 4, 2)
    f.itemCtx:SetWidth(330)
    f.itemCtx:SetHeight(24)
    local iidLbl = W.Label(f.itemCtx, "Item ID:", "GameFontHighlightSmall")
    iidLbl:SetPoint("LEFT", f.itemCtx, "LEFT", 0, 0)
    f.itemEdit = W.EditBox(f.itemCtx, 72, true, 7)
    f.itemEdit:SetPoint("LEFT", iidLbl, "RIGHT", 6, 0)
    f.itemEdit:SetScript("OnTextChanged", function(self)
        form.itemEntry = self:GetNumber() or 0
        if form.itemEntry > 0 and type(GetItemInfo) == "function" then
            local nm = GetItemInfo(form.itemEntry)
            form.itemLabel = nm or ("Item #" .. form.itemEntry)
        elseif form.itemEntry == 0 then
            form.itemLabel = ""
        end
    end)
    f.itemName = W.Label(f.itemCtx, "", "GameFontHighlightSmall")
    f.itemName:SetPoint("LEFT", f.itemEdit, "RIGHT", 8, 0)
    f.itemName:SetWidth(190)

    f.dungeonCtx = CreateFrame("Frame", nil, fg)
    f.dungeonCtx:SetPoint("LEFT", f.botDD, "RIGHT", 4, 2)
    f.dungeonCtx:SetWidth(330)
    f.dungeonCtx:SetHeight(24)
    local dLbl = W.Label(f.dungeonCtx, "Instance:", "GameFontHighlightSmall")
    dLbl:SetPoint("LEFT", f.dungeonCtx, "LEFT", 0, 0)
    f.dungeonDD = W.DropDown(f.dungeonCtx, 200, function()
        local items = { { text = "None", value = 0 } }
        local list = {}
        for _, d in pairs(State.dungeons or {}) do
            list[#list + 1] = d
        end
        table.sort(list, function(a, b) return (a.min or 0) < (b.min or 0) end)
        for _, d in ipairs(list) do
            items[#items + 1] = { text = d.n or ("Dungeon #" .. tostring(d.id)), value = d.id }
        end
        return items
    end)
    f.dungeonDD:SetPoint("LEFT", dLbl, "RIGHT", -10, -2)
    f.dungeonDD.onSelect = function(val)
        form.dungeonId = val or 0
        RefreshDialog()
    end

    -- Step 5: Description + optional fields
    local descHeader = W.Header(fg, "5. Description")
    descHeader:SetPoint("TOPLEFT", botLbl, "BOTTOMLEFT", 0, -14)

    local descLbl = W.Label(fg, "What happened? (required)", "GameFontHighlightSmall")
    descLbl:SetPoint("TOPLEFT", descHeader, "BOTTOMLEFT", 0, -6)
    f.descBox = CreateMultilineInput(fg, 604, 72, 1800, function(text)
        local eb = f.descBox and f.descBox.edit
        if eb and eb.gaIgnoreDraftText ~= nil then
            local ignored = eb.gaIgnoreDraftText
            eb.gaIgnoreDraftText = nil
            if text == ignored then
                local trimmed = string.gsub(text, "^%s*(.-)%s*$", "%1")
                W.SetEnabled(f.submitBtn, (not form.submitting) and State.IsConnected() and form.cat ~= nil and form.sub ~= nil and trimmed ~= "")
                return
            end
        end
        form.desc = text
        SaveDraft()
        local trimmed = string.gsub(text, "^%s*(.-)%s*$", "%1")
        W.SetEnabled(f.submitBtn, (not form.submitting) and State.IsConnected() and form.cat ~= nil and form.sub ~= nil and trimmed ~= "")
    end)
    f.descBox:SetPoint("TOPLEFT", descLbl, "BOTTOMLEFT", 0, -4)

    local expLbl = W.Label(fg, "Expected behavior (optional):", "GameFontHighlightSmall")
    expLbl:SetPoint("TOPLEFT", f.descBox, "BOTTOMLEFT", 0, -8)
    f.expEdit = W.EditBox(fg, 424, false, 600)
    f.expEdit:SetPoint("LEFT", expLbl, "RIGHT", 10, 0)
    f.expEdit:SetScript("OnTextChanged", function(self)
        local text = self:GetText() or ""
        if self.gaIgnoreDraftText ~= nil then
            local ignored = self.gaIgnoreDraftText
            self.gaIgnoreDraftText = nil
            if text == ignored then
                return
            end
        end
        form.expected = text
        SaveDraft()
    end)

    -- Optional Frequency & Quick Tags row
    local freqLbl = W.Label(fg, "Frequency (opt.):", "GameFontHighlightSmall")
    freqLbl:SetPoint("TOPLEFT", expLbl, "BOTTOMLEFT", 0, -12)
    f.freqButtons = {}
    for i, fr in ipairs(FREQUENCIES) do
        local btn = W.Button(fg, fr.label, 86, 18, function()
            form.freq = (form.freq == fr.key) and "" or fr.key
            SaveDraft()
            RefreshDialog()
        end)
        if i == 1 then
            btn:SetPoint("LEFT", freqLbl, "RIGHT", 6, 0)
        else
            btn:SetPoint("LEFT", f.freqButtons[i - 1], "RIGHT", 4, 0)
        end
        btn.freqKey = fr.key
        f.freqButtons[i] = btn
    end

    local tagLbl = W.Label(fg, "Tags (opt.):", "GameFontHighlightSmall")
    tagLbl:SetPoint("TOPLEFT", freqLbl, "BOTTOMLEFT", 0, -10)
    f.tagBoxes = {}
    for i, t in ipairs(QUICK_TAGS) do
        local cb = W.CheckBox(fg, t.label, function(self)
            form.tags[t.key] = W.IsChecked(self)
        end)
        if i == 1 then
            cb:SetPoint("LEFT", tagLbl, "RIGHT", 6, 0)
        else
            cb:SetPoint("LEFT", f.tagBoxes[i - 1], "RIGHT", 76, 0)
        end
        cb.tagKey = t.key
        f.tagBoxes[i] = cb
    end

    -- Include screenshot option (bottom of form, enabled when an automatic screenshot was taken)
    f.includeShotBox = W.CheckBox(fg, "Include screenshot", function(self)
        form.includeScreenshot = W.IsChecked(self)
        RefreshDialog()
    end)
    f.includeShotBox:SetPoint("TOPLEFT", tagLbl, "BOTTOMLEFT", -2, -8)
    f.includeShotBox:SetScript("OnEnter", function(self)
        GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
        GameTooltip:SetText("Include screenshot", 1, 0.82, 0)
        if form.screenshotTaken then
            GameTooltip:AddLine("Checked: packs the automatic screenshot into the bug report archive.", 0.9, 0.9, 0.9, 1)
            GameTooltip:AddLine("Unchecked: excludes it and deletes the taken screenshot.", 0.9, 0.75, 0.4, 1)
        else
            GameTooltip:AddLine("No screenshot was taken. Toggle automatic screenshots in Settings > Addon.", 0.8, 0.8, 0.8, 1)
        end
        GameTooltip:Show()
    end)
    f.includeShotBox:SetScript("OnLeave", function()
        GameTooltip:Hide()
    end)

    -- Footer
    f.footerStatus = W.Label(fg, "", "GameFontHighlightSmall")
    f.footerStatus:SetPoint("BOTTOMLEFT", fg, "BOTTOMLEFT", 0, 4)

    f.submitBtn = W.Button(fg, "Save Bug Report", 132, 24, SubmitForm)
    f.submitBtn:SetPoint("BOTTOMRIGHT", fg, "BOTTOMRIGHT", 0, 0)

    f.clearBtn = W.Button(fg, "Clear", 64, 24, function()
        ClearDraft()
        SetFormEditTexts(f, "", "")
        RefreshDialog()
    end)
    f.clearBtn:SetPoint("RIGHT", f.submitBtn, "LEFT", -6, 0)

    f.refreshBtn = W.Button(fg, "Refresh", 72, 24, function()
        CaptureClientContext()
        RequestServerSnapshot()
        RefreshDialog()
    end)
    f.refreshBtn:SetPoint("RIGHT", f.clearBtn, "LEFT", -6, 0)

    ---------------------------------------------------------------------------
    -- Result / Saved Confirmation Group
    ---------------------------------------------------------------------------
    local rg = CreateFrame("Frame", nil, f)
    rg:SetPoint("TOPLEFT", f, "TOPLEFT", 24, -56)
    rg:SetPoint("BOTTOMRIGHT", f, "BOTTOMRIGHT", -24, 24)
    rg:Hide()
    f.resultGroup = rg

    f.resTitle = W.Label(rg, "", "GameFontNormalLarge")
    f.resTitle:SetPoint("TOPLEFT", rg, "TOPLEFT", 0, 0)

    f.resMeta = W.Label(rg, "", "GameFontHighlight")
    f.resMeta:SetPoint("TOPLEFT", f.resTitle, "BOTTOMLEFT", 0, -16)
    f.resMeta:SetWidth(580)

    local pathLbl = W.Label(rg, "Report file path (Ctrl+C to copy):", "GameFontNormal")
    pathLbl:SetPoint("TOPLEFT", f.resMeta, "BOTTOMLEFT", 0, -20)

    f.resPath = W.EditBox(rg, 580, false, 512)
    f.resPath:SetPoint("TOPLEFT", pathLbl, "BOTTOMLEFT", 4, -8)
    f.resPath:SetScript("OnMouseUp", function(self)
        self:HighlightText()
    end)

    f.resHint = W.Label(rg, "", "GameFontHighlight")
    f.resHint:SetPoint("TOPLEFT", f.resPath, "BOTTOMLEFT", -4, -18)
    f.resHint:SetWidth(580)

    f.resNewBtn = W.Button(rg, "Report another bug", 140, 24, function()
        ClearDraft()
        SetFormEditTexts(f, "", "")
        CaptureClientContext()
        RequestServerSnapshot()
        RefreshDialog()
    end)
    f.resNewBtn:SetPoint("BOTTOMLEFT", rg, "BOTTOMLEFT", 0, 0)

    f.resCloseBtn = W.Button(rg, "Close", 90, 24, function()
        f:Hide()
    end)
    f.resCloseBtn:SetPoint("BOTTOMRIGHT", rg, "BOTTOMRIGHT", 0, 0)

    f:SetScript("OnHide", function()
        -- If the player unchecked "Include screenshot" and closed without submitting, discard the taken screenshot.
        if form.screenshotTaken and (not form.includeScreenshot) and (not form.submitting)
            and form.screenshotAt > 0 and State.IsConnected() then
            GA.Protocol.DiscardBugScreenshot(form.screenshotAt)
            form.screenshotTaken = false
            form.screenshotAt = 0
            form.screenshotNote = ""
        end
    end)

    f:Hide()
    dialog = f
    return f
end

-- Support Shift-clicking items from bags/chat into the Item ID box.
if type(hooksecurefunc) == "function" and ChatEdit_InsertLink then
    hooksecurefunc("ChatEdit_InsertLink", function(link)
        if not dialog or not dialog:IsShown() or form.cat ~= "item" or type(link) ~= "string" then
            return
        end
        local id = tonumber(string.match(link, "item:(%d+)"))
        if id and id > 0 then
            form.itemEntry = id
            form.itemLabel = string.match(link, "%[(.-)%]") or ("Item #" .. id)
            RefreshDialog()
        end
    end)
end

-------------------------------------------------------------------------------
-- Public API
-------------------------------------------------------------------------------

function UI.OpenBugReport(skipScreenshot)
    local d = CreateDialog()
    if d:IsShown() then
        d:Raise()
        return
    end

    ResetForm()
    form.screenshotNote = ""
    form.screenshotTaken = false
    form.includeScreenshot = false
    form.screenshotAt = 0
    RestoreDraft()
    CaptureClientContext()
    RequestServerSnapshot()
    if State.IsConnected() and not State.dungeonsLoaded and GA.Protocol and GA.Protocol.Get then
        GA.Protocol.Get("dungeons")
    end

    local function ShowLoaded()
        SetFormEditTexts(d, form.desc, form.expected)
        d:Show()
        RefreshDialog()
    end

    local autoEnabled = (not GA.db) or (not GA.db.ui) or (GA.db.ui.bugAutoScreenshot ~= false)
    local doShot = (not skipScreenshot) and autoEnabled and type(Screenshot) == "function"
    if doShot then
        form.screenshotTaken = true
        form.includeScreenshot = true
        form.screenshotAt = time()
        form.screenshotNote = "Auto-screenshot taken at " .. date("%Y-%m-%d %H:%M:%S") .. " (WoW Screenshots folder)"
        Screenshot()
        if openTimer then
            openTimer:Cancel()
        end
        -- Wait ~150 ms so the screenshot renders cleanly before the dialog appears over the world.
        openTimer = GA.After(0.15, function()
            openTimer = nil
            ShowLoaded()
        end)
    else
        ShowLoaded()
    end
end

function UI.CloseBugReport()
    if openTimer then
        openTimer:Cancel()
        openTimer = nil
    end
    if dialog then
        dialog:Hide()
    end
end

function UI.ToggleBugReport()
    if dialog and dialog:IsShown() then
        UI.CloseBugReport()
    else
        UI.OpenBugReport()
    end
end

-------------------------------------------------------------------------------
-- Events & lifecycle
-------------------------------------------------------------------------------

GA.On("BUG_SNAPSHOT", function()
    local snap = State.bugReport and State.bugReport.snapshot
    if snap then
        form.snapshotId = snap.id or 0
        form.capturedAt = snap.at or time()
        if snap.bot and snap.bot > 0 then
            form.botGuid = snap.bot
        end
        if snap.d and snap.d > 0 and form.dungeonId == 0 then
            form.dungeonId = snap.d
        end
        if snap.days and #snap.days > 0 and form.day == "" then
            form.day = snap.days[1]
        end
    end
    RefreshDialog()
end)

GA.On("BUG_INCIDENTS", function()
    RefreshDialog()
end)

GA.On("DUNGEONS", function()
    if dialog and dialog:IsShown() then
        RefreshDialog()
    end
end)

GA.On("BUG_SAVED", function(res)
    if res and res.ok then
        -- Reset form fields & saved draft immediately on success so reopening starts clean.
        ClearDraft()
        form.screenshotTaken = false
        form.screenshotAt = 0
        form.savedResult = res
        if dialog then
            SetFormEditTexts(dialog, "", "")
        end
        GA.Print("Bug report saved (" .. tostring(res.kb or 0) .. " KB): " .. tostring(res.path or res.file or ""))
    else
        form.submitting = false
        form.errorMsg = ""
        form.savedResult = res
        if res and res.err and res.err ~= "" then
            GA.Print("Bug report failed: " .. tostring(res.err))
        end
    end
    if dialog and dialog:IsShown() then
        RefreshDialog()
    end
end)

GA.On("CONNECTION", function()
    RefreshDialog()
end)

GA.OnInit(function()
    HookErrorHandler()
end)

GA.OnLogin(function()
    CreateTopButton()
end)
