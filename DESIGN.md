---
name: everyday-stick
description: Pocket multi-tool firmware for the M5StickS3; a printed controls spread come alive on a 135x240 LCD.
colors:
  paper: "#F3F1EA"
  console: "#CFCBC3"
  key: "#FBFAF6"
  ink: "#1B1B1B"
  soft: "#55524B"
  rule: "#D4CFC4"
  orange: "#00FFFF"
  red: "#FF0000"
  red-text: "#FF0000"
  green: "#2F6B2F"
  paper-night: "#1C1B19"
  console-night: "#262522"
  key-night: "#24231F"
  ink-night: "#ECE8DF"
  soft-night: "#A9A49A"
  rule-night: "#3A3833"
  red-text-night: "#FF0000"
  green-night: "#7FBF6A"
typography:
  display:
    fontFamily: "Departure Mono"
    fontSize: "44px"
    fontWeight: 400
    lineHeight: "44px"
    letterSpacing: "0px"
  headline:
    fontFamily: "Departure Mono"
    fontSize: "22px"
    fontWeight: 400
    lineHeight: "22px"
    letterSpacing: "0px"
  body:
    fontFamily: "Departure Mono"
    fontSize: "11px"
    fontWeight: 400
    lineHeight: "13px"
    letterSpacing: "0px"
  label:
    fontFamily: "Departure Mono"
    fontSize: "11px"
    fontWeight: 400
    lineHeight: "11px"
    letterSpacing: "0px"
rounded:
  none: "0px"
  key: "2px"
spacing:
  hair: "1px"
  xs: "3px"
  inset: "4px"
  sm: "6px"
  md: "8px"
  lg: "11px"
components:
  status-band:
    backgroundColor: "{colors.console}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    height: "13px"
    padding: "0 3px 0 4px"
  title-row:
    backgroundColor: "{colors.paper}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    height: "18px"
    padding: "0 4px"
  module-badge:
    backgroundColor: "{colors.orange}"
    textColor: "{colors.ink}"
    rounded: "{rounded.none}"
    width: "13px"
    height: "11px"
  launcher-row:
    backgroundColor: "{colors.paper}"
    textColor: "{colors.ink}"
    typography: "{typography.headline}"
    height: "26px"
    padding: "0 5px 0 4px"
  launcher-row-selected:
    backgroundColor: "{colors.orange}"
    textColor: "{colors.ink}"
    typography: "{typography.headline}"
    height: "26px"
    padding: "0 5px 0 4px"
  list-row:
    backgroundColor: "{colors.paper}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    height: "24px"
    padding: "2px 4px"
  list-row-selected:
    backgroundColor: "{colors.orange}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    height: "24px"
    padding: "2px 4px"
  key-strip:
    backgroundColor: "{colors.console}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    height: "17px"
    padding: "0 4px"
  keycap-tap:
    backgroundColor: "{colors.ink}"
    textColor: "{colors.paper}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    size: "11px"
  keycap-hold:
    backgroundColor: "{colors.paper}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    size: "11px"
  stamp:
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    height: "11px"
    padding: "0 2px"
  stamp-alert:
    textColor: "{colors.red-text}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    height: "11px"
    padding: "0 2px"
  stamp-safe:
    textColor: "{colors.green}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    height: "11px"
    padding: "0 2px"
  alert-banner:
    backgroundColor: "{colors.red}"
    textColor: "{colors.key}"
    typography: "{typography.headline}"
    height: "46px"
    padding: "5px 4px"
  remote-key:
    backgroundColor: "{colors.key}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    height: "26px"
  remote-key-selected:
    backgroundColor: "{colors.orange}"
    textColor: "{colors.ink}"
    typography: "{typography.label}"
    rounded: "{rounded.key}"
    height: "26px"
---

# Design System: everyday-stick

## Overview

**Creative North Star: "The Controls Spread"**

The stick reads as a printed handheld manual come alive: every app is a numbered module with an orange badge, and every screen labels its two physical buttons the way a manual callout labels a control. The ground is warm paper, the drawing is one ink in fixed 1px pixel strokes, and Teenage Engineering orange is the single spot colour that marks the module, the selection, and the live point inside an instrument. Red is reserved for recording and alerts; green for a safe verdict. The whole system is drawn on a 135x240 portrait LCD at 1:1 device pixels and ships through LVGL on ESP-IDF, so every token here is a literal pixel value with no scaling, no anti-aliasing, and no gradient.

Density is high and fixed. Every app screen is the same sandwich: a 13px status band, an 18px title row, a body, and a 17px key strip. One drawn instrument per module carries the data where data allows (a waveform, a channel histogram, a 25-cell timer grid, a bubble level, a flash-split bar). The world deliberately refuses the category default of hacker-green-on-black terminal menus (Bruce, Nemo, Marauder). A night set inverts the ground for dark rooms using the same dark values as Super App's Handheld Manual system.

