-- Gear editor. All writes are explicit. A server preview evaluates the entire draft.
local GA = GuildAdventure
local UI, W, Protocol = GA.UI, GA.UI.W, GA.Protocol
local names = { [0]="Head", "Neck", "Shoulders", "Shirt", "Chest", "Waist", "Legs", "Feet", "Wrists",
    "Hands", "Ring 1", "Ring 2", "Trinket 1", "Trinket 2", "Back", "Main hand", "Off hand", "Ranged" }
local slots = {0, 1, 2, 14, 4, 8, 9, 5, 6, 7, 10, 11, 12, 13, 15, 16, 17}
local gold, green, red, grey = "|cffffd100", "|cff71eb86", "|cffff9259", "|cffaaaaaa"
local frame, refresh, request, changed, open
local function has(mask, slot)
    return math.floor((mask or 0) / 2^slot) % 2 == 1
end

local function unpackPlan(f, pins, goals)
    f.pins, f.goals = {}, {}
    for _, v in ipairs(GA.Codec.Tuples(pins or "")) do f.pins[v[1]] = v[2] end
    for _, v in ipairs(GA.Codec.Tuples(goals or "")) do
        table.insert(f.goals, { id=v[1], count=v[2], exact=v[3], mask=v[4] })
    end
    f.index = 1
end

local function packed(f)
    local pins, goals = {}, {}
    for _, slot in ipairs(slots) do
        if f.pins[slot] then table.insert(pins, slot .. ":" .. f.pins[slot]) end
    end
    for _, v in ipairs(f.goals) do
        table.insert(goals, table.concat({v.id, v.count, v.exact, v.mask}, ":"))
    end
    return table.concat(pins, ","), table.concat(goals, ",")
end

local function show(widget, yes)
    if yes then widget:Show() else widget:Hide() end
end

local function label(parent, text, x, y, width, font)
    local l = W.Label(parent, text, font or "GameFontHighlightSmall")
    l:SetPoint("TOPLEFT", parent, "TOPLEFT", x, -y)
    l:SetWidth(width)
    l:SetHeight(17)
    l:SetWordWrap(false)
    return l
end

local function button(parent, text, x, y, width, click)
    local b = W.Button(parent, text, width, 22, click)
    b:SetPoint("TOPLEFT", parent, "TOPLEFT", x, -y)
    return b
end

local function panel(f)
    local p = CreateFrame("Frame", nil, f)
    p:SetPoint("TOPLEFT", f, "TOPLEFT", 374, -92)
    p:SetWidth(362)
    p:SetHeight(334)
    return p
end

local function switch(f, page)
    f.page, f.hits, f.confirm, f.farmConfirm = page, {}, nil, nil
    f.search:SetText("")
    f.search:ClearFocus()
    refresh(f)
end

local function hint(f, text)
    f.note:SetText(text or "")
end

request = function(f, action, values)
    if f.busy then return end
    local fields = values or {}
    fields.a, fields.g, fields.p = action, f.guid, f.profile
    if action == "save" or action == "template" or action == "preview" then
        fields.pins, fields.goals = packed(f)
    end
    f.busy, f.received = action, false
    refresh(f)
    hint(f, grey .. (action == "preview" and "Checking all goals..." or "Loading...") .. "|r")
    local session = f.session
    f.r = Protocol.Request("GEAR_PLAN", fields, function(ok, code, msg)
        if session ~= f.session then return end
        f.busy = nil
        if not ok or not f.received then
            if action == "preview" then f.valid = false end
            hint(f, red .. (msg or code or "No gear plan response.") .. "|r")
        else
            local messages = {save="Gear plan saved.", template="Template created.", delete="Template deleted."}
            hint(f, messages[action] and green .. messages[action] .. "|r" or f.summary)
        end
        refresh(f)
    end)
end

