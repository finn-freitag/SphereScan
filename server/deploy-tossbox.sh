#!/bin/bash
# Deploys core + server to the production TossBox container (native, systemd, Caddy).
# Works for the first setup and for updates. The access token stays on the container.
# usage: deploy-tossbox.sh HOSTNAME     public host name of the container; its first part is the device name
set -e
HOST=${1:?usage: deploy-tossbox.sh HOSTNAME}
BOX=${HOST%%.*}
T="python3 $HOME/.claude/skills/tossbox/scripts/tb.py"
cd "$(dirname "$0")/.."
$T ssh "$BOX" 'mkdir -p ~/src'
$T push "$BOX" ./core/ /home/tossbox/src/core/
$T push "$BOX" ./server/ /home/tossbox/src/server/
# build outside the pushed tree (a pushed local core/build would carry a foreign CMake cache)
$T ssh "$BOX" 'set -eo pipefail; export DEBIAN_FRONTEND=noninteractive
  command -v caddy >/dev/null && command -v cmake >/dev/null || { sudo apt-get update -qq
    sudo apt-get install -y -qq --no-install-recommends g++ cmake make libopencv-dev python3 python3-venv caddy curl unattended-upgrades >/dev/null; }
  cd ~/src && rm -rf core/build && cmake -S core -B ~/build-core -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build ~/build-core -j2 | tail -1
  sudo install -m755 ~/build-core/spherescan-cli /usr/local/bin/
  id spherescan >/dev/null 2>&1 || sudo useradd -r -d /var/lib/spherescan -s /usr/sbin/nologin spherescan
  sudo install -d -o spherescan /var/lib/spherescan; sudo install -d /opt/spherescan /etc/spherescan
  [ -d /opt/spherescan/venv ] || sudo python3 -m venv /opt/spherescan/venv
  sudo cp server/app.py server/requirements.txt /opt/spherescan/ && sudo /opt/spherescan/venv/bin/pip install -q -r /opt/spherescan/requirements.txt
  sudo test -s /etc/spherescan/env || printf "SPHERESCAN_TOKEN=%s\nSPHERESCAN_DATA=/var/lib/spherescan\nSPHERESCAN_CACHE_MB=1024\nSPHERESCAN_JOB_TTL_HOURS=72\n" \
    "$(python3 -c "import secrets; print(secrets.token_urlsafe(32))")" | sudo install -m600 /dev/stdin /etc/spherescan/env
  sudo tee /etc/systemd/system/spherescan.service >/dev/null <<EOF
[Unit]
Description=SphereScan processing server
After=network.target

[Service]
User=spherescan
EnvironmentFile=/etc/spherescan/env
Environment=PYTHONUNBUFFERED=1
WorkingDirectory=/opt/spherescan
ExecStart=/opt/spherescan/venv/bin/uvicorn app:app --host 127.0.0.1 --port 8080 --proxy-headers
Restart=always
MemoryMax=3600M

[Install]
WantedBy=multi-user.target
EOF
  printf "%s {\n  reverse_proxy 127.0.0.1:8080\n}\n" "'"$HOST"'" | sudo tee /etc/caddy/Caddyfile >/dev/null
  sudo systemctl daemon-reload; sudo systemctl enable -q spherescan caddy; sudo systemctl restart spherescan; sudo systemctl reload-or-restart caddy
  sleep 2; systemctl is-active spherescan caddy'