**Key Characteristics:**
- One bitmap face, Departure Mono, at exactly 11, 22 and 44 px.
- Paper, console grey, one ink; orange is the only spot colour.
- Fixed chrome: status band, title row with module badge, key strip with keycap callouts.
- Key grammar is visual: filled keycap = tap, hollow keycap = hold.
- 1px ink rules, square corners, 2px radius only on keycaps, stamps and remote keys.
- Pixel-drawn icons and 3x5 pixel numerals; no font glyph icons.

## Colors

A warm paper-and-ink palette with one orange spot, a reserved red, and a reserved green; every neutral has a night value.

### Primary
- **TE Orange** (`orange`): the module colour. Fills the module badge, the selected launcher or list row, the selected remote key, and the single live mark inside an instrument (the current timer cell, the active Wi-Fi channel bar, the call meter's peak bar, the level bubble). Identical in day and night.

### Secondary
- **Signal Red** (`red`): non-text red. The tracker alert banner (the only red fill), the last waveform bar while recording, tracker sighting dots, the low-battery icon under 15%, the PCAP flash segment.
- **Red Ink** (`red-text` / `red-text-night`): red used as text and line. REC, TWIN and OFF stamps, the tracker timeline line.
- **Print Green** (`green` / `green-night`): the safe verdict only (PASSING, FLAT).

### Neutral
- **Manual Paper** (`paper` / `paper-night`): the screen ground.
- **Console Grey** (`console` / `console-night`): the status band and key strip, the two chrome bands that frame every screen.
- **Keycap White** (`key` / `key-night`): remote-key fill, and the text on the red alert banner.
- **Ink** (`ink` / `ink-night`): all primary text, all line art, tap keycaps, filled boot cells and timer cells.
- **Soft Ink** (`soft` / `soft-night`): field labels, secondary values, the back chevron, unselected launcher values.
- **Rule** (`rule` / `rule-night`): hairlines between launcher and list rows, level crosshair.

### Named Rules
**The One Spot Rule.** Orange marks the module and the one live or selected thing on screen. Never a second orange element competing for the eye inside the body.

**The Fixed Ink On Orange Rule.** Anything drawn on orange uses day ink (#1B1B1B) in both day and night, never the inverting ink token: selected-row text, the selected row's badge box, the level bubble crosshair.

**The Reserved Red Rule.** Red means recording or an alert. The alert banner is the only red fill in the system; everything else red is a stamp, a dot, or a single bar.

## Typography

**Display Font:** Departure Mono (OFL, self-hosted, converted to LVGL bitmap fonts)
**Body Font:** Departure Mono
**Label/Mono Font:** Departure Mono

**Character:** One pixel monospace in three sizes, all multiples of its 11px design grid, so glyphs land on whole device pixels with no smoothing. The advance is 7px at 11px (14px at 22, 28px at 44), which makes column counts predictable: 18 characters across the 127px usable width at 11px.

### Hierarchy
- **Display** (400, 44px, 44px line): the one hero number on an instrument screen (memo elapsed time, timer minutes, battery percent).
- **Headline** (400, 22px, 22px line): launcher module names, the person or flight on a detail screen, instrument readouts (level axes, plane distances), the boot wordmark, the alert banner word.
- **Body** (400, 11px, 13px line): multi-line text such as a notification body or a key-grammar legend.
- **Label** (400, 11px, 11px line): everything else: status band, title row, field labels and values, stamps, key-strip legends, keycap letters. Uppercase for system words; user content keeps its own case.

### Named Rules
**The Three Sizes Rule.** Only 11, 22 and 44 px exist. No 13, 16 or 33; a size that is not a bitmap font in firmware does not exist in a mockup either.

**The Pixel Numeral Rule.** Module numbers, channel ticks and boot cells use the 3x5 pixel numerals (1px gap), not the font, so they fit inside 13x11 badges and 15x15 boxes.

## Layout

A fixed 135x240 portrait frame, 1 CSS px = 1 device px, no scrolling on the launcher.

- **Status band:** 13px tall at the top, console grey, 1px ink rule under it. Left: clock. Right, 4px apart: active radio icon, memo-queue icon, charging plug, battery (13x7, red under 15%).
- **Title row:** 18px under the band on app screens, 1px ink rule under it. Soft back chevron, orange module badge, module or app name, right-aligned soft sub-value (count, page, version, stamp).
- **Body:** from y=32 to the key strip; content inset 4px left and right throughout.
- **Key strip:** 17px at the bottom, console grey, 1px ink rule above. A keycap and its legend on the left, legend and B keycap on the right.
- **Launcher:** status band, then eight 26px module rows filling the screen (1px rule hairlines between), then the key strip. No title row.
- **Rhythm:** vertical gaps step through 3, 4-6, 8-9 and 11 px; field tables are a two-column grid (label soft on the left, value right-aligned) with 4-5px row gaps; dashed 1px rules (1 on, 2 off) separate a screen's primary block from its secondary list.

## Elevation & Depth

Completely flat. Depth is carried by the two console-grey bands framing the paper and by 1px ink rules, never by shadow. The hollow keycap's 1px outline is a stroke, not a shadow, and in LVGL is a border.

### Named Rules
**The Printed Page Rule.** Nothing floats. No shadows, no gradients, no blur, no translucency; tone and rule do all the separating.

## Shapes

Square by default. A 2px radius appears only on things that stand for a physical key or a rubber stamp: keycaps in the key strip, stamps, and IR remote keys. Badges, rows, banners, timer cells and instruments are square. Strokes are always 1px. Icons are drawn on 7x7 (or smaller) pixel grids and rendered crisp; arrows use 3-row pixel chevrons.

## Components

### Status Band
Always present, always 13px. Shows state, never actions. The battery icon turns Signal Red under 15%.

### Title Row and Module Badge
The module badge is a 13x11 orange block with the 3x5 pixel module number in ink; it identifies which of the eight modules the screen belongs to. The soft back chevron to its left is a reminder that hold B returns. The incoming-call screen drops the chevron, because a call has no back.

### Launcher Row (signature)
26px tall: a 15x15 numeral box (1px ink outline; selected: ink fill with orange numerals), the 22px module name, and a right-aligned live 11px value (queued memos, unread count, radio state). Selected row fills orange with fixed day ink. Same layout in night.

### List Row
24px, two lines of 11px: the name on top, soft metadata below (channel, signal bars, lock icon), optional stamp at the right. Selected row fills orange.

### Key Strip and Keycaps (signature)
Every screen ends with a key strip naming what A (front key) and B (side key) do right now.
- **Tap keycap:** 11x11, 2px radius, ink fill, paper letter.
- **Hold keycap:** 11x11, 2px radius, transparent with a 1px ink outline, ink letter.
- **Grammar:** filled = tap, hollow = hold. Hold B is back on every app screen, so no app ever assigns its own action to hold B. Destructive actions (clear, ignore, reset) and recording are holds on A. The incoming call is the one modal exception: both answers are holds (hold A answer, hold B reject), any tap silences.

### Stamps
A 1px outlined word, 11px tall, 2px radius, in current colour: neutral (MESSAGES, INCOMING), Red Ink (REC, TWIN, OFF 1.2°), Print Green (PASSING, FLAT). Stamps state a verdict or a category; they are never buttons.

### Alert Banner
The tracker alert and the low-battery warning: a 46px full-width Signal Red block directly under the title row, a 22px verdict word and an 11px detail line in Keycap White. The only red fill in the system. The low-battery one overlays any screen for 8 s and takes no keys.

### Remote Keys
The IR remote's on-screen keypad: 26px tall cells in a 3-column grid, 4px gaps, Keycap White fill, 1px ink outline, 2px radius. The cursor key fills orange with a day-ink outline.

### Instruments
One drawn instrument per module, in ink with a single orange (or red, when recording) live mark: waveform bars 2px wide with 1px gaps, channel histogram, 25-cell timer grid (ink = elapsed, orange = current, outline = remaining), 111px bubble level with tick scales, segmented flash bar.

### Motion
Motion is state, not decoration: REC blinks at 500 ms, IR TX flashes 120 ms in the title row, boot module cells fill 80 ms apart. No easing curves; LVGL redraws in steps.

## Do's and Don'ts

### Do:
- **Do** put a key strip with keycap callouts on every screen, so each screen says what both buttons do.
- **Do** draw a hold as a hollow keycap and a tap as a filled one, and keep hold B as back on every app screen.
- **Do** make destructive actions and call answers holds.
- **Do** use only Departure Mono at 11, 22 and 44 px, and the 3x5 pixel numerals for module numbers.
- **Do** keep orange for the module badge, the selection, and the one live mark in an instrument.
- **Do** draw text and strokes on orange in fixed day ink (#1B1B1B) in both day and night.
- **Do** keep every stroke 1px and every corner square except keycaps, stamps and remote keys (2px).

### Don't:
- **Don't** assign an app action to hold B.
- **Don't** use any type size other than 11, 22 or 44 px, or any second face.
- **Don't** use red for anything but recording and alerts, or fill anything red except the alert banner.
- **Don't** use shadows, gradients, blur or anti-aliased strokes.
- **Don't** use font glyphs or emoji as icons; draw them on the pixel grid.
- **Don't** reach for green-on-black terminal styling.
