/*
 * mod-guild-adventure: what AI-played guild characters say to a client: guild chat throttle and status whispers.
 *
 * mod-playerbots lets bots talk in guild chat (loot, quests, kills, level-ups) and answer each other's lines, which
 * keeps a guild of a few bots talking without pause (the owner, 2026-11-12: [quote left out]). This script keeps the owner's client to one such line every
 * GuildAdventure.BotGuildChat.MinSeconds..MaxSeconds (a new random pause after each line shown); the others are not
 * sent to that client. The bots still hear every line (playerbots reads it in OnPacketSent, before this hook), so
 * nothing changes for their AI.
 *
 * Only guild and officer chat whose sender is a guild character the AI plays right now (state Bot in the guild bot
 * holder, or a watched character) is throttled. What the owner types, what a character he plays says, the module's own
 * messages (system lines, GADV whispers) and guild achievement lines pass untouched.
 *
 * Status whispers: playerbots whispers to a bot's master what the bot does by itself (TellMaster: equipping, looting,
 * quests). The master of a squad or raid member is the character that leads it, so a client that plays or watches the
 * raid's tank got a whisper for every change of gear in the raid. With GuildAdventure.BotWhispers.Enable = 0 a client
 * gets a whisper of an AI-played guild character only within a minute after its player spoke to that bot, or to all of
 * them in group or guild chat, so the answers to commands stay.
 *
 * Thread safety: CanPacketSend runs on the thread that sends, map threads included (bots talk during map updates), so
 * the per-client state sits behind a mutex. GuildBotHolder's entries change only on the world thread outside map
 * updates.
 */

#include "BotSettings.h"
#include "GuildAdventureConfig.h"
#include "GuildAdventureSettings.h"
#include "GuildBotHolder.h"
#include "GameTime.h"
#include "Player.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <mutex>
#include <unordered_map>

using namespace GuildAdventure;

namespace
{
    std::mutex tThrottleLock;
    std::unordered_map<uint32, Milliseconds> tNextLine; // receiving client's account id -> time of its next bot line

    // How long a bot may answer after the player spoke to it.
    constexpr Seconds ANSWER_WINDOW = 60s;

    struct SpokenTo
    {
        Milliseconds allUntil{0};                               // group or guild chat: every bot may answer
        std::unordered_map<ObjectGuid, Milliseconds> botUntil;  // whispers: that bot may answer
    };
    std::unordered_map<uint32, SpokenTo> tSpokenTo;     // the client's account id -> whom its player spoke to

    enum class AILine
    {
        None,
        Guild,
        Whisper
    };

    // uint8 type, int32 language, uint64 sender (ChatHandler::BuildChatPacket)
    AILine ClassifyAILine(WorldPacket const& packet, ObjectGuid& sender)
    {
        if (packet.GetOpcode() != SMSG_MESSAGECHAT || packet.size() < 13)
            return AILine::None;
        uint8 const type = packet.read<uint8>(0);
        bool const whisper = type == CHAT_MSG_WHISPER;
        if (!whisper && type != CHAT_MSG_GUILD && type != CHAT_MSG_OFFICER)
            return AILine::None;
        if (packet.read<uint32>(1) == uint32(LANG_ADDON))
            return AILine::None;
        sender = ObjectGuid(packet.read<uint64>(5));
        if (!sender.IsPlayer() || (!sGuildBotHolder.IsAIDriven(sender) && !sGuildBotHolder.IsWatched(sender)))
            return AILine::None;
        return whisper ? AILine::Whisper : AILine::Guild;
    }

    bool AllowBotWhisper(WorldSession* session, ObjectGuid sender)
    {
        if (sBotSettings.GetForGuild(session->GetAccountId(), Setting::BotWhispersEnable))
            return true;
        Milliseconds const now = GameTime::GetGameTimeMS();
        std::lock_guard<std::mutex> lock(tThrottleLock);
        auto const spoken = tSpokenTo.find(session->GetAccountId());
        if (spoken == tSpokenTo.end())
            return false;
        if (now < spoken->second.allUntil)
            return true;
        auto const bot = spoken->second.botUntil.find(sender);
        return bot != spoken->second.botUntil.end() && now < bot->second;
    }

    // A player at a client spoke: to one bot (receiver) or to all of them (empty).
    void NoteSpokenTo(Player* player, uint32 language, ObjectGuid receiver)
    {
        WorldSession* session = player ? player->GetSession() : nullptr;
        if (!session || session->IsHeadless() || language == LANG_ADDON || !IsModuleEnabled())
            return;
        Milliseconds const until = GameTime::GetGameTimeMS() + ANSWER_WINDOW;
        std::lock_guard<std::mutex> lock(tThrottleLock);
        SpokenTo& spoken = tSpokenTo[session->GetAccountId()];
        if (receiver)
            spoken.botUntil[receiver] = until;
        else
            spoken.allUntil = until;
    }

    bool AllowBotGuildLine(WorldSession* session)
    {
        // The owner's guild (the client's account owns it) decides how often its bots' lines come through.
        Settings settings = GetSettings();
        settings.botGuildChatMinSeconds = uint32(sBotSettings.GetForGuild(session->GetAccountId(), Setting::BotGuildChatMinSeconds));
        settings.botGuildChatMaxSeconds = uint32(sBotSettings.GetForGuild(session->GetAccountId(), Setting::BotGuildChatMaxSeconds));
        if (!settings.botGuildChatMinSeconds)
            return true;
        Milliseconds const now = GameTime::GetGameTimeMS();
        std::lock_guard<std::mutex> lock(tThrottleLock);
        Milliseconds& next = tNextLine[session->GetAccountId()];
        if (now < next)
            return false;
        uint32 const pause = urand(settings.botGuildChatMinSeconds,
            std::max(settings.botGuildChatMinSeconds, settings.botGuildChatMaxSeconds));
        next = now + Seconds(pause);
        return true;
    }
}

class GuildAdventureChatServerScript : public ServerScript
{
public:
    GuildAdventureChatServerScript() : ServerScript("GuildAdventureChatServerScript", {
        SERVERHOOK_CAN_PACKET_SEND
    }) { }

    bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
    {
        if (!session || !IsModuleEnabled())
            return true;
        ObjectGuid sender;
        switch (ClassifyAILine(packet, sender))
        {
            case AILine::Guild:
                return AllowBotGuildLine(session);
            case AILine::Whisper:
                return AllowBotWhisper(session, sender);
            default:
                return true;
        }
    }
};

// Whom the player at a client speaks to: those bots may whisper their answers. The hooks run before the bots read the
// command (this module's scripts come before mod-playerbots'), and they never hold a line back.
class GuildAdventureChatPlayerScript : public PlayerScript
{
public:
    GuildAdventureChatPlayerScript() : PlayerScript("GuildAdventureChatPlayerScript", {
        PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
        PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT,
        PLAYERHOOK_CAN_PLAYER_USE_GUILD_CHAT
    }) { }

    using PlayerScript::OnPlayerCanUseChat;

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 language, std::string& /*msg*/, Player* receiver) override
    {
        if (type == CHAT_MSG_WHISPER && receiver)
            NoteSpokenTo(player, language, receiver->GetGUID());
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 language, std::string& /*msg*/, Group* /*group*/) override
    {
        NoteSpokenTo(player, language, ObjectGuid::Empty);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 language, std::string& /*msg*/, Guild* /*guild*/) override
    {
        NoteSpokenTo(player, language, ObjectGuid::Empty);
        return true;
    }
};

void AddGuildAdventureChatScripts()
{
    new GuildAdventureChatServerScript();
    new GuildAdventureChatPlayerScript();
}
