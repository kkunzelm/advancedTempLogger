# A small room-climate station: Zigbee and Wi-Fi sensors, MQTT, a Raspberry Pi Zero W and a static web page

This project measures temperature, humidity and air pressure in a home and shows the values as
graphs on a web page. It needs no cloud of a manufacturer, no smart-home system and no database.
Everything runs on parts that cost little and use very little power.

**Why so small?** For a project like this, a combination of three programs is often
recommended: Telegraf (collects the data), InfluxDB (a database for measured values) and Grafana
(draws dashboards), together called the "TIG stack". It is powerful, and for a few room sensors
it is clearly overkill: three services to install, to configure, to update and to understand
again after every long pause. The same goes for any full smart-home system. Every extra program
is one more thing that can break and one more door that can be attacked: growing complexity
means growing vulnerability. This project goes the other way, with as few parts as possible, and
each of them simple enough to look through.

## How to set it up

The best way to set this up is together with an AI that can work on your computer step by step
("agentic programming"). The project itself was built that way. The file
**[CLAUDE.md](CLAUDE.md)** is the starting point: it tells the AI what this project is, which
rules to keep (for example: passwords are typed in only by you) and in which order to work. The
AI runs the commands and checks the results; you do the things that need hands, such as wires,
buttons and batteries, and you enter the passwords.

The tested environment is **Debian 13 with the Claude Code CLI**. Other systems and other AI
agents should work, but were not tried.

If you would rather do it by hand, **[HOWTO.md](HOWTO.md)** describes every step in plain words.
The rest of this page explains how the project works.

## The idea in one picture

```
 Zigbee side                                               Wi-Fi side
 battery room sensors                                      ESP8266 boards with a sensor
        │ Zigbee radio                                              │ Wi-Fi
        ▼                                                           │
 Sonoff Zigbee Bridge Pro ── Wi-Fi ──┐                              │
 (with Tasmota, no cloud)            ▼                              ▼
                              ┌────────────────────────────────────────┐
                              │ Raspberry Pi Zero W                    │
                              │  1. MQTT broker (the "post office")    │
                              │  2. logger: writes every reading       │
                              │     into a plain text table (CSV)      │
                              │  3. export: makes small JSON files     │
                              │     and one web page                   │
                              └───────────────────┬────────────────────┘
                                                  │ SFTP with a key, outgoing only
                                                  ▼
                                   any ordinary web space (static files)
                                                  │
                                                  ▼
                                    phone or PC: the browser draws the graphs
```

## The two kinds of sensors

There are two ways a reading can reach the Raspberry Pi. Both end in the same place and look
the same there, so they can be mixed freely.

### The Zigbee side

The room sensors are small, ready-made devices (Sonoff AirGuard TH, model SNZB-02DR2). They
measure temperature and humidity and run for about a year on two AAA batteries. They do not use
Wi-Fi. They use **Zigbee**, a radio made for small devices that must save energy. A sensor
sleeps nearly all the time. It wakes up and sends only when something has changed (here: 0.2 °C
or 2 % humidity), and at least once an hour so that we know it is still alive.

Zigbee devices cannot talk to a home network directly. They need a translator, the **bridge**.
This project uses the Sonoff Zigbee Bridge Pro. Out of the box, the bridge is made for the app
and the cloud of its manufacturer: it is built to report to servers on the internet. We do not
want that. So the bridge gets new, open software called **Tasmota**. After that it works only inside
the home network and talks to nobody outside. Tasmota turns every Zigbee reading into a short
text message and sends it over Wi-Fi to the Raspberry Pi.

