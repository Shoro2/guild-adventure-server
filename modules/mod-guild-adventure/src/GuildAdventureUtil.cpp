/*
 * Small helpers shared by the module's services. See GuildAdventureUtil.h.
 */

#include "GuildAdventureUtil.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Player.h"
#include "StringFormat.h"
#include "World.h"

uint32 GuildAdventure::Now()
{
    return uint32(GameTime::GetGameTime().count());
}

char const* GuildAdventure::DbcText(char const* const* field, std::size_t count, char const* fallback)
{
    if (!field || !count)
        return fallback ? fallback : "";
    std::size_t const def = std::size_t(sWorld->GetDefaultDbcLocale());
    if (def < count && field[def] && field[def][0])
        return field[def];
    if (std::size_t(LOCALE_enUS) < count && field[LOCALE_enUS] && field[LOCALE_enUS][0])
        return field[LOCALE_enUS];
    for (std::size_t i = 0; i < count; ++i)
        if (field[i] && field[i][0])
            return field[i];
    return fallback ? fallback : "";
}

std::string GuildAdventure::GetAreaName(uint32 areaId)
{
    if (!areaId)
        return {};

    AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaId);
    if (!area)
        return {};

    return DbcText(area->area_name);
}

std::string GuildAdventure::ProfessionSkillSummary(Player const* player)
{
    std::string skills;
    if (!player)
        return skills;
    auto add = [&](uint16 skill)
    {
        if (!player->HasSkill(skill))
            return;
        if (!skills.empty())
            skills += ',';
        skills += Acore::StringFormat("{}:{}:{}", skill, player->GetPureSkillValue(skill), player->GetPureMaxSkillValue(skill));
    };
    for (uint16 skill : PrimaryProfessionSkills)
        add(skill);
    for (uint16 skill : SecondaryProfessionSkills)
        add(skill);
    return skills;
}
