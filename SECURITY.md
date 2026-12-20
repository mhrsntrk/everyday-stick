# Security policy

## Reporting a vulnerability

Please report privately through GitHub: **Security › Report a vulnerability** on this repository
(private vulnerability reporting). Do not open a public issue for a security problem.

Include what you found, how to reproduce it, and the firmware version (SYSTEM shows it in the
title, or `ota status` on the console). You will get an answer within a week.

## What is in scope

- The over-the-air update path: anything that gets an image installed that is not signed with the
  release key, or that defeats rollback.
- Bluetooth: pairing or bonding without the on-device window and confirmation, reading
  notifications or sending HID input from an unpaired device, crashing the stick over the air.
- Wi-Fi and network parsing: crashes or memory corruption from frames, scan results, DNS, HTTP or
  TLS responses, IR input or Grove UART data.
- Anything that makes the stick transmit something the README says it never does.

## Known limitations, not vulnerabilities

- Flash encryption and secure boot are off, because enabling them burns eFuses permanently. Anyone
  with physical access and a USB cable can read the flash, including saved Wi-Fi passwords, and
  can flash any image.
- The USB serial console is unauthenticated by design; it is only reachable over the cable.
