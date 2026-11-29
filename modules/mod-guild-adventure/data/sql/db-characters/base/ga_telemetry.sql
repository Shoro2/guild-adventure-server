-- mod-guild-adventure: per-bot Black Box flight recorder incidents & level-up scorecards (GA_characters).
-- Applied automatically by the worldserver's DB updater; idempotent.

CREATE TABLE IF NOT EXISTS `ga_bot_incident` (
    `id`            BIGINT UNSIGNED   NOT NULL AUTO_INCREMENT,
    `guid`          INT UNSIGNED      NOT NULL,
    `guild_owner`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `bot_name`      VARCHAR(32)       NOT NULL,
    `bot_level`     TINYINT UNSIGNED  NOT NULL DEFAULT 1,
    `bot_class`     TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `kind`          VARCHAR(32)       NOT NULL,
    `auto_tag`      VARCHAR(64)       NOT NULL DEFAULT '',
    `map_id`        INT UNSIGNED      NOT NULL DEFAULT 0,
    `zone_id`       INT UNSIGNED      NOT NULL DEFAULT 0,
    `zone_name`     VARCHAR(64)       NOT NULL DEFAULT '',
    `pos_x`         FLOAT             NOT NULL DEFAULT 0,
    `pos_y`         FLOAT             NOT NULL DEFAULT 0,
    `pos_z`         FLOAT             NOT NULL DEFAULT 0,
    `killer_entry`  INT UNSIGNED      NOT NULL DEFAULT 0,
    `killer_name`   VARCHAR(64)       NOT NULL DEFAULT '',
    `summary`       VARCHAR(255)      NOT NULL DEFAULT '',
    `blackbox_json` MEDIUMTEXT        NULL,
    `created_at`    BIGINT            NOT NULL,
    PRIMARY KEY (`id`),
    INDEX `idx_ga_bot_inc_guid_time` (`guid`, `created_at`),
    INDEX `idx_ga_bot_inc_kind_tag` (`kind`, `auto_tag`, `created_at`),
    INDEX `idx_ga_bot_inc_time` (`created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: per-bot black box incidents (death, oscillation, stuck)';

CREATE TABLE IF NOT EXISTS `ga_bot_level_milestone` (
    `id`                  BIGINT UNSIGNED   NOT NULL AUTO_INCREMENT,
    `guid`                INT UNSIGNED      NOT NULL,
    `guild_owner`         INT UNSIGNED      NOT NULL DEFAULT 0,
    `bot_name`            VARCHAR(32)       NOT NULL,
    `bot_class`           TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `new_level`           TINYINT UNSIGNED  NOT NULL,
    `played_total_secs`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `level_duration_secs` INT UNSIGNED      NOT NULL DEFAULT 0,
    `deaths_total`        INT UNSIGNED      NOT NULL DEFAULT 0,
    `deaths_this_level`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `kills_total`         BIGINT UNSIGNED   NOT NULL DEFAULT 0,
    `money_copper`        BIGINT UNSIGNED   NOT NULL DEFAULT 0,
    `gear_score`          INT UNSIGNED      NOT NULL DEFAULT 0,
    `zone_id`             INT UNSIGNED      NOT NULL DEFAULT 0,
    `zone_name`           VARCHAR(64)       NOT NULL DEFAULT '',
    `professions_json`    TEXT              NULL,
    `created_at`          BIGINT            NOT NULL,
    PRIMARY KEY (`id`),
    INDEX `idx_ga_bot_lvl_guid` (`guid`, `new_level`),
    INDEX `idx_ga_bot_lvl_time` (`created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: per-bot level-up progression scorecards';
