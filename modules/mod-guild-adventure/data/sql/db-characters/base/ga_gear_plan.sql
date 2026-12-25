-- Profiles are independent copies. A template never owns a character's items.
CREATE TABLE IF NOT EXISTS ga_gear_plan (
    owner_account INT UNSIGNED NOT NULL,
    bot_guid INT UNSIGNED NOT NULL,
    profile TINYINT UNSIGNED NOT NULL,
    class_id TINYINT UNSIGNED NOT NULL,
    template_name VARCHAR(40) NOT NULL DEFAULT '',
    pins VARCHAR(512) NOT NULL DEFAULT '',
    goals VARCHAR(512) NOT NULL DEFAULT '',
    PRIMARY KEY (owner_account, bot_guid, profile, class_id, template_name),
    KEY bot (bot_guid)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
