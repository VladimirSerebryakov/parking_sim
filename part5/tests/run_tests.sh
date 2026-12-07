#!/usr/bin/env bash
# --unit не создаёт сокетов. Все артефакты остаются в /tmp для разбора ошибок.
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${PARKING_UDP_BIN:-$ROOT/build/bin/part5}"
case "${1:-all}" in all|--unit) ;; *) echo 'Использование: run_tests.sh [all|--unit]'; exit 2 ;; esac
TASK_TMP="$(mktemp -d /tmp/parking-udp-unit-XXXXXX)"
echo "Артефакты: $TASK_TMP"
"$BIN/parking_udp_check_protocol"
echo 'OK: кодирование UDP, версия, размеры, усечение и порядок байтов'
"$BIN/parking_udp_check_model" "$TASK_TMP/model.txt" > "$TASK_TMP/model.out"
awk -f "$ROOT/part3/tests/check_log.awk" "$TASK_TMP/model.txt"
"$BIN/parking_udp_check_sessions" "$TASK_TMP/sessions.txt" > "$TASK_TMP/sessions.out"
awk -f "$ROOT/part3/tests/check_log.awk" "$TASK_TMP/sessions.txt"
echo 'OK: дубликаты, восстановление, токены, части снимка, ограничение активности и STOP/ACK'
python3 "$ROOT/part4/tests/check_cli.py" "$BIN"
if [ "${1:-all}" = all ]; then
    python3 "$ROOT/part5/tests/check_network.py" "$BIN"
fi
