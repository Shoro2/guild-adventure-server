#!/usr/bin/env bash
set -euo pipefail

# Merges each *.conf.dist template with overrides from /azerothcore/conf-overrides/
# and environment-injected database/port settings before starting authserver or worldserver.

SERVICE="${GA_SERVICE:-worldserver}"
DB_HOST="${GA_DB_HOST:-ac-database}"
DB_PORT="${GA_DB_PORT:-3306}"
DB_USER="${GA_DB_USER:-ga}"
DB_PASS="${GA_DB_PASSWORD:-ga_pass_change_me}"
AUTH_PORT="${GA_AUTH_PORT:-3725}"
WORLD_PORT="${GA_WORLD_PORT:-8086}"
SOAP_PORT="${GA_SOAP_PORT:-7880}"

python3 - <<'PYEOF'
import os
import re
from pathlib import Path

etc = Path("/azerothcore/etc")
overrides = Path("/azerothcore/conf-overrides")

db_host = os.environ.get("GA_DB_HOST", "ac-database")
db_port = os.environ.get("GA_DB_PORT", "3306")
db_user = os.environ.get("GA_DB_USER", "ga")
db_pass = os.environ.get("GA_DB_PASSWORD", "ga_pass_change_me")
auth_port = os.environ.get("GA_AUTH_PORT", "3725")
world_port = os.environ.get("GA_WORLD_PORT", "8086")
soap_port = os.environ.get("GA_SOAP_PORT", "7880")

def db_info(db_name: str) -> str:
    return f'"{db_host};{db_port};{db_user};{db_pass};{db_name}"'

env_overrides = {
    "authserver.conf": {
        "RealmServerPort": auth_port,
        "LoginDatabaseInfo": db_info("GA_auth"),
        "LogsDir": '"/azerothcore/logs"',
        "SourceDirectory": '"/azerothcore/source"',
        "MySQLExecutable": '"/usr/bin/mysql"',
    },
    "worldserver.conf": {
        "WorldServerPort": world_port,
        "LoginDatabaseInfo": db_info("GA_auth"),
        "WorldDatabaseInfo": db_info("GA_world"),
        "CharacterDatabaseInfo": db_info("GA_characters"),
        "DataDir": '"/azerothcore/data"',
        "LogsDir": '"/azerothcore/logs"',
        "SourceDirectory": '"/azerothcore/source"',
        "MySQLExecutable": '"/usr/bin/mysql"',
        "SOAP.Port": soap_port,
    },
    "playerbots.conf": {
        "PlayerbotsDatabaseInfo": db_info("GA_playerbots"),
    },
}

def parse_override_file(path: Path) -> dict[str, str]:
    values = {}
    if not path.is_file():
        return values
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("[") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        values[k.strip()] = v.strip()
    return values

def apply_conf(dist_path: Path, target_path: Path, kv: dict[str, str]) -> None:
    text = dist_path.read_text(encoding="utf-8", errors="replace")
    extra = []
    for key, val in kv.items():
        pat = re.compile(r"(?m)^(\s*)" + re.escape(key) + r"\s*=.*$")
        if pat.search(text):
            text = pat.sub(lambda m: f"{m.group(1)}{key} = {val}", text, count=1)
        else:
            extra.append(f"{key} = {val}")
    if extra:
        text = text.rstrip() + "\n\n# Added by docker/entrypoint.sh\n" + "\n".join(extra) + "\n"
    target_path.write_text(text, encoding="utf-8")

for dist in list(etc.glob("*.conf.dist")) + list((etc / "modules").glob("*.conf.dist")):
    target = dist.with_suffix("")
    name = target.name
    merged = {}
    merged.update(parse_override_file(overrides / name))
    merged.update(env_overrides.get(name, {}))
    apply_conf(dist, target, merged)
PYEOF

if [ "${SERVICE}" = "authserver" ]; then
    exec /azerothcore/bin/authserver -c /azerothcore/etc/authserver.conf
else
    exec /azerothcore/bin/worldserver -c /azerothcore/etc/worldserver.conf
fi
