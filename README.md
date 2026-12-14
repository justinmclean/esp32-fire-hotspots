# Fire hotspots

Satellite fire detections near you from the last 3 days, on an M5Stack CoreS3. Satellites see the heat of a fire from space, and Geoscience Australia puts the detections online soon after each pass. The board maps the ones around you and lists them as fires, nearest first.

**This is not a warning service.** Hotspots are heat, not confirmed fires, and cloud and smoke can hide a fire. For warnings, use your state's fire service and its app (Hazards Near Me in NSW, VicEmergency in Victoria, and so on).

![The map and the list, 100 km round Sydney](docs/screens.png)

## What it does

- **Map** shows the day's satellite picture of the area, dimmed, with a dot for each detection: red under 6 hours old, orange under a day, yellow up to 3 days. The rings are at half and full range, and the cross is you. North is up. The line below gives the number of fires and how old the newest is.
- **List** groups the detections into fires (detections within 3 km of each other) and lists them nearest first: distance and direction, how long ago it was last seen, and how many detections it has. A fire burning for days, or seen by several satellites, gets many.
- **- and +** change the range: 25, 50, 100 or 200 km from you to the edge.
- **Set** opens Setup. Back returns without changing anything.

It checks for new detections every 10 minutes, and fetches a new picture after midnight and again at 4 pm, once the day's satellite passes are in.

## Setup

The first time it starts, the board opens its own Wi-Fi network, `Fire-Hotspots`. Scan the QR code on the screen or join it from your phone. Your phone shows the setup page as "Sign in to network". Fill in:

- your Wi-Fi;
- your rough latitude and longitude (2 decimal places is plenty; south is negative);
- your time zone.

Leave the location blank and the board guesses it from your internet address. Everything stays on the board.

If the board already knows a Wi-Fi network (from another app on the same Launcher), it joins it straight away and guesses the location.

## How it works

[Digital Earth Australia Hotspots](https://hotspots.dea.ga.gov.au) collects fire detections from several satellites:
- Himawari-9, every 10 minutes, at 2 km;
- the polar orbiters (NOAA-20, NOAA-21, Suomi NPP, Aqua and Terra), each a couple of times a day, at 375 m to 1 km.

It serves them through a standard map service (WFS), which can cut out any box. The board asks for the box round you, the last 3 days, as CSV with only the columns it needs: about 17 KB for 100 km round Sydney. That map service wants longitude before latitude in the box, unlike most.

Each detection becomes a distance east and north of you. Sorted nearest first, each detection joins the first fire within 3 km of it, so one fire seen many times shows once in the list.

The background is NASA's true colour picture of the same box from [GIBS](https://www.earthdata.nasa.gov/gibs), as in the "Your place from space" app. The board tries NOAA-21, NOAA-20 and Aqua, today then yesterday, keeps whichever covers most, and dims it to half so the dots stand out.

GIBS answers HTTP/1.1 requests in chunks, so the board asks both services in HTTP/1.0.

## The data

Hotspots: © Commonwealth of Australia (Geoscience Australia), released under the [Creative Commons Attribution 4.0](https://creativecommons.org/licenses/by/4.0/) licence. Pictures: NASA's Global Imagery Browse Services (GIBS), part of NASA's Earth Science Data and Information System (ESDIS); NASA's Earth science data have no restrictions on use. The screens credit DEA Hotspots. Each board fetches its own copy, and this repository holds only code, apart from the screenshots above.

## Checking it

Over USB serial, `stats` lists the fires, `fetch` fetches now, `shot` sends the screen (`python3 tools/screenshot.py /dev/cu.usbmodem1101 out.png`), and `tap X Y` touches it.

## Build

```bash
cd firmware
pio run -t upload
```

It is built to fit a 1.375 MB [Launcher](https://github.com/bmorcelli/Launcher) slot, and the build fails if it doesn't.

## Credits

- Hotspots: [Digital Earth Australia Hotspots](https://hotspots.dea.ga.gov.au), Geoscience Australia, CC BY 4.0.
- Pictures: [NASA GIBS](https://www.earthdata.nasa.gov/gibs), part of NASA's ESDIS.
- Location guess: [ip-api.com](https://ip-api.com).
- Setup page: [WiFiManager](https://github.com/tzapu/WiFiManager).

## Licence

MIT
