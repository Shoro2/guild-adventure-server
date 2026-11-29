-- Initializes the four Guild Adventure databases for the Docker Compose stack.
-- Executed once by the MySQL container on a fresh volume.

CREATE DATABASE IF NOT EXISTS `GA_auth` DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
CREATE DATABASE IF NOT EXISTS `GA_world` DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
CREATE DATABASE IF NOT EXISTS `GA_characters` DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
CREATE DATABASE IF NOT EXISTS `GA_playerbots` DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;

GRANT ALL PRIVILEGES ON `GA_auth`.* TO 'ga'@'%';
GRANT ALL PRIVILEGES ON `GA_world`.* TO 'ga'@'%';
GRANT ALL PRIVILEGES ON `GA_characters`.* TO 'ga'@'%';
GRANT ALL PRIVILEGES ON `GA_playerbots`.* TO 'ga'@'%';
FLUSH PRIVILEGES;
