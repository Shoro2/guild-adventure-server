-- Per-guild spec stat weights and per-character overrides (docs/bot-settings.md, StatWeights.h).
-- World defaults live in GA_world.ga_stat_weight; rows here override individual stats on top of them.

CREATE TABLE IF NOT EXISTS `ga_guild_stat_weight` (
    `owner_account` INT UNSIGNED NOT NULL,
    `class` TINYINT UNSIGNED NOT NULL,
    `tab` TINYINT UNSIGNED NOT NULL,
    `variant` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `phase` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `stat` VARCHAR(32) NOT NULL,
    `weight` FLOAT NOT NULL,
    `updated_at` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`owner_account`, `class`, `tab`, `variant`, `phase`, `stat`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure per-guild spec stat weight overrides';

CREATE TABLE IF NOT EXISTS `ga_character_stat_weight` (
    `character_guid` INT UNSIGNED NOT NULL,
    `owner_account` INT UNSIGNED NOT NULL,
    `tab` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `variant` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `stat` VARCHAR(32) NOT NULL,
    `weight` FLOAT NOT NULL,
    `updated_at` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`character_guid`, `tab`, `variant`, `stat`),
    KEY `idx_owner` (`owner_account`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure per-character stat weight overrides';
