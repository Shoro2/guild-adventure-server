-- P2.1: Per-bot compact order queue metadata (farm target stock and optional step timeout in minutes).
-- Queued orders themselves use the existing ga_bot_order table at queue_pos = 1..5 (queue_pos = 0 is the active order).
-- Safe to run repeatedly (idempotent).

CREATE TABLE IF NOT EXISTS `ga_bot_order_queue_meta` (
    `bot_guid`    INT UNSIGNED NOT NULL,
    `queue_pos`   TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `farm_target` INT UNSIGNED NOT NULL DEFAULT 0,
    `timeout_min` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`bot_guid`, `queue_pos`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
