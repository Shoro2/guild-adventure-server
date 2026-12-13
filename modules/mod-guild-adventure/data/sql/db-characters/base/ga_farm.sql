-- mod-guild-adventure: farm orders (GA_characters). Applied by the worldserver's DB updater; idempotent.
-- Design: docs/orders.md "Farm orders" (Farming.h, OrderFarm.cpp).

-- The target stock of a bot's farm order: the order ends when the guild storage holds this many of its item.
-- The order itself is the bot's row in ga_bot_order (order_type FARM, zone_id = the item); a bot whose farm order
-- has no target stock has no row here.
CREATE TABLE IF NOT EXISTS `ga_bot_farm` (
    `bot_guid`     INT UNSIGNED NOT NULL,
    `target_stock` INT UNSIGNED NOT NULL DEFAULT 0,
    `set_at`       INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`bot_guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: target stock of farm orders';

-- Guild-wide farm orders: any free AUTO/IDLE bot (up to bot_count), or specific assigned bots, temporarily pause their
-- normal order to farm or buy the item until this order has acquired target_stock items (0 = continuous).
-- source_mode: 0 = auto, 1 = open-world mobs, 2 = vendor purchase (nearest free bot).
CREATE TABLE IF NOT EXISTS `ga_guild_farm_order` (
    `id`            INT UNSIGNED NOT NULL,
    `owner_account` INT UNSIGNED NOT NULL,
    `item_entry`    INT UNSIGNED NOT NULL,
    `target_stock`  INT UNSIGNED NOT NULL DEFAULT 0,
    `progress`      INT UNSIGNED NOT NULL DEFAULT 0,
    `bot_count`     TINYINT UNSIGNED NOT NULL DEFAULT 1,
    `assigned_bots` VARCHAR(128) NOT NULL DEFAULT '',
    `source_mode`   TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `created_at`    INT UNSIGNED NOT NULL DEFAULT 0,
    `workers`       VARCHAR(128) NOT NULL DEFAULT '' COMMENT 'display only: the names of the bots that work it now',
    `elite_group`   TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'display only: 1 while its workers hunt as an elite group',
    `status_note`   VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'display only: what the order does or waits for now',
    PRIMARY KEY (`id`),
    KEY `idx_owner` (`owner_account`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: guild-wide farm orders';

-- Installations whose table predates the display columns get them from Farming::LoadOrders (SHOW COLUMNS / ADD COLUMN).
