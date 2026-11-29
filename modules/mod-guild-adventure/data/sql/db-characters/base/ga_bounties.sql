-- P2.3: Daily zone bounties / wanted contracts per adventure guild (3 slots per UTC day).
-- Auto-tracked from guild kills and quest completions; rewards Guild Renown and Guild Bank gold.
-- Safe to run repeatedly (idempotent).

CREATE TABLE IF NOT EXISTS `ga_guild_bounty` (
    `owner_account` INT UNSIGNED NOT NULL,
    `day_key`       INT UNSIGNED NOT NULL,
    `slot`          TINYINT UNSIGNED NOT NULL,
    `kind`          VARCHAR(16) NOT NULL,
    `zone_id`       INT UNSIGNED NOT NULL,
    `min_level`     TINYINT UNSIGNED NOT NULL DEFAULT 1,
    `target`        INT UNSIGNED NOT NULL,
    `progress`      INT UNSIGNED NOT NULL DEFAULT 0,
    `renown_reward` INT UNSIGNED NOT NULL DEFAULT 0,
    `copper_reward` INT UNSIGNED NOT NULL DEFAULT 0,
    `completed`     TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `completed_at`  INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`owner_account`, `day_key`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
