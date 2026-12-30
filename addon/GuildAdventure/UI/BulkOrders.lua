-- One order for several bots (Roster tab, "Order several..."): which bots are ticked, sending the order to one bot
-- after the other, and the bar below the list. The roster draws the check boxes and asks this file about them.
--
-- A new order replaces the old one with its zone, item or run. So bots on a dungeon run, a farm order or following
-- the player are protected: "All shown" does not tick them, and one that got such an order after it was ticked is left
-- out. Ticking a protected bot by hand takes it along.

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local Data = GA.Data
local State = GA.State

local Bulk = {}
UI.BulkOrders = Bulk

Bulk.BAR_HEIGHT = 66
-- The orders that make sense for a whole group: no dungeon (one bot leads it) and no farm item (picked per bot).
Bulk.ORDERS = { "AUTO", "CRAFT", "LEVEL_ZONE", "IDLE", "FOLLOW" }

local PROTECTED_ORDERS = { DUNGEON = true, DUNGEON_QUESTS = true, FARM = true, FOLLOW = true }
local PROTECTED_TEXT = "on a dungeon run, farm or follow order"

local active = false
local picked = {}          -- [guid] = "yes" | "also" (ticked by hand while it was protected)
local draft = { o = "AUTO", zone = nil }
local run = nil            -- the batch that is being sent

local function Plural(n)
    return n .. (n == 1 and " bot" or " bots")
end

-------------------------------------------------------------------------------
-- Which bots
-------------------------------------------------------------------------------

function Bulk.IsActive()
    return active
end

function Bulk.SetActive(on)
    active = on and true or false
    picked = {}
    UI.RequestRefresh()
end

-- A bot whose order is not replaced unless the player ticks it by hand.
function Bulk.IsProtected(bot)
    return PROTECTED_ORDERS[bot.o] == true or State.BotDungeonRun(bot.g) ~= nil
end

function Bulk.IsPicked(g)
    return picked[g] ~= nil
end

function Bulk.Toggle(bot)
    if picked[bot.g] then
        picked[bot.g] = nil
    else
        picked[bot.g] = Bulk.IsProtected(bot) and "also" or "yes"
    end
    UI.RequestRefresh()
end

-- "All shown": ticks the bots of the list that are not protected, or takes every tick in the list away.
function Bulk.PickAll(bots, on)
    for _, bot in ipairs(bots) do
        if not on then
            picked[bot.g] = nil
        elseif not picked[bot.g] and not Bulk.IsProtected(bot) then
            picked[bot.g] = "yes"
        end
    end
    UI.RequestRefresh()
end

local function IsLeftOut(bot, pick)
    return pick ~= "also" and Bulk.IsProtected(bot)
end

-- The ticked bots by name (a dismissed bot loses its tick).
function Bulk.Picked()
    for g in pairs(picked) do
        if not State.bots[g] then
            picked[g] = nil
        end
    end
    return State.SortedBots("name", false, function(bot)
        return picked[bot.g] ~= nil
    end)
end

-------------------------------------------------------------------------------
-- Sending: the next bot's order goes out when the server has answered the one before
-------------------------------------------------------------------------------

local function HasOrder(bot, order, zone)
    return bot.o == order and (order ~= "LEVEL_ZONE" or bot.oz == zone)
end

