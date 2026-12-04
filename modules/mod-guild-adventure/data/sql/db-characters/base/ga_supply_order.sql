-- Guild Adventure: the craft orders and guild farm orders the supply resolver made (CraftOrders::ResolveSupply,
-- docs/orders.md "Craft orders"). The resolver keeps such an order at the real remaining demand of the guild's own
-- orders and takes it away when that demand is met; orders the leader made are never touched.
CREATE TABLE IF NOT EXISTS `ga_supply_order` (
    `owner_account` INT UNSIGNED NOT NULL,
    `kind` TINYINT UNSIGNED NOT NULL COMMENT '1 craft order (ga_craft_order), 2 guild farm order (ga_guild_farm_order)',
    `order_id` INT UNSIGNED NOT NULL,
    `item_entry` INT UNSIGNED NOT NULL,
    `created_at` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`kind`, `order_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='Guild Adventure: craft and farm orders made by the supply resolver';
