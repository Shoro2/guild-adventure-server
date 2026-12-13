-- mod-guild-adventure: persistent dungeon & raid run history, loot log, boss timeline markers, and deaths/wipes (GA_characters).
-- Applied by the worldserver's DB updater; idempotent.

CREATE TABLE IF NOT EXISTS `ga_dungeon_run_history` (
    `run_id`        INT UNSIGNED      NOT NULL,
    `owner_account` INT UNSIGNED      NOT NULL,
    `dungeon_id`    INT UNSIGNED      NOT NULL,
    `dungeon_name`  VARCHAR(100)      NOT NULL DEFAULT '',
    `is_raid`       TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `leader_guid`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `leader_name`   VARCHAR(48)       NOT NULL DEFAULT '',
    `started_at`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `ended_at`      INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT '0 = currently running',
    `duration_sec`  INT UNSIGNED      NOT NULL DEFAULT 0,
    `outcome`       TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '0=running, 1=completed, 2=wiped, 3=stopped, 4=failed',
    `outcome_text`  VARCHAR(160)      NOT NULL DEFAULT '',
    `bosses_killed` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
    `bosses_total`  SMALLINT UNSIGNED NOT NULL DEFAULT 0,
    `trash_killed`  INT UNSIGNED      NOT NULL DEFAULT 0,
    `deaths_total`  INT UNSIGNED      NOT NULL DEFAULT 0,
    `wipes_total`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `gold_copper`   BIGINT UNSIGNED   NOT NULL DEFAULT 0,
    `loot_count`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `roster_count`  TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `roster_text`   TEXT              NOT NULL,
    PRIMARY KEY (`run_id`),
    KEY `idx_owner_started` (`owner_account`, `started_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: dungeon & raid run history summaries';

CREATE TABLE IF NOT EXISTS `ga_dungeon_run_loot` (
    `id`            INT UNSIGNED      NOT NULL AUTO_INCREMENT,
    `run_id`        INT UNSIGNED      NOT NULL,
    `offset_sec`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `item_entry`    INT UNSIGNED      NOT NULL,
    `item_name`     VARCHAR(120)      NOT NULL DEFAULT '',
    `quality`       TINYINT UNSIGNED  NOT NULL DEFAULT 1,
    `count`         SMALLINT UNSIGNED NOT NULL DEFAULT 1,
    `disposition`   TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '0=won, 1=storage, 2=disenchant, 3=sold, 4=deleted',
    `roll_type`     TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '0=loot, 1=need, 2=greed, 3=disenchant',
    `winner_guid`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `winner_name`   VARCHAR(48)       NOT NULL DEFAULT '',
    `winner_class`  TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `source_name`   VARCHAR(100)      NOT NULL DEFAULT '',
    PRIMARY KEY (`id`),
    KEY `idx_run` (`run_id`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: loot drops and winners per dungeon/raid run';

CREATE TABLE IF NOT EXISTS `ga_dungeon_run_boss` (
    `id`            INT UNSIGNED      NOT NULL AUTO_INCREMENT,
    `run_id`        INT UNSIGNED      NOT NULL,
    `boss_order`    SMALLINT UNSIGNED NOT NULL DEFAULT 0,
    `boss_entry`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `boss_name`     VARCHAR(100)      NOT NULL DEFAULT '',
    `offset_sec`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `wipes_before`  TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    PRIMARY KEY (`id`),
    KEY `idx_run` (`run_id`, `offset_sec`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: boss kill timeline markers per dungeon/raid run';

CREATE TABLE IF NOT EXISTS `ga_dungeon_run_death` (
    `id`            INT UNSIGNED      NOT NULL AUTO_INCREMENT,
    `run_id`        INT UNSIGNED      NOT NULL,
    `offset_sec`    INT UNSIGNED      NOT NULL DEFAULT 0,
    `is_wipe`       TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '0=death, 1=wipe',
    `victim_guid`   INT UNSIGNED      NOT NULL DEFAULT 0,
    `victim_name`   VARCHAR(48)       NOT NULL DEFAULT '',
    `victim_class`  TINYINT UNSIGNED  NOT NULL DEFAULT 0,
    `killer_entry`  INT UNSIGNED      NOT NULL DEFAULT 0,
    `killer_name`   VARCHAR(100)      NOT NULL DEFAULT '',
    `spell_name`    VARCHAR(80)       NOT NULL DEFAULT '',
    PRIMARY KEY (`id`),
    KEY `idx_run` (`run_id`, `offset_sec`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: deaths and wipes per dungeon/raid run';
