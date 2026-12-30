-- Guild Adventure: the raid a guild prepares for (RaidPreparation, docs/orders.md "Prepare a raid"): at most one per guild.
CREATE TABLE IF NOT EXISTS `ga_raid_preparation` (
    `owner_account` INT UNSIGNED NOT NULL,
    `dungeon_id` INT UNSIGNED NOT NULL COMMENT 'LFGDungeons.dbc',
    `runs` TINYINT UNSIGNED NOT NULL DEFAULT 1,
    `started_at` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`owner_account`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: the raid a guild prepares for';

-- What the preparation has ordered from the guild's crafters, by item.
CREATE TABLE IF NOT EXISTS `ga_raid_preparation_order` (
    `owner_account` INT UNSIGNED NOT NULL,
    `item_entry` INT UNSIGNED NOT NULL,
    `ordered` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`owner_account`, `item_entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: craft orders of a raid preparation';
