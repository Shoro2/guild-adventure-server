# Guild Adventure — Docker Setup

Self-contained Docker Compose stack for running Guild Adventure (MySQL 8.4 + AzerothCore `authserver` + `worldserver` with `mod-playerbots`, `mod-ah-bot-plus`, `mod-autolearn-skills`, and `mod-guild-adventure`).

## Prerequisites

- Docker Engine with Compose v2 (`docker compose`) and BuildKit enabled
- Extracted 3.3.5a client data (`dbc`, `maps`, `vmaps`, `mmaps`), or set `GA_AUTO_DOWNLOAD_CLIENT_DATA=1` in `docker/.env`
- At least 8 GB RAM and 20 GB free disk space for the initial C++ build

## Quick Start

1. Copy the environment template and change the database passwords:

   ```bash
   cp docker/.env.example docker/.env
   ```

2. Provide server data (`dbc`, `maps`, `vmaps`, `mmaps`):
   - **Option A (bind mount):** replace `ga-client-data:/azerothcore/data` in `docker/docker-compose.yml` with `/path/to/your/data:/azerothcore/data:ro`.
   - **Option B (auto-download):** set `GA_AUTO_DOWNLOAD_CLIENT_DATA=1` in `docker/.env`.

3. Build and start the stack from the repository root:

   ```bash
   DOCKER_BUILDKIT=1 docker compose -f docker/docker-compose.yml --env-file docker/.env up -d --build
   ```

   Rebuilds reuse the BuildKit `ccache` volume automatically.

4. Wait for the first worldserver startup to populate `GA_auth`, `GA_world`, `GA_characters`, and `GA_playerbots` (check with `docker logs -f ga-worldserver`), then point the realm entry at your host and create your account:

   ```bash
   docker exec -i ga-database mysql -uroot -p"$GA_MYSQL_ROOT_PASSWORD" GA_auth \
     -e "UPDATE realmlist SET name='Guild Adventure', address='127.0.0.1', localAddress='127.0.0.1', port=8086 WHERE id=1;"

   docker attach ga-worldserver
   # Inside the worldserver console:
   account create myuser mypass
   account set gmlevel myuser 3 -1
   # Detach without stopping the container: Ctrl+P followed by Ctrl+Q
   ```

5. Point your 3.3.5a client's `realmlist.wtf` to `set realmlist 127.0.0.1:3725`, install `addon/GuildAdventure` into `Interface/AddOns/GuildAdventure`, and log in.

## Customizing Configuration

Edit files in `docker/conf/` (`authserver.conf`, `worldserver.conf`, `playerbots.conf`, `mod_guild_adventure.conf`, `mod_autolearn_skills.conf`) and restart the container:

```bash
docker compose -f docker/docker-compose.yml --env-file docker/.env restart ac-worldserver
```

At container start, `docker/entrypoint.sh` merges every override key onto the installed `.conf.dist` templates without losing any upstream defaults.