> <small>**A personal note from the author.** I expected a better range from the Zigbee sensors.
> Honestly, it is really disappointing. The Sonoff AirGuard TH sensors (SNZB-02DR2) cannot be more
> than about 10 m away from the bridge, and that is with no wall in between. With one wall, a few
> metres can already be too much.</small>
>
> <small>What I had to learn the hard way, and what is not advertised: Zigbee is sold as a "mesh",
> a net in which every device passes the messages of its neighbours on, so that the net reaches
> further with every device you add. But only devices that are **always on** do this. They are
> called *routers*, and they need mains power: smart plugs, lamps, the bridge itself. A battery
> sensor is an *end device*. It sleeps nearly all the time to make its batteries last a year, and
> a sleeping radio cannot listen for others and pass their messages on. So ten battery sensors
> form no mesh at all; each one must reach the bridge, or a router, by itself.</small>
>
> <small>Why the range is short: Zigbee uses the same 2.4 GHz band as Wi-Fi, but a battery sensor
> sends with only a small part of the power of a Wi-Fi router, through a tiny antenna on its
> board. Walls, above all concrete and metal, swallow much of that.</small>
>
> <small>The way out is a router, for example a Zigbee smart plug, placed between the far sensor
> and the bridge. It works, but it is a device that draws a little power day and night just to pass
> on a few messages an hour. That is not energy efficient, and it spoils a good part of the
> charm of sensors that run a year on two small batteries. Plan for one router per far room
> before you buy, and look at the signal quality on the page before you fix a sensor to the
> wall.</small>

### The ESP8266 side

