#!/usr/bin/env bash
# Build (first time) and start the fpvDROID web receiver in Docker, then open it in Chrome (or Edge).
# Safari and Firefox have no WebUSB, so they cannot reach the adapter.
set -euo pipefail
cd "$(dirname "$0")"

if ! docker info >/dev/null 2>&1; then
  echo "Docker is not running. Start Docker Desktop (or colima) and run this again." >&2
  exit 1
fi

docker compose up -d --build
echo "Waiting for the server..."
for _ in $(seq 1 30); do
  curl -fs http://localhost:8080/healthz >/dev/null 2>&1 && break
  sleep 1
done

URL=http://localhost:8080/
if [ -d "/Applications/Google Chrome.app" ]; then
  open -a "Google Chrome" "$URL"
elif [ -d "/Applications/Microsoft Edge.app" ]; then
  open -a "Microsoft Edge" "$URL"
else
  echo "Open $URL in Chrome or Edge (Safari cannot use USB adapters)."
fi
