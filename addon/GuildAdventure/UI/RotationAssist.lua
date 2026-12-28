-- Rotation assist (docs/take-control.md §5.15, docs/protocol.md §9 "Rotation assist"): you move, turn and pick the target of
-- the character you play by hand, the server's AI casts its rotation. The switch holds for every character of the guild you
-- play, through swaps and watch mode, until you turn it off or the server stops.
--
-- This file makes the Assist button for the control bar (left of Watch, UI/WatchMode.lua) and for the leader panel, which
-- has the only one while you play your leader, and the entry points UI.SetAssist / UI.ToggleAssist (slash command
-- /ga assist, key binding GUILDADVENTURE_ASSIST). A server without the assist leaves CONTROL_STATE^assist out: no button.

local GA = GuildAdventure
local UI = GA.UI
local W = UI.W
local State = GA.State

local buttons = {}
local barButton
local requestPending = false

function UI.SetAssist(on)
    if State.IsConnected() and not State.HasAssist() then
        UI.Notify("This server has no rotation assist.", true)
        return
    end
    if requestPending then
        return
    end
    requestPending = true
    GA.Protocol.Assist(on, UI.RequestCallback(on and "Rotation assist on: you move and pick the target, the AI casts."
        or "Rotation assist off: you cast yourself.", function()
        requestPending = false
        UI.UpdateAssistButtons()
    end))
    UI.UpdateAssistButtons()
end

function UI.ToggleAssist()
    UI.SetAssist(not State.IsAssistOn())
end

local function Refresh(button)
    button:SetText(State.IsAssistOn() and "Assist: on" or "Assist: off")
    W.SetEnabled(button, State.IsConnected() and not State.control.busy and not requestPending)
    if State.HasAssist() then
        button:Show()
    else
        button:Hide()
    end
end

function UI.CreateAssistButton(parent, width, height)
    local button = W.Button(parent, "Assist: off", width, height, function()
        UI.ToggleAssist()
    end)
    W.SetTooltip(button, "Rotation assist", function()
        return { "You move, turn and pick the target; the AI casts the rotation.",
            "It never starts a fight: attack your target first. A key you press yourself goes first.",
            State.IsAssistOn() and "Click to cast yourself again." or "Click to turn it on." }
    end)
    buttons[#buttons + 1] = button
    Refresh(button)
    return button
end

-- Runs after UI.UpdateWatchButton (UI/WatchMode.lua comes first in the .toc), which makes the Watch button.
function UI.UpdateAssistButtons()
    local bar = _G.GuildAdventureControlBar
    if bar and not barButton and State.HasAssist() then
        barButton = UI.CreateAssistButton(bar, 72, 18)
        barButton:SetPoint("TOPRIGHT", bar, "TOPRIGHT", -82, -6)
        bar.title:SetPoint("RIGHT", barButton, "LEFT", -4, 0)
    end
    for _, button in ipairs(buttons) do
        Refresh(button)
    end
end

GA.On("CONTROL", UI.UpdateAssistButtons)
GA.On("CONNECTION", UI.UpdateAssistButtons)
