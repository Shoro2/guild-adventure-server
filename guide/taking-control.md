# Taking control

You can play any of your bots yourself, with its own bags, spells, talents, action bars, quest log and pet. Neither
character logs out: the one you leave goes on with its order while you play the other.

## Spectating a bot

### Watching a raid from the tank

Open **Dungeons** and press **Watch tank** beside the active raid. **View** beside the
raid leader on **Roster** does the same thing. Your client switches to the tank with
Watch enabled. If either character is fighting, the switch waits for a break. Press
the same button again to cancel. In an instance the switch goes through character
selection. Choose the tank there if your client does not enter automatically.

The AI keeps playing the tank. You see the raid from that character, with its normal
unit frames and action bars. Open the guild window with **/ga**. Click a bot in the
raid panel to inspect it. **X** hides the panel and **Watch tank** brings it back.
**Return to leader** switches characters. **Take over** gives you manual control
of the tank, so use it only if you intend to play.

### Viewing another bot

Open **Roster** and click **View** beside an active bot. The bot keeps its order and its AI. Stand still,
out of combat and in the same instance and phase for the bot camera. Your character stays where you left it
and remains vulnerable. The panel always shows the bot's target. In camera mode, the GA client with
**GuildAdventureClient.dll build 5** also selects the visible target in the standard WoW target frame.
Closing the panel restores your previous selection if it is still visible. In **Remote** view the panel shows the target
and raid from anywhere, while your own camera and selection stay with your character.

Drag the panel to move it. Click another bot's health bar to switch, **−** to fold the grid or **X** to stop.
The grid shows health and a blue mana strip where applicable. Red names indicate deaths. Hover for percentages.
The panel includes combat time, boss health, run progress, survivors, deaths, wipes and the last three epic or
legendary drops recorded for that run. It lists guild members in the observed bot's group and instance.

## Taking over a bot

1. Press **Play** on the roster, or **Take control** in the bot's details.
2. Your client goes to the character screen. The bot is listed there although it lives on another account.
3. Select it and press **Enter World**. You are now playing the bot where it stands.

While you play a bot, the [control bar](the-window.md#the-control-bar) at the top of the screen offers **Return to
leader**, a quick switch to another bot, **Watch / Take over** and **Details**. Going back to your leader or on to
another bot works the same way, through the character screen.

Good to know:

- **In a fight** a switch is refused. The addon keeps your request and switches as soon as the fight is over ("Waiting
  for the fight to end" on the control bar); press the button again to cancel it.
- A switch is also refused while either character is flying, on a vehicle, in a duel or trade, charmed or dead.
- Your account needs a free character slot (at most 10 characters per account) for the bot to be listed.
- If you log out while playing a bot, the bot goes back to its order and plays on. Your leader logs out with you
  unless it has an order of its own ([Orders](orders.md#your-leader)).

## Watch mode

While you play a bot you can let the AI play it on with its order and just watch: press **Watch** on the control bar
(or `/ga watch`, or its key binding). The character stays yours on the screen; its movement keys are locked while the
AI plays. **Take over** gives you the controls back at once — or, if the character is currently on a flight path, keeps
the bar open with *"Taking over when the flight lands..."* (with a **Cancel** option) and hands back manual control as
soon as the flight lands.

Watch mode starts automatically when you log in and whenever you switch to a bot or to your leader, as long as your
leader has an order other than **Hold position**. When your leader is on **Hold position**, you stay in manual control
immediately.

## Rotation assist

You move, turn and pick the target; the AI casts your rotation. Press **Assist** on the control bar, or in the leader panel
of the **Overview** tab while you play your leader (or `/ga assist`, or its key binding). It stays on through character
swaps and pauses while you watch. After a restart of the server it is off.

It never starts a fight, so attack your target first (right click). It stops casting at what is not in front of you, only
casts what can be cast on the run while you move, and drinks no potions. A key you press yourself goes first.

## Playing along in a dungeon run

Your own character can join a dungeon run of your bots, played by you or by the AI, and you can switch between the two
at any time: see [Dungeons and raids](dungeons-and-raids.md#playing-along).
