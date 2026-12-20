# Product

<!-- impeccable:product-schema 1 -->

## Platform

web

Note: the shipping target is not a browser. It is the 1.14" 135x240 portrait IPS LCD of an M5StickS3 (ESP32-S3), drawn with LVGL. Screen mockups are authored in HTML at 1:1 device pixels and scaled with nearest-neighbour for review.

## Stack

ESP-IDF + LVGL (user choice, 2026-12-20). Fonts must exist as bitmap fonts LVGL can convert (TTF/OTF with an OFL-style licence); icons must be drawable on a pixel grid.

## Users

The owner, a product person who codes, carrying the stick daily in a pocket (EDC). Used battery-only, never docked. Glanced in one hand for seconds at a time: at home, travelling (hotels, trains), in client meetings. Personal first, published later, so nothing personal is hardcoded.

## Product Purpose

everyday-stick is a pocket multi-tool firmware: a launcher of small apps that each do one job faster than unlocking a phone. Success is the stick staying in the pocket because it gets used.

## Positioning

One device, two buttons, that covers a voice memo, iPhone notifications, a Wi-Fi/BLE/IR field kit and small utilities, all defensive and passive. Not an attack multi-tool (Bruce, Marauder): those transmitters are deliberately absent.

## Operating Context

- Input: KEY1 (front, under the screen), KEY2 (side), power button. No tilt input (it fires while lying down or walking; removed 2026-12-20). The IMU is only read by the apps that measure motion. No touch, no keyboard.
- Output: 135x240 LCD, speaker, IR TX. Mic and IR RX as inputs.
- Glance use, seconds per interaction; radios on only while an app needs them.

## Capabilities and Constraints

Feature list (confirmed 2026-12-20):
1. Voice memo (offline record, queued upload, Whisper transcript to Obsidian inbox).
2. iPhone notifications over BLE ANCS, accept/reject calls.
3. Wi-Fi toolkit, 2.4 GHz only: AP scanner, signal hunter, channel analyzer, net check, evil-twin, deauth detector, LAN scan, net tools, pcap, crowd meter, Wi-Fi QR, Flock and Remote ID detectors.
4. Bluetooth toolkit: BLE scanner, tracker detector, device finder, GATT explorer, beacon scanner, spam detector, media remote, Flipper and skimmer detectors.
5. IR toolkit (TX+RX): TV/AC/projector remotes, learn and replay, decoder, saved remotes, macros, timed IR, timing viewer.
6. Glance cards: planes overhead, Wake-on-LAN, Home Assistant.
7. Utilities: clock and zones, stopwatch, timer, pomodoro, alarm, metronome, level, inclinometer, steps, dB, tuner, tone, vibration, torch, tally, Morse, screen test, coin, dice, random, system.
8. Optional Grove sensors with auto-detect.

Excluded: attack transmitters, TOTP/password vault, games, compass (no magnetometer), docked uses.

Constraints: 250 mAh battery; 8 MB flash; no SD slot confirmed; power-button short press not confirmed readable.

## Brand Commitments

- Name: everyday-stick.
- User-pinned look (2026-12-20): "retro feeling like super-app" (~/Developer/super-app, DESIGN.md "Handheld Manual") and "should feel like teenage engineering designed".

## Evidence on Hand

Research report: ~/Developer/reports/M5StickS3 multitool feature ideas.md. No screenshots, logo or icon yet.

## Product Principles

1. Faster than the phone, or it does not ship.
2. Two buttons are enough: every screen says what each button does.
3. Radios off unless the app on screen needs them.
4. Passive and defensive only.