local function Finish()
    local r = run
    run = nil
    local parts = { Data.OrderLabel(r.order) .. ": sent to " .. Plural(r.done) }
    if r.same > 0 then
        parts[#parts + 1] = r.same .. " had it already"
    end
    if r.leftOut > 0 then
        parts[#parts + 1] = r.leftOut .. " left out (" .. PROTECTED_TEXT .. ")"
    end
    if r.failed > 0 then
        parts[#parts + 1] = r.failed .. " failed (" .. r.error .. ")"
    end
    if r.notSent > 0 then
        parts[#parts + 1] = r.notSent .. " not sent"
    end
    UI.Notify(table.concat(parts, ", ") .. ".", r.failed > 0)
    UI.RequestRefresh()
end

local function DropQueue(r)
    r.notSent = r.notSent + #r.queue
    r.queue = {}
end

local function SendNext()
    local r = run
    while true do
        local item = table.remove(r.queue, 1)
        if not item then
            return Finish()
        end
        local bot = State.bots[item.g]
        if bot and HasOrder(bot, r.order, r.zone) then
            r.same = r.same + 1
            picked[item.g] = nil
        elseif bot and IsLeftOut(bot, item.pick) then
            r.leftOut = r.leftOut + 1
        elseif bot then
            GA.Protocol.SetOrder(item.g, r.order, { zone = r.zone }, function(ok, code, msg, reason)
                if ok then
                    r.done = r.done + 1
                    picked[item.g] = nil
                else
                    r.failed = r.failed + 1
                    r.error = r.error or ((bot.n or "?") .. ": " .. GA.Protocol.ErrorText(code, msg, reason))
                    -- Without a server every other bot would wait for its own timeout.
                    if code == "NOT_CONNECTED" or code == "TIMEOUT" then
                        DropQueue(r)
                    end
                end
                SendNext()
                UI.RequestRefresh()
            end)
            return
        end
    end
end

function Bulk.IsSending()
    return run ~= nil
end

-- Start(order, zone): sends the order to the ticked bots. A bot keeps its tick when it did not get the order.
function Bulk.Start(order, zone)
    if run then
        return
    end
    local queue = {}
    for _, bot in ipairs(Bulk.Picked()) do
        queue[#queue + 1] = { g = bot.g, pick = picked[bot.g] }
    end
    if #queue == 0 then
        return
    end
    run = { order = order, zone = order == "LEVEL_ZONE" and zone or nil, queue = queue, total = #queue,
        done = 0, same = 0, leftOut = 0, failed = 0, notSent = 0 }
    SendNext()
    UI.RequestRefresh()
end

-- The order that is on its way still arrives; its answer ends the batch.
function Bulk.Stop()
    if run then
        DropQueue(run)
        UI.RequestRefresh()
    end
end

-------------------------------------------------------------------------------
-- The bar below the roster
-------------------------------------------------------------------------------

local function LowestLevel(bots)
    local lowest
    for _, bot in ipairs(bots) do
        lowest = math.min(lowest or bot.lvl or 1, bot.lvl or 1)
    end
    return lowest or 1
end

-- What the player should know before the order goes out.
local function NoteText(bots, shown)
    local notes = {}
    local also, leftOut, tooLow = 0, 0, 0
    local zone = draft.o == "LEVEL_ZONE" and draft.zone and State.zones[draft.zone]
    for _, bot in ipairs(bots) do
        if IsLeftOut(bot, picked[bot.g]) then
            leftOut = leftOut + 1
        else
            if Bulk.IsProtected(bot) and not HasOrder(bot, draft.o, draft.zone) then
                also = also + 1
            end
            if zone and State.ZoneFit(zone, bot.lvl) == "high" then
                tooLow = tooLow + 1
            end
        end
    end
    for _, bot in ipairs(shown) do
        if not picked[bot.g] and Bulk.IsProtected(bot) then
            leftOut = leftOut + 1
        end
    end
    if also > 0 then
        notes[#notes + 1] = "|cffff8040Replaces the dungeon run, farm or follow order of " .. Plural(also) .. ".|r"
    end
    if tooLow > 0 then
        notes[#notes + 1] = "|cffff8040The zone is too dangerous for " .. Plural(tooLow) .. ".|r"
    end
    if draft.o == "CRAFT" then
        notes[#notes + 1] = "Bots leave their squad and return to Autopilot when their professions are done."
    end
    if draft.o == "FOLLOW" and #bots > 4 then
        notes[#notes + 1] = "A party has room for four of them, the others follow outside it."
    end
    if leftOut > 0 then
        notes[#notes + 1] = "|cff9d9d9d" .. Plural(leftOut) .. " (dungeon, farm, follow) left out unless ticked by hand.|r"
    end
    return table.concat(notes, " ")
end

function Bulk.CreateBar(parent)
    local bar = W.Panel(parent)
    bar:SetHeight(Bulk.BAR_HEIGHT)
    bar.shown = {}

    bar.all = W.CheckBox(bar, "All shown", function(self)
        Bulk.PickAll(bar.shown, W.IsChecked(self))
    end)
    bar.all:SetPoint("TOPLEFT", bar, "TOPLEFT", 6, -5)
    W.SetTooltip(bar.all, "All shown", {
        "Ticks every bot in the list; the search and the state filter narrow it down (\"mining\", \"tank\").",
        "Bots " .. PROTECTED_TEXT .. " are not ticked.",
    })
    bar.count = W.Label(bar, "", "GameFontHighlightSmall")
    bar.count:SetPoint("LEFT", bar.all, "RIGHT", 66, 0)
    bar.count:SetWidth(120)

    bar.orderDD = W.DropDown(bar, 110, function()
        local items = {}
        for _, key in ipairs(Bulk.ORDERS) do
            local info = Data.ORDERS[key]
            local allowed = State.IsOrderAllowed(key)
            items[#items + 1] = { text = info.label, value = key, disabled = not allowed,
                tooltip = info.desc .. (allowed and "" or "\n|cffff8040Not available on this server yet.|r") }
        end
        return items
    end)
    bar.orderDD:SetPoint("LEFT", bar.count, "RIGHT", -10, -2)
    bar.orderDD.onSelect = function(value)
        draft.o = value
        UI.RequestRefresh()
    end

    bar.zoneDD = W.DropDown(bar, 150, function(_, level, menuValue)
        return UI.ZoneMenu("LEVEL_ZONE", LowestLevel(Bulk.Picked()), level, menuValue)
    end)
    bar.zoneDD:SetPoint("LEFT", bar.orderDD, "RIGHT", -24, 0)
    bar.zoneDD.onSelect = function(value)
        draft.zone = value
        UI.RequestRefresh()
    end

    bar.send = W.Button(bar, "Give order", 96, 22, function()
        if run then
            Bulk.Stop()
        else
            Bulk.Start(draft.o, draft.zone)
        end
    end)
    bar.send:SetPoint("BOTTOMRIGHT", bar, "BOTTOMRIGHT", -8, 8)

    bar.note = W.Label(bar, "", "GameFontHighlightSmall")
    bar.note:SetPoint("BOTTOMLEFT", bar, "BOTTOMLEFT", 10, 6)
    bar.note:SetPoint("RIGHT", bar.send, "LEFT", -10, 0)
    bar.note:SetHeight(26)
    bar.note:SetJustifyV("TOP")
    return bar
end

-- shown: the bots in the list as the search and the filter leave it.
function Bulk.UpdateBar(bar, shown)
    bar.shown = shown
    local bots = Bulk.Picked()
    local free, ticked, inList = 0, 0, 0
    for _, bot in ipairs(shown) do
        if picked[bot.g] then
            inList = inList + 1
        end
        if not Bulk.IsProtected(bot) then
            free = free + 1
            ticked = ticked + (picked[bot.g] and 1 or 0)
        end
    end
    bar.all:SetChecked(free > 0 and ticked == free)

    if run then
        bar.count:SetText(string.format("Sending %d of %d", run.total - #run.queue, run.total))
    else
        local hidden = #bots - inList
        bar.count:SetText(#bots .. " ticked" .. (hidden > 0 and (" (" .. hidden .. " not shown)") or ""))
    end

    bar.orderDD:SetSelected(draft.o, Data.OrderLabel(draft.o))
    local needsZone = draft.o == "LEVEL_ZONE"
    if needsZone then
        local zone = draft.zone and State.zones[draft.zone]
        bar.zoneDD:SetSelected(draft.zone, zone and zone.n or "Choose a zone")
        bar.zoneDD:Show()
    else
        bar.zoneDD:Hide()
    end

    bar.note:SetText(NoteText(bots, shown))
    bar.send:SetText(run and "Stop" or "Give order")
    W.SetEnabled(bar.send, run ~= nil or (State.IsConnected() and #bots > 0 and State.IsOrderAllowed(draft.o)
        and (not needsZone or draft.zone ~= nil)))
end
