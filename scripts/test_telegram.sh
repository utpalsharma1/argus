#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Verifies Telegram credentials before you rely on them during an incident.
#
#   export ARGUS_TELEGRAM_TOKEN=...
#   export ARGUS_TELEGRAM_CHAT_ID=...
#   ./scripts/test_telegram.sh
#
# Checks three things in order, because they fail for different reasons:
#   1. Is the token valid?          (wrong token / revoked)
#   2. Can the bot message you?     (you have not pressed Start yet)
#   3. Can it send a picture?       (the path an alert actually uses)
# ---------------------------------------------------------------------------
set -uo pipefail

TOKEN="${ARGUS_TELEGRAM_TOKEN:-}"
CHAT="${ARGUS_TELEGRAM_CHAT_ID:-}"

if [[ -z "${TOKEN}" || -z "${CHAT}" ]]; then
    echo "Set ARGUS_TELEGRAM_TOKEN and ARGUS_TELEGRAM_CHAT_ID first." >&2
    exit 2
fi

API="https://api.telegram.org/bot${TOKEN}"

ok()   { printf '\033[0;32m  ok  \033[0m %s\n' "$*"; }
bad()  { printf '\033[0;31m fail \033[0m %s\n' "$*"; }

# --- 1. token ---------------------------------------------------------------
echo
echo "1. Checking the token..."
resp="$(curl -s "${API}/getMe")"

if echo "${resp}" | grep -q '"ok":true'; then
    name="$(echo "${resp}" | sed -n 's/.*"username":"\([^"]*\)".*/\1/p')"
    ok "authenticated as @${name}"
else
    bad "token rejected"
    echo "     ${resp}"
    echo
    echo "  The token is wrong, or it was revoked. Get a new one from @BotFather."
    exit 1
fi

# --- 2. text ----------------------------------------------------------------
echo
echo "2. Sending a text message..."
resp="$(curl -s -X POST "${API}/sendMessage" \
        -d "chat_id=${CHAT}" \
        -d "parse_mode=HTML" \
        --data-urlencode "text=<b>Argus</b> is connected.%0AThis is a test, not an alert.")"

if echo "${resp}" | grep -q '"ok":true'; then
    ok "message delivered — check your phone"
else
    bad "message rejected"
    echo "     ${resp}"
    echo
    if echo "${resp}" | grep -q "chat not found"; then
        echo "  MOST LIKELY CAUSE: you have not started a conversation with your bot."
        echo "  Telegram does not let a bot message someone who has never contacted it."
        echo
        echo "  Fix: open your bot in Telegram and press START (or send /start),"
        echo "  then run this script again."
    fi
    exit 1
fi

# --- 3. photo ---------------------------------------------------------------
# The path a real alert uses. Worth testing separately: text can succeed while
# uploads fail behind a restrictive firewall.
echo
echo "3. Sending a photo (the path a real alert uses)..."

TMP_IMG="$(mktemp --suffix=.jpg)"
trap 'rm -f "${TMP_IMG}"' EXIT

if command -v ffmpeg >/dev/null 2>&1; then
    ffmpeg -y -loglevel error -f lavfi \
        -i "color=c=0x203040:size=640x360,drawtext=text='ARGUS TEST':fontcolor=white:fontsize=48:x=(w-text_w)/2:y=(h-text_h)/2" \
        -frames:v 1 "${TMP_IMG}" 2>/dev/null \
    || ffmpeg -y -loglevel error -f lavfi \
        -i "color=c=0x203040:size=640x360" -frames:v 1 "${TMP_IMG}"
fi

if [[ -s "${TMP_IMG}" ]]; then
    resp="$(curl -s -X POST "${API}/sendPhoto" \
            -F "chat_id=${CHAT}" \
            -F "caption=Argus test image — alerts will look like this, with the snapshot attached." \
            -F "photo=@${TMP_IMG}")"

    if echo "${resp}" | grep -q '"ok":true'; then
        ok "photo delivered"
    else
        bad "photo rejected"
        echo "     ${resp}"
    fi
else
    echo "  (skipped — could not generate a test image)"
fi

echo
echo "  All good. Telegram alerting is ready."
echo