GA.On("GEAR_PLAN", function(meta, rows)
    local f = frame
    if not f or f.guid ~= meta.g or f.profile ~= meta.p or f.busy ~= meta.a or f.r ~= meta.r then return end
    f.received = true
    if meta.a == "search" then
        f.hits, f.offset = rows, 0
        f.summary = #rows == 0 and "No matches. Try an item ID or another name." or
            (#rows == 24 and "First 24 results. Refine the name for more." or #rows .. " matches.")
        return
    end
    f.templates = {}
    if meta.a ~= "delete" then
        f.data, f.catalog, f.valid = {}, {}, true
        if meta.a == "read" or meta.a == "save" then
            unpackPlan(f, meta.pins, meta.goals)
            f.savedPins, f.savedGoals = packed(f)
            f.loaded = true
        end
    end
    for _, row in ipairs(rows) do
        if row._op == "GPTPL" then
            table.insert(f.templates, row)
        elseif meta.a ~= "delete" then
            if row._op == "GPSET" then f.catalog[row.id] = row end
            if row._op == "GPSLOT" then f.data[row.slot] = row end
        end
    end
    f.templateIndex, f.confirm = nil, nil
    local missing, fixed = 0, 0
    for _, slot in ipairs(slots) do
        local row = f.data[slot]
        if f.pins[slot] then fixed = fixed + 1 end
        if row and row.status == "Missing" then missing = missing + 1 end
    end
    f.summary = fixed .. " fixed  /  " .. #f.goals .. " sets  /  " .. missing .. " missing. " ..
        (missing > 0 and "Select a missing item to see its source." or "Other slots use stat weights.")
end)

changed = function(f)
    f.valid, f.confirm, f.farmConfirm = false, nil, nil
    request(f, "preview")
end

local function find(f)
    local text = f.search:GetText() or ""
    text = string.match(text, "item:(%d+)") or text
    if f.page == "item" and #text < 2 and not tonumber(text) then
        return hint(f, "Enter at least two letters or an item ID.")
    end
    request(f, "search", {slot=f.page == "item" and f.slot or -1, q=text})
end

local function choose(f, row)
    if not row or f.busy then return end
    if f.page == "item" then
        f.pins[f.slot] = row.id
        f.hits = {}
    else
        for _, v in ipairs(f.goals) do
            if v.id == row.id then return hint(f, "This set is already in the plan.") end
        end
        if #f.goals >= 4 then return end
        f.catalog[row.id] = row
        table.insert(f.goals, {id=row.id, count=1, exact=0, mask=0})
        f.index = #f.goals
        switch(f, "sets")
    end
    changed(f)
end

local function build()
    local f = CreateFrame("Frame", "GuildAdventureGearPlan", UIParent)
    f:SetWidth(760)
    f:SetHeight(502)
    f:SetPoint("CENTER", UIParent, "CENTER", 0, 12)
    f:SetFrameStrata("DIALOG")
    f:SetToplevel(true)
    f:SetClampedToScreen(true)
    f:SetBackdrop(W.BACKDROP_DIALOG)
    W.DarkenBackground(f, 0.96)
    f:EnableMouse(true)
    f:SetMovable(true)
    f:RegisterForDrag("LeftButton")
    f:SetScript("OnDragStart", function(self) self:StartMoving() end)
    f:SetScript("OnDragStop", function(self)
        self:StopMovingOrSizing()
        self:Raise() -- it may lie over another dialog now
    end)
    tinsert(UISpecialFrames, "GuildAdventureGearPlan")
    f.title = label(f, "Gear plan", 24, 21, 336, "GameFontNormalLarge")
    f.main = button(f, "Main gear", 382, 18, 110, function() open(f.guid,0) end)
    f.run = button(f, "Dungeon & raid", 496, 18, 146, function() open(f.guid,1) end)
    f.close = button(f, "Close", 652, 18, 82, function()
        local pins, goals = packed(f)
        if (pins ~= f.savedPins or goals ~= f.savedGoals) and not f.discard then
            f.discard = true
            f.close:SetText("Discard")
            return hint(f, "Unsaved changes. Click Discard to close or Save plan to keep them.")
        end
        f:Hide()
    end)
    label(f, "Slot", 26, 59, 70, "GameFontNormal")
    label(f, "Planned / equipped", 106, 59, 166, "GameFontNormal")
    label(f, "Status", 278, 59, 78, "GameFontNormal")
    f.rows = {}
    for i, slot in ipairs(slots) do
        local b = CreateFrame("Button", nil, f)
        b:SetPoint("TOPLEFT", f, "TOPLEFT", 22, -80 - (i-1)*20)
        b:SetWidth(339)
        b:SetHeight(20)
        b:SetHighlightTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight")
        b.name = label(b, "", 4, 1, 77)
        b.item = label(b, "", 84, 1, 168)
        b.status = label(b, "", 256, 1, 82)
        b:SetScript("OnClick", function()
            f.slot = slot
            switch(f, "item")
        end)
        f.rows[slot] = b
    end
    f.tabs = {}
    for i, key in ipairs({"sets","item","templates"}) do
        local title = ({"Sets","Item","Templates"})[i]
        f.tabs[key] = button(f, title, 374 + (i-1)*121, 55, 116, function() switch(f,key) end)
    end
    local sp = panel(f)
    f.setPanel = sp
    f.setButtons = {}
    for i=1,4 do
        f.setButtons[i] = button(sp, "", 0, (i-1)*24, 357, function()
            f.index = i
            refresh(f)
        end)
    end
    f.add = button(sp, "+ Add set", 0, 100, 131, function()
        switch(f, "add")
        find(f)
    end)
    f.remove = button(sp, "Remove set", 231, 100, 126, function()
        table.remove(f.goals,f.index)
        f.index = math.max(1,math.min(f.index,#f.goals))
        changed(f)
    end)
    f.mode = button(sp,"At least",0,135,105,function()
        local v = f.goals[f.index]
        v.exact = 1 - v.exact
        changed(f)
    end)
    f.less = button(sp, "-", 124,135,32,function()
        local v = f.goals[f.index]
        v.count = math.max(1,v.count-1)
        changed(f)
    end)
    f.count = label(sp,"",167,137,26,"GameFontNormal")
    f.more = button(sp,"+",192,135,32,function()
        local v = f.goals[f.index]
        v.count = math.min(17,v.count+1)
        changed(f)
    end)
    f.pieces = label(sp,"pieces",234,137,106)
    f.required = label(sp,"Required slots",0,166,356,"GameFontNormal")
    f.checks = {}
    for i=1,17 do
        local box = W.CheckBox(sp,"",function(self)
            local v = f.goals[f.index]
            local bit = 2^self.slot
            v.mask = has(v.mask,self.slot) and v.mask-bit or v.mask+bit
            changed(f)
        end)
        box:SetPoint("TOPLEFT",sp,"TOPLEFT",((i-1)%3)*118,-186-math.floor((i-1)/3)*23)
        f.checks[i] = box
    end
    f.empty = label(sp,"Add a set or select an equipment slot on the left.",0,14,355)
    local ip = panel(f)
    f.itemPanel = ip
    f.slotTitle = label(ip,"",0,0,353,"GameFontNormal")
    f.worn = label(ip,"",0,22,352)
    f.keep = button(ip,"Keep equipped",0,46,145,function()
        f.pins[f.slot] = f.data[f.slot].w
        changed(f)
    end)
    f.release = button(ip,"Automatic",151,46,103,function()
        f.pins[f.slot] = nil
        changed(f)
    end)
    f.farm = button(ip,"Farm",260,46,96,function()
        if not f.farmConfirm then
            f.farmConfirm = true
            f.farm:SetText("Confirm")
            return hint(f,"Create a guild farm order for one item in storage?")
        end
        local item = f.data[f.slot].id
        f.farmConfirm = false
        f.farm:SetText("Farm")
        Protocol.AddFarmOrder(item,1,1,nil,function(ok,code,msg)
            hint(f,ok and "Guild farm order created." or msg or code)
        end)
    end)
    f.source = label(ip,"",0,76,356)
    local picker = panel(f)
    picker:SetHeight(232)
    picker:ClearAllPoints()
    picker:SetPoint("TOPLEFT",f,"TOPLEFT",374,-190)
    f.picker = picker
    f.searchLabel = label(picker,"",0,1,353,"GameFontNormal")
    f.search = W.EditBox(picker,247,false,80)
    f.search:SetPoint("TOPLEFT", picker, "TOPLEFT", 5,-22)
    f.search:SetScript("OnEnterPressed",function(self) self:ClearFocus(); find(f) end)
    f.find = button(picker,"Find",266,20,90,function() find(f) end)
    if hooksecurefunc and ChatEdit_InsertLink then
        hooksecurefunc("ChatEdit_InsertLink",function(link)
            if link and f.search:IsVisible() and f.search.gaFocused then
                local id = string.match(link,"item:(%d+)")
                if id then f.search:SetText(id); f.search:ClearFocus(); find(f) end
            end
        end)
    end
    f.results = {}
    for i=1,6 do
        f.results[i] = button(picker,"",0,48+(i-1)*25,356,function()
            choose(f,f.hits[f.offset+i])
        end)
    end
    f.previous = button(picker,"Previous",0,202,98,function() f.offset=f.offset-6; refresh(f) end)
    f.next = button(picker,"Next",258,202,98,function() f.offset=f.offset+6; refresh(f) end)
    f.pageText = label(picker,"",140,205,96)
    local tp = panel(f)
    f.templatePanel = tp
    label(tp,"Save a copy for this class and profile",0,4,355,"GameFontNormal")
    f.name = W.EditBox(tp,223,false,40)
    f.name:SetPoint("TOPLEFT",tp,"TOPLEFT",6,-30)
    f.create = button(tp,"Create",244,27,112,function()
        request(f,"template",{name=f.name:GetText()})
    end)
    label(tp,"Load a copy, then save the plan to apply it.",0,75,355)
    f.templatesDD = W.DropDown(tp,318,function()
        local items = {}
        for i,v in ipairs(f.templates) do items[i]={text=v.n,value=i} end
        return items
    end)
    f.templatesDD:SetPoint("TOPLEFT",tp,"TOPLEFT",-13,-98)
    f.templatesDD.onSelect = function(value) f.templateIndex=value; f.confirm=nil; refresh(f) end
    f.load = button(tp,"Load copy",0,139,142,function()
        local v = f.templates[f.templateIndex]
        unpackPlan(f,v.pins,v.goals)
        switch(f,"sets")
        changed(f)
    end)
    f.delete = button(tp,"Delete",244,139,112,function()
        if not f.confirm then f.confirm=true; f.delete:SetText("Confirm"); return end
        request(f,"delete",{name=f.templates[f.templateIndex].n})
    end)
    f.note = label(f,"",25,432,705)
    f.note:SetHeight(20)
    f.revert = button(f,"Revert",476,455,110,function() request(f,"read") end)
    f.save = button(f,"Save plan",593,455,141,function() request(f,"save") end)
    f.profileLabel = label(f,"",26,457,437,"GameFontNormal")
    return f
end

refresh = function(f)
    local pins, goals = packed(f)
    local dirty = pins ~= f.savedPins or goals ~= f.savedGoals
    local ready = f.loaded and not f.busy
    f.discard = false
    f.close:SetText("Close")
    W.SetEnabled(f.close,not f.busy)
    f.title:SetText("Gear plan  -  " .. f.botName)
    f.profileLabel:SetText((f.profile == 0 and "Main gear" or "Dungeon & raid") ..
        (dirty and "    |cffffaa55Unsaved|r" or ""))
    W.SetEnabled(f.main,ready and f.profile ~= 0 and not dirty)
    W.SetEnabled(f.run,ready and f.profile ~= 1 and not dirty)
    W.SetEnabled(f.save,ready and dirty and f.valid)
    W.SetEnabled(f.revert,not f.busy)
    for k,b in pairs(f.tabs) do W.SetEnabled(b,ready and f.page ~= k) end
    show(f.setPanel,f.page=="sets")
    show(f.itemPanel,f.page=="item")
    show(f.templatePanel,f.page=="templates")
    show(f.picker,f.page=="add" or f.page=="item")
    f.picker:ClearAllPoints()
    f.picker:SetPoint("TOPLEFT",f,"TOPLEFT",374,f.page=="item" and -190 or -94)
    for slot,b in pairs(f.rows) do
        local row = f.data[slot] or {}
        local fixed = f.pins[slot]
        local planned = fixed and fixed ~= row.id and ("Item " .. fixed) or row.n
        local status = row.status or ""
        if fixed and (not row.status or status == "Equipped") then status = "Fixed" end
        b.name:SetText((slot==f.slot and f.page=="item" and gold or "") .. names[slot])
        b.item:SetText((planned and gold or grey) .. (planned or (row.w and row.w>0 and row.wn) or "-") .. "|r")
        b.status:SetText(((status=="Missing" or status=="Not usable") and red or fixed and gold or green) .. status .. "|r")
        W.SetEnabled(b,ready)
        W.SetTooltip(b, names[slot], { "Equipped: " .. (row.wn ~= "" and row.wn or "-"),
            "Plan: " .. (planned or "Automatic"), (row.source or ""), "Click to edit this slot." })
    end
    local v = f.goals[f.index]
    for i,b in ipairs(f.setButtons) do
        local goal = f.goals[i]
        show(b,goal)
        if goal then
            local info = f.catalog[goal.id] or {}
            local have, worn = 0, 0
            for _, row in pairs(f.data) do
                if row.ws==goal.id then worn=worn+1 end
                if row.set==goal.id and (row.status=="Equipped" or row.status=="Owned" or
                    row.status=="Role store" or row.status=="Storage") then have=have+1 end
            end
            local text = (info.n or "Set " .. goal.id) .. "  " .. (goal.exact==1 and "=" or "at least ") .. goal.count
            b:SetText((i==f.index and "> " or "") .. text .. "  (" .. have .. " ready)")
            W.SetTooltip(b,text,{worn .. " equipped now, " .. have .. " available for this plan.",
                "Fixed items count once. Missing items keep a fallback."})
            W.SetEnabled(b,ready)
        end
    end
    show(f.empty, not v)
    W.SetEnabled(f.add,ready and #f.goals<4)
    for _, widget in ipairs({f.remove,f.mode,f.less,f.more,f.count,f.pieces,f.required}) do show(widget,v) end
    for _, check in ipairs(f.checks) do check:Hide() end
    if v then
        local info = f.catalog[v.id] or {}
        local mask = info.mask or 0
        local bonus = info.bonus
        f.required:SetText("Required slots" .. (bonus and bonus~="" and ("    |cffffffffSet bonuses at " .. bonus .. "|r") or ""))
        local n = 0
        for _, slot in ipairs(slots) do
            if has(mask,slot) or has(v.mask,slot) then
                n=n+1
                local box = f.checks[n]
                box.slot = slot
                local blocker
                for _, other in ipairs(f.goals) do
                    if other ~= v and has(other.mask,slot) then
                        blocker = "Required by " .. ((f.catalog[other.id] or {}).n or ("set " .. other.id))
                    end
                end
                local planned = f.data[slot]
                if f.pins[slot] and planned and planned.id == f.pins[slot] and planned.set ~= v.id then
                    blocker = "Fixed to " .. (planned.n or ("item " .. f.pins[slot]))
                end
                box.label:SetText(blocker and (red .. names[slot] .. " !|r") or names[slot])
                W.SetTooltip(box,names[slot],blocker or "Require this slot. Leave it clear to let the bot choose.")
                box:SetChecked(has(v.mask, slot))
                box:Show()
                W.SetEnabled(box,ready)
            end
        end
        f.mode:SetText(v.exact==1 and "Exactly" or "At least")
        f.count:SetText(v.count)
        W.SetEnabled(f.mode,ready)
        W.SetEnabled(f.less,ready and v.count>1)
        W.SetEnabled(f.more,ready and v.count<n)
        W.SetEnabled(f.remove,ready)
    end
    local row = f.data[f.slot] or {}
    f.slotTitle:SetText(names[f.slot] .. (f.pins[f.slot] and "  -  Fixed" or ""))
    f.worn:SetText("Equipped: " .. (row.wn ~= "" and row.wn or "-"))
    W.SetEnabled(f.keep,ready and row.w and row.w>0 and row.w~=f.pins[f.slot])
    W.SetEnabled(f.release,ready and f.pins[f.slot])
    W.SetEnabled(f.farm,ready and not dirty and row.farm and row.status=="Missing")
    f.farm:SetText(f.farmConfirm and "Confirm" or "Farm")
    W.SetTooltip(f.farm,"Farm this item","Save first. Uses the guild farm order rules and a target stock of one.")
    f.source:SetText(row.source and row.source~="" and ("Source: "..row.source) or row.status or "Automatic upgrades")
    f.searchLabel:SetText(f.page=="item" and "Item name, ID or Shift-click a link" or "Tier (T1, T2, T2.5, T3), set name or ID")
    W.SetEnabled(f.find,ready)
    for i,b in ipairs(f.results) do
        local hit = f.hits[f.offset+i]
        show(b,hit)
        if hit then
            b:SetText(hit.n .. "  #" .. hit.id)
            W.SetTooltip(b,hit.n,hit.lv and ("Requires level " .. hit.lv) or "Add this set")
            W.SetEnabled(b,ready)
        end
    end
    f.pageText:SetText(#f.hits>0 and (1+f.offset/6) .. " / " .. math.ceil(#f.hits/6) or "")
    show(f.previous,#f.hits>6)
    show(f.next,#f.hits>6)
    W.SetEnabled(f.previous,ready and f.offset>0)
    W.SetEnabled(f.next,ready and f.offset+6<#f.hits)
    local template = f.templates[f.templateIndex]
    f.templatesDD:SetSelected(f.templateIndex,template and template.n or "Select template")
    f.templatesDD:SetEnabled(ready and #f.templates>0)
    W.SetEnabled(f.create,ready and f.valid and (next(f.pins) or #f.goals>0))
    W.SetEnabled(f.load,ready and template)
    W.SetEnabled(f.delete,ready and template)
    f.delete:SetText(f.confirm and "Confirm" or "Delete")
end

open = function(guid,profile)
    local bot = GA.State.GetBot(guid)
    if not bot then return end
    if not frame then frame = build() end
    local f = frame
    f.session = (f.session or 0)+1
    f.guid, f.profile, f.botName = guid, profile, bot.n or "Bot"
    f.data, f.catalog, f.templates, f.hits = {}, {}, {}, {}
    f.slot, f.index, f.offset, f.page = 0,1,0,"sets"
    f.busy, f.valid, f.loaded, f.confirm, f.farmConfirm, f.templateIndex = nil,false,false,nil,nil,nil
    f.savedPins, f.savedGoals = "", ""
    f.search:SetText("")
    f.name:SetText("")
    unpackPlan(f)
    local scale = UI.main and UI.main:GetScale() or 1
    if UIParent:GetWidth() > 0 and UIParent:GetHeight() > 0 then
        scale=math.min(scale,(UIParent:GetWidth()-10)/760,(UIParent:GetHeight()-10)/502)
    end
    f:SetScale(scale)
    f:Show()
    f:Raise() -- above another open dialog ("While you were away"), not in between its parts
    request(f,"read")
    return f
end
UI.OpenGearPlan = open