The second kind of sensor is home-made: a small Wi-Fi board (Wemos D1 mini, built around the
ESP8266 chip) with a temperature sensor (DS18B20) or a combined temperature, humidity and
pressure sensor (BME280), and a rechargeable cell. The folder `esp8266/` holds its program.
A printable case for it is in the older project
[simpleTempLogger/CAD](https://github.com/kkunzelm/simpleTempLogger/tree/master/CAD).

Wi-Fi needs far more energy than Zigbee, so the program is careful. It wakes every 5 minutes
with the radio off, measures, and sleeps again. It switches Wi-Fi on only when a value has
really changed, or once an hour. If the Wi-Fi is not there, it keeps the readings with their
time and sends them later, so the graph has no hole. No Wi-Fi name and no password is written
into the program: a new sensor opens a small setup page where you type them in once.

The important point: this sensor sends its readings **in exactly the same form as the bridge**.
The Raspberry Pi does not need to know which kind of sensor it is listening to.

## How the readings travel: MQTT

MQTT is a very simple way for devices to send short messages. Think of a post office with
pigeonholes. The **broker** is the post office; here it is the free program Mosquitto on the
Raspberry Pi. Every message has a **topic**, the label on the pigeonhole, for example
`tele/zbbridge/SENSOR`. A device that has something to say *publishes* a message under a topic.
A program that wants to hear about it *subscribes* to that topic and gets every message at once.

Senders and receivers do not know each other; they only know the post office. That is why a new
sensor can be added at any time without changing anything else. A reading looks like this:

```json
{"ZbReceived":{"Livingroom":{"Name":"Livingroom","Temperature":21.4,"Humidity":48,"LinkQuality":112}}}
```

The broker asks for a user name and a password, so only your own devices can post or listen.

## The Raspberry Pi Zero W: small, cheap, enough

The Raspberry Pi Zero W is a computer the size of a stick of chewing gum. It costs roughly
15 to 20 euros, uses around one watt, has Wi-Fi built in and no fan. For this task it is
the right size: three small jobs that take almost no computing power, running day and night.
A bigger computer would only use more power. After a power cut everything starts again by itself.

Only the Mosquitto, the MQTT broker, is installed as a system program. The rest are two short programs written in
Python that need nothing beyond what the Pi already has:

- **The logger** (`tempview/tempview.py`) listens to the broker and adds every reading as one
  line to a text table, one file per month, for example `2026-12.csv`. There is no database.
  You can open the files with any editor or spreadsheet, and a backup is a simple copy. The
  logger also offers the web page inside the home network.
- **The export** (`tempview/export.py`) prepares the public web page. It is described next.

## The static web page and the JSON data files

This is the heart of the project. Most web sites with graphs need a program on the web server
and a database behind it. This one does not. The web space only stores a handful of files and
hands them out, like a shelf:

| File | Content |
|---|---|
| `index.html` | the page itself: layout, colours and the drawing program, all in one file |
| `data-6.json` | the readings of the last 6 hours |
| `data-24.json`, `data-72.json`, `data-168.json`, `data-720.json` | 24 hours, 3 days, 7 days, 30 days |
| `data-8760.json` | one year |

**JSON** is a plain text format for data, readable by people and by programs. Each data file
holds the latest value of every sensor (for the tiles at the top of the page) and, for every
graph, a list of points "time, value":

```json
{"now": 1796300000, "hours": 24, "bucket": 108,
 "latest": {"Livingroom": {"Temperature": {"value": 21.4, "ts": 1796299900}}},
 "series": {"Temperature": {"Livingroom": [[1796213654, 21.1], [1796213762, 21.2]]}}}
```

The Pi does the heavy work in advance. For each time range it averages the readings into at most
about 800 points per line. A phone therefore loads a few kilobytes, not a year of raw data. Months
that are over are summed up once and remembered, so even the little Pi Zero builds the one-year
file in seconds.

Like the sensors, the Pi only sends when there is news. It looks every 5 minutes, but it uploads
only if a temperature, humidity or battery value has changed, and at least every 6 hours.

**Drawing happens in your browser.** Every browser, on a phone or a PC, contains a JavaScript
interpreter: a part that can run small programs that arrive inside a web page. `index.html`
carries about 200 lines of such a program. When you open the page, the browser fetches the JSON
file for the chosen range, and that program draws the tiles and the graphs on the spot. No
extra library is loaded from anywhere, nothing is installed, and no data about the visitor is
sent anywhere. The page reloads the data every minute while it is visible, follows the dark mode
of the device, and shows the exact values when you tap or point at a graph.

(The labels on the page are in German; they are plain text in `index.html` and easy to change.)

## Safety measures

- **No cloud.** With Tasmota on the bridge, no reading leaves the home unless you upload it
  yourself.
- **Nothing at home is reachable from the internet.** The Pi calls out to the web space, never
  the other way round. No port is opened in the router and no remote access is needed.
- **Upload with a key, not a password.** The files go to the web space by SFTP, a file transfer
  through an encrypted connection. The Pi proves who it is with a *key pair*: the private half
  never leaves the Pi, the public half is stored at the web space. No password is saved anywhere
  and none can be guessed or stolen in transit.
- **A separate, narrow login.** The upload uses its own SFTP user that can see just the one
  folder with these files, not the rest of the web site. Nearly every web space provider offers
  such extra users. If the Pi is ever lost, delete that user or its public key; nothing else is
  affected.
- **A static page cannot be broken into the usual way.** There is no program and no database on
  the server that an attacker could trick; there are only files to read.
- **The page is unlisted, not secret.** No other page links to it and it asks search engines not
  to list it. Whoever knows the address can still read it. Publish only what you are fine with:
  the page shows room names and climate values, nothing else. For real secrecy, add the password
  protection of your web space.
- **Known limits.** Inside the home network, MQTT and the web pages of the bridge and the Pi are
  not encrypted. That is the usual level for a home network. Set a web password on the bridge.

## What is in this repository

- `CLAUDE.md`: starting point for setting it up with an AI agent (context, rules, workflow)
- `HOWTO.md`: how to set everything up, step by step, in plain words
- `docs/`: flashing the bridge with Tasmota (`flashing.md`) and a reference for daily use (`operations.md`)
- `tempview/`: the logger and local page, the export and upload, installers
- `scripts/`: helpers (firmware download, broker setup, Zigbee reporting settings)
- `esp8266/`: the program for the home-made Wi-Fi sensors
- `case/`: a printable case for the Raspberry Pi Zero W (FreeCAD and STL files, two heights)

Passwords, keys and measured data are not part of this repository; `.gitignore` keeps them out.

Hardware used: Sonoff Zigbee Bridge Pro (ZBBridge-P), Sonoff AirGuard TH (SNZB-02DR2), optional
Zigbee plug Sonoff S60ZBTPF as a range extender, Raspberry Pi Zero W, Wemos D1 mini with DS18B20
or BME280. Software versions used: Tasmota 16.0.0, Raspberry Pi OS 13, Mosquitto 2.0;
development on Debian 13 with the Claude Code CLI.

## How this project was made

The code and the documentation were developed with the Claude Code CLI (an AI coding agent by
Anthropic) on Debian 13, in a dialogue between the author and the AI: the author decided,
tested on the real hardware and did everything that needs hands; the AI wrote and checked the
programs and texts.

## License

This project is licensed under the GNU General Public License v2.0 or later (GPL-2.0-or-later).

See the [LICENSE](LICENSE) file for the full license text.

SPDX-License-Identifier: GPL-2.0-or-later
