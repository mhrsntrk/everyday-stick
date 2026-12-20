#!/bin/bash
# Flash app (and bootloader/partitions) to the stick. Refuses without the factory backup.
B=$(ls "$(dirname "$0")"/../hw/backup/factory-*.bin 2>/dev/null | head -1)
[ -f "$B" ] || { echo "no factory backup in hw/backup/ (see README), refusing"; exit 1; }
cd "$(dirname "$0")/../firmware" && source ~/esp/esp-idf-v5.5.7/export.sh >/dev/null 2>&1
PORT=${STICK_PORT:-$(ls /dev/cu.usbmodem* | head -1)}
idf.py -p "$PORT" -b 921600 flash > /tmp/es-flash.log 2>&1; rc=$?
grep -E "Hash of data verified|Hard resetting|error|Error|A fatal" /tmp/es-flash.log | tail -5
exit $rc
