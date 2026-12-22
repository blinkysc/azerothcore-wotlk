#!/bin/bash

set -euo pipefail

echo "install modules"

clone_module() {
    local branch="$1" url="$2" dest="$3"
    GIT_TERMINAL_PROMPT=0 git clone --depth=1 --single-branch --branch="$branch" "$url" "$dest" \
        || {
            rm -rf "$dest"
            sleep 2
            GIT_TERMINAL_PROMPT=0 git clone --depth=1 --single-branch --branch="$branch" "$url" "$dest"
        }
}
export -f clone_module

# Format: <branch> <url> <dest>
grep -vE '^[[:space:]]*(#|$)' <<'EOF' | xargs -P 12 -n 3 bash -c 'clone_module "$1" "$2" "$3"' _
master https://github.com/azerothcore/mod-1v1-arena modules/mod-1v1-arena
master https://github.com/azerothcore/mod-account-mounts modules/mod-account-mounts
master https://github.com/azerothcore/mod-ah-bot modules/mod-ah-bot
master https://github.com/azerothcore/mod-anticheat modules/mod-anticheat
master https://github.com/azerothcore/mod-antifarming modules/mod-antifarming
master https://github.com/azerothcore/mod-arena-3v3-solo-queue modules/mod-arena-3v3-solo-queue
main   https://github.com/azerothcore/mod-arena-replay modules/mod-arena-replay
master https://github.com/azerothcore/mod-auto-revive modules/mod-auto-revive
master https://github.com/azerothcore/mod-autobalance modules/mod-autobalance
# NOTE: disabled because it causes DB error
# master https://github.com/azerothcore/mod-azerothshard.git modules/mod-azerothshard
master https://github.com/azerothcore/mod-better-item-reloading modules/mod-better-item-reloading
master https://github.com/azerothcore/mod-bg-item-reward modules/mod-bg-item-reward
master https://github.com/azerothcore/mod-bg-reward modules/mod-bg-reward
master https://github.com/azerothcore/mod-boss-announcer modules/mod-boss-announcer
master https://github.com/azerothcore/mod-breaking-news-override modules/mod-breaking-news-override
master https://github.com/azerothcore/mod-buff-command modules/mod-buff-command
master https://github.com/azerothcore/mod-cfbg modules/mod-cfbg
master https://github.com/azerothcore/mod-character-tools modules/mod-character-tools
master https://github.com/azerothcore/mod-chat-login modules/mod-chat-login
master https://github.com/azerothcore/mod-chat-transmitter modules/mod-chat-transmitter
# NOTE: disabled because it causes DB startup error
# master https://github.com/azerothcore/mod-chromie-xp modules/mod-chromie-xp
master https://github.com/azerothcore/mod-congrats-on-level modules/mod-congrats-on-level
master https://github.com/azerothcore/mod-costumes modules/mod-costumes
master https://github.com/azerothcore/mod-cta-switch modules/mod-cta-switch
master https://github.com/azerothcore/mod-custom-login modules/mod-custom-login
master https://github.com/azerothcore/mod-desertion-warnings modules/mod-desertion-warnings
master https://github.com/azerothcore/mod-detailed-logging modules/mod-detailed-logging
main   https://github.com/azerothcore/mod-dmf-switch modules/mod-dmf-switch
master https://github.com/azerothcore/mod-duel-reset modules/mod-duel-reset
master https://github.com/azerothcore/mod-dynamic-xp modules/mod-dynamic-xp
master https://github.com/azerothcore/mod-ale modules/mod-ale
master https://github.com/azerothcore/mod-emblem-transfer modules/mod-emblem-transfer
master https://github.com/azerothcore/mod-fireworks-on-level modules/mod-fireworks-on-level
main   https://github.com/azerothcore/mod-global-chat modules/mod-global-chat
master https://github.com/azerothcore/mod-guild-zone-system modules/mod-guild-zone-system
master https://github.com/azerothcore/mod-guildhouse modules/mod-guildhouse
master https://github.com/azerothcore/mod-individual-xp modules/mod-individual-xp
master https://github.com/azerothcore/mod-instance-reset modules/mod-instance-reset
master https://github.com/azerothcore/mod-instanced-worldbosses modules/mod-instanced-worldbosses
master https://github.com/azerothcore/mod-ip-tracker modules/mod-ip-tracker
master https://github.com/azerothcore/mod-item-level-up modules/mod-item-level-up
master https://github.com/azerothcore/mod-keep-out modules/mod-keep-out
master https://github.com/azerothcore/mod-learn-highest-talent modules/mod-learn-highest-talent
master https://github.com/azerothcore/mod-learn-spells modules/mod-learn-spells
main   https://github.com/azerothcore/mod-low-level-arena modules/mod-low-level-arena
master https://github.com/azerothcore/mod-low-level-rbg modules/mod-low-level-rbg
master https://github.com/azerothcore/mod-mall-teleport modules/mod-mall-teleport
master https://github.com/azerothcore/mod-morph-all-players modules/mod-morph-all-players
master https://github.com/azerothcore/mod-morphsummon modules/mod-morphsummon
master https://github.com/azerothcore/mod-multi-client-check modules/mod-multi-client-check
master https://github.com/azerothcore/mod-notify-muted modules/mod-notify-muted
master https://github.com/azerothcore/mod-npc-all-mounts modules/mod-npc-all-mounts
master https://github.com/azerothcore/mod-npc-beastmaster modules/mod-npc-beastmaster
master https://github.com/azerothcore/mod-npc-buffer modules/mod-npc-buffer
master https://github.com/azerothcore/mod-npc-codebox modules/mod-npc-codebox
master https://github.com/azerothcore/mod-npc-enchanter modules/mod-npc-enchanter
master https://github.com/azerothcore/mod-npc-free-professions modules/mod-npc-free-professions
master https://github.com/azerothcore/mod-npc-gambler modules/mod-npc-gambler
master https://github.com/azerothcore/mod-npc-morph modules/mod-npc-morph
master https://github.com/azerothcore/mod-npc-services modules/mod-npc-services
# not yet on azerothcore github
master https://github.com/gozzim/mod-npc-spectator modules/mod-npc-spectator
master https://github.com/azerothcore/mod-npc-talent-template modules/mod-npc-talent-template
master https://github.com/azerothcore/mod-npc-titles-tokens modules/mod-npc-titles-tokens
master https://github.com/azerothcore/mod-phased-duels modules/mod-phased-duels
# outdated
# master https://github.com/azerothcore/mod-playerbots modules/mod-playerbots
master https://github.com/azerothcore/mod-pocket-portal modules/mod-pocket-portal
master https://github.com/azerothcore/mod-premium modules/mod-premium
main   https://github.com/azerothcore/mod-progression-system.git modules/mod-progression-system
master https://github.com/azerothcore/mod-promotion-azerothcore modules/mod-promotion-azerothcore
master https://github.com/azerothcore/mod-ptr-template modules/mod-ptr-template
master https://github.com/azerothcore/mod-pvp-quests modules/mod-pvp-quests
master https://github.com/azerothcore/mod-pvp-titles modules/mod-pvp-titles
master https://github.com/azerothcore/mod-pvp-zones modules/mod-pvp-zones
master https://github.com/azerothcore/mod-pvpscript modules/mod-pvpscript
master https://github.com/azerothcore/mod-pvpstats-announcer modules/mod-pvpstats-announcer
master https://github.com/azerothcore/mod-quest-status modules/mod-quest-status
main   https://github.com/azerothcore/mod-queue-list-cache modules/mod-queue-list-cache
master https://github.com/azerothcore/mod-quick-teleport modules/mod-quick-teleport
main   https://github.com/azerothcore/mod-racial-trait-swap modules/mod-racial-trait-swap
master https://github.com/azerothcore/mod-random-enchants modules/mod-random-enchants
master https://github.com/azerothcore/mod-rdf-expansion modules/mod-rdf-expansion
master https://github.com/azerothcore/mod-resurrection-scroll modules/mod-resurrection-scroll
master https://github.com/azerothcore/mod-reward-played-time modules/mod-reward-played-time
master https://github.com/azerothcore/mod-reward-shop modules/mod-reward-shop
master https://github.com/azerothcore/mod-server-auto-shutdown.git modules/mod-server-auto-shutdown
master https://github.com/azerothcore/mod-solocraft modules/mod-solocraft
master https://github.com/azerothcore/mod-skip-dk-starting-area modules/mod-skip-dk-starting-area
# has core patch file
# master https://github.com/azerothcore/mod-spell-regulator modules/mod-spell-regulator
master https://github.com/azerothcore/mod-starter-guild modules/mod-starter-guild
main   https://github.com/azerothcore/mod-system-vip modules/mod-system-vip
master https://github.com/azerothcore/mod-tic-tac-toe modules/mod-tic-tac-toe
master https://github.com/azerothcore/mod-top-arena modules/mod-top-arena
master https://github.com/azerothcore/mod-transmog modules/mod-transmog
# archived / outdated
# master https://github.com/azerothcore/mod-war-effort modules/mod-war-effort
master https://github.com/azerothcore/mod-weekend-xp modules/mod-weekend-xp
master https://github.com/azerothcore/mod-who-logged modules/mod-who-logged
master https://github.com/azerothcore/mod-zone-difficulty modules/mod-zone-difficulty
EOF
