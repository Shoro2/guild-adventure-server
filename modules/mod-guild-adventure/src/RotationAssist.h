/*
 * Rotation assist (docs/take-control.md §5.15): the owner plays a character by hand - moves, turns, picks the target -
 * and the AI presses the buttons of its fight profile.
 *
 * The character carries the same kind of playerbots AI as a placeholder (GuildBotHolder.h): playerbots never updates
 * it, so nothing of it follows, loots, trades, answers chat or starts a fight. Assist::Step runs only the combat engine
 * of that AI, on the owner's own target, and a gate on that engine lets through nothing but spells, the auto attacks and
 * trinkets. What moves or turns the character, takes another target or drops it is refused by default, not by a list of
 * names, so an action a later mod-playerbots adds is refused as well.
 *
 * It never opens a fight: it acts on a target that is already fighting the owner's side, or that the owner attacks
 * (right click). A key the owner presses himself goes first.
 */

#ifndef MOD_GUILD_ADVENTURE_ROTATION_ASSIST_H
#define MOD_GUILD_ADVENTURE_ROTATION_ASSIST_H

#include "ObjectGuid.h"
#include <string>

class Player;

namespace GuildAdventure::Assist
{
    // The character's AI is there for the assist (GuildBotHolder). Set on the world thread; IsSet from any thread.
    void Set(ObjectGuid guid, bool on);
    bool IsSet(ObjectGuid guid);

    // While a Scope of the character lives on this thread, BotDriver::GetAI gives its AI although it is a placeholder:
    // the fight profile and the module's own actions work as for a bot.
    class Scope
    {
    public:
        explicit Scope(ObjectGuid guid);
        ~Scope();
        Scope(Scope const&) = delete;
        Scope& operator=(Scope const&) = delete;

    private:
        ObjectGuid _before;
    };
    bool InScope(ObjectGuid guid);

    // World thread, every second: the strategies of its talents and its fight profile, put in again after a change.
    void Prepare(Player* player);
    // Map thread, from Player::Update: at most one action of the rotation.
    void Step(Player* player, uint32 diff);
    // The owner's client cast a spell or used an item: the assist holds back for a moment. Any thread.
    void NoteManualCast(ObjectGuid guid);

    // One line for ".ga assist status".
    std::string Describe(ObjectGuid guid);
}

#endif
