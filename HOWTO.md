# How to set everything up

This guide is written in plain words. You do not need to be a programmer. You do need a little
patience, and for one step (opening the bridge) a steady hand.

In a few places you have to type a line into a text window. Each such line is shown in a grey
box. Type it exactly as shown (or copy it), then press Enter. Words in `<pointed brackets>` are
placeholders: put your own value there, without the brackets.

**A word about passwords.** You will choose three: one for the Raspberry Pi, one for the "post
office" (MQTT) and one for the web page of the bridge. Write them down on paper or in a password
manager. Never put them into files of this project.

The work has four parts. Parts 5 and 6 are extras.

1. Prepare the Raspberry Pi
2. Free the bridge from the manufacturer's cloud (Tasmota)
3. Add the sensors
4. Put the graphs on a web page
5. Extra: home-made Wi-Fi sensors
6. Extra: a printed case for the Pi

---

## What you need

| Thing | What for |
|---|---|
| Sonoff Zigbee Bridge **Pro** (ZBBridge-P) | the translator between the zigbee sensors and your Wi-Fi. It must be the "Pro"; the older bridge without "Pro" is built differently |
| Sonoff AirGuard TH sensors (SNZB-02DR2), as many as you like | they measure temperature and humidity |
| Raspberry Pi Zero W with a microSD card (8 GB is plenty) and a USB power supply | the small computer that collects everything |
| USB-to-serial adapter with **3.3 volts** (for example a CP2102 board) and five thin jumper wires | needed once, to put new software on the bridge |
| A PC or laptop (Windows, Mac or Linux) | to prepare things |
| Web space with SFTP access (nearly every web hosting plan has this) | only if you want to see the graphs from outside your home |
| Optional: a Zigbee smart plug (for example Sonoff S60ZBTPF) | passes Zigbee messages on, if a sensor is too far from the bridge |

---

## Part 1: Prepare the Raspberry Pi

### 1.1 Put the system on the memory card

1. Install the free program **Raspberry Pi Imager** on your PC
   (https://www.raspberrypi.com/software/).
2. Choose the device "Raspberry Pi Zero" and the system **"Raspberry Pi OS Lite (32-bit)"**.
   It must be the 32-bit one; the 64-bit version does not start on a Pi Zero W.
3. When the Imager asks about settings, fill in:
   - a name for the Pi, for example `climate-pi`
   - a user name and a password for yourself
   - the name and password of your Wi-Fi
   - switch on **SSH** (this lets you reach the Pi from your PC)
4. Write the card, put it into the Pi and plug in the power.

The first start is slow. Give it **ten minutes** before you worry.

### 1.2 Talk to the Pi

Open a text window on your PC (Windows: "Terminal" or "PowerShell"; Mac and Linux: "Terminal")
and type:

```
ssh <your user name>@climate-pi.local
```

Answer "yes" to the first question and type the Pi password. You are now typing on the Pi.
All grey lines in Parts 1, 3 and 4 are typed here.

### 1.3 Copy this project to the Pi

```
sudo apt update
```
```
sudo apt install -y git
```
```
git clone <web address of this repository> advancedTempLogger
```

The project now lies in a folder named `advancedTempLogger`.

### 1.4 Install the post office (MQTT broker)

```
sh advancedTempLogger/scripts/setup-mosquitto.sh
```

It installs the program Mosquitto and asks you to **choose the MQTT password** (twice). The user
name is `zbbridge`. Remember this password; the bridge will need it in Part 2.

Then tell the Pi to keep your programs running when you are not connected:

```
sudo loginctl enable-linger $USER
```

### 1.5 Start the collector

```
sh advancedTempLogger/tempview/install.sh
```

It asks for the MQTT password once more and then starts the collector. From now on it starts
by itself whenever the Pi is switched on.

Check: open `http://climate-pi.local:8086` in a browser on your PC or phone (in the same Wi-Fi).
You should see a page called "Raumklima" with no data yet. (The labels on the page are German.)

### 1.6 Give the Pi a fixed address

Open the settings page of your router, find the Pi in the list of devices, and choose the option
that it always gets the same address. Write that address down (it looks like `192.168.1.50`).
The bridge will send its messages to this address.

---

## Part 2: Free the bridge from the cloud

**Why?** As sold, the bridge works only with the app of its manufacturer and reports to that
company's servers on the internet. You could say it is homesick: it keeps calling home. We
replace its software with **Tasmota**, free software that works only inside your home and calls
nobody.

This is the one difficult part. It has been described well by others, with photos, so this
guide gives the outline and the traps. **Read one of these first:**

- Tasmota's own page for Zigbee, including this bridge: https://tasmota.github.io/docs/Zigbee/
- Step by step with photos: https://notenoughtech.com/home-automation/tasmota-on-sonoff-zb-bridge-pro/
- Another one with photos of the wiring: https://www.stephengrier.com/flashing-tasmota-on-a-sonoff-zigbee-bridge/
- The pins of the bridge: https://templates.blakadder.com/sonoff_ZBBridge-P.html
- Our own exact record, with every command and every problem we met: [docs/flashing.md](docs/flashing.md)

### 2.1 The outline

1. **Open the bridge.** The case is clipped together. Inside, along one edge of the board, is a
   row of five contacts labelled `3.3V, TX0, RX0, GP100, GND`.
2. **Connect the adapter** with four wires. The two data wires cross over:

   | Adapter | Bridge |
   |---|---|
   | 3.3V | 3.3V |
   | TXD | RX0 |
   | RXD | TX0 |
   | GND | GND |

3. **Put the bridge into "accept new software" mode.** Connect the contact `GP100` to `GND` with
   the fifth wire, *then* plug the adapter into the PC, wait a second, and take that fifth wire
   away again.
4. **Write Tasmota onto the bridge.** The easiest way is the Tasmota web installer
   (https://tasmota.github.io/install/), which works straight from the Chrome or Edge browser.
   The file you need is called `tasmota32-zbbrdgpro.factory.bin`. (We used the command-line
   tool `esptool` instead, see `docs/flashing.md`; we did not try the web installer ourselves.)
5. **Change the power.** Unplug the adapter. Take away the 3.3V wire and power the bridge
   through its own USB socket from now on.
6. **Connect it to your Wi-Fi.** The bridge opens its own Wi-Fi called `tasmota-…`. Join it with
   your phone, open `http://192.168.4.1`, choose your Wi-Fi and type its password. The bridge
   then shows its new address; write it down. From now on you reach the bridge by typing that
   address into a browser.
7. **Give the Zigbee radio new software too.** The bridge has a second chip only for Zigbee, and
   its original software does not work with Tasmota. The file is called
   `SonoffZBPro_coord_20240710.hex` (download link in the Tasmota guide above). On the bridge's
   web page go to *Tools → Manage File System* and upload it. Then start the built-in installer
   as the Tasmota guide describes. It takes about **ten minutes**, during which the bridge does
   not answer. Do not unplug it. Afterwards restart the bridge.

### 2.2 The traps (each one cost us time)

- **Never 5 volts.** The adapter must be set to 3.3 V, otherwise the bridge is destroyed.
- **Never two power sources at once.** Either the adapter's 3.3 V wire or the bridge's own USB
  socket, not both.
- **The adapter is too weak for Wi-Fi.** It is strong enough to write the software, but as soon
  as Tasmota starts its Wi-Fi the bridge behaves strangely. That is why step 5 matters.
- **"GP100" means GPIO 0.** It is connected to GND only for the moment of plugging in, in step 3.
  If it stays connected, Tasmota does not start.
- **If writing fails half-way,** choose a slower speed (115200) and repeat step 3.
- **Two bridges close together** disturb each other on first start, because both begin with the
  same factory settings. See the table of problems in `docs/flashing.md`.

### 2.3 Lock the bridge and connect it to the post office

On the bridge's web page:

1. *Configuration → Other*: set a **web password**. Without it, anybody in your Wi-Fi could
   change the bridge.
2. *Configuration → MQTT*: fill in
   - Host: the fixed address of the Pi from step 1.6
   - Port: `1883`
   - User: `zbbridge`
   - Password: your MQTT password
   - Topic: `zbbridge`
3. *Tools → Console*: type these two lines, each followed by Enter. The first makes the bridge
   use the room names you give the sensors; the second lets the Pi keep a diary of what happens
   on the bridge.

```
SetOption83 1
```
```
MqttLog 2
```

Finally, give the bridge a fixed address in your router as well.

---

## Part 3: Add the sensors

Do this for one sensor at a time, close to the bridge.

1. On the bridge's web page, open *Tools → Console* and type:

   ```
   ZbPermitJoin 1
   ```

   The bridge now accepts new devices for 60 seconds.
2. Put the batteries into the sensor. A new sensor joins by itself. A used one: hold its button
   for about five seconds until it blinks.
3. The console shows a line with a short number for the new sensor, like `0x3F7C`. Give the
   sensor a name right away (use your number and your room; a name without spaces is easiest):

   ```
   ZbName 0x3F7C,Livingroom
   ```

4. Not sure which sensor is which? Breathe on one. Its humidity jumps.

Within a few minutes the sensor appears as a tile on `http://climate-pi.local:8086`.

**Make the sensors report sensibly (recommended).** As delivered, they report temperature only
after a change of half a degree, which gives rough graphs. This line, typed on the Pi, sets them
to 0.2 °C and 2 % humidity. It waits until each sensor wakes up, so it can take a while:

```
python3 -I advancedTempLogger/scripts/zbconfig.py write Livingroom Bedroom
```

**If a sensor is too far away:** every message carries a number for the signal quality (shown on
the page as "Funkqualität", 0 to 255). Above 50 is fine; below 30 readings get lost. Battery
sensors do not pass messages on, but a Zigbee smart plug does. Add the plug exactly like a
sensor, put it into a socket half-way, then take the battery out of the far sensor for ten
seconds so that it looks for the best route again.

---

## Part 4: Put the graphs on a web page

Skip this part if the page inside your home is enough.

The Pi will copy a few small files to your web space every time something has changed. It logs
in with a **key** instead of a password. A key has two halves: a private one that stays on the
Pi, and a public one that you hand to the web space. Only the Pi with the private half can get
in.

### 4.1 At your web space provider

In the customer menu of your provider, **create an extra SFTP user** just for this purpose, and
limit it to **its own, new folder** (for example `climate`). Almost every provider offers this
under a name like "SFTP users", "FTP accounts" or "SSH access". Write down:

- the user name and the server name; together they are written `user@server`
- the password (needed only once, in step 4.3)
- the web address under which that folder is shown, for example `https://www.example.org/climate/`

Why an extra user? If the Pi is ever stolen or broken into, this login can reach only that one
folder, and you can delete it without touching anything else.

### 4.2 Make the key on the Pi

```
ssh-keygen -t ed25519 -N "" -f ~/.ssh/tempview_upload_ed25519
```

This creates two files: the private half `tempview_upload_ed25519` (never give it away) and the
public half `tempview_upload_ed25519.pub`.

### 4.3 Hand the public half to the web space

Some providers have a field "SSH keys" or "public keys" in their menu. Show the public half with
the line below and paste it there:

```
cat ~/.ssh/tempview_upload_ed25519.pub
```

If your provider has no such field, place the key yourself. Connect once with the password
(do this right after logging in to the Pi, so that you are in your home folder):

```
sftp <user@server>
```

and type these five lines, one after the other:

```
mkdir .ssh
```
```
chmod 700 .ssh
```
```
put .ssh/tempview_upload_ed25519.pub .ssh/authorized_keys
```
```
chmod 600 .ssh/authorized_keys
```
```
bye
```

### 4.4 Test the key

```
sftp -i ~/.ssh/tempview_upload_ed25519 <user@server>
```

The first time it asks whether you trust this server; answer "yes". It must then let you in
**without asking for a password**. Type `bye` to leave. If it still asks for a password, the
public half is not in the right place; ask your provider's help pages for "SSH key login".

### 4.5 Tell the Pi where to send the files

```
mkdir -p ~/.config/tempview
```
```
echo '<user@server>' > ~/.config/tempview/upload-dest
```
```
chmod 600 ~/.config/tempview/upload-dest
```

Optional: a name for the place, shown in the title of the page. The files then go into a
sub-folder with that name (here `home`):

```
echo 'Home' > ~/.config/tempview/location
```

### 4.6 Switch the upload on

```
sh advancedTempLogger/tempview/install-export.sh
```

Now open the web address of the folder from step 4.1 (with `home/` at the end, if you chose a
place name). The same page as at home appears. From now on the Pi looks every five minutes
whether there is something new and uploads only then, and at least every six hours.

### 4.7 Good to know

- The page is **not secret**. Nothing links to it and it asks search engines to stay away, but
  whoever knows the address can read it. If you want a lock on it, use the password protection
  for folders that your web space offers.
- Nothing in your home is opened to the internet. The Pi calls out; nobody can call in.
- To stop the upload for good: delete the SFTP user (or its public key) at the provider.

---

## Part 5 (extra): Home-made Wi-Fi sensors

For places without Zigbee reach, or when you want air pressure as well, you can build sensors
from a Wemos D1 mini board and a DS18B20 or BME280 sensor. They report to the same post office
and show up on the same page by themselves.

This part does need some soldering and tool setup. It is described in
[esp8266/README.md](esp8266/README.md). In short: put the ready program on the board, switch it
on, join the Wi-Fi `Sensor-…` that it opens, and fill in the form at `http://192.168.4.1`
(your Wi-Fi, a name for the sensor, the address of the Pi, the MQTT user and password).

A printable case for such a sensor is in an older project:
https://github.com/kkunzelm/simpleTempLogger/tree/master/CAD

---

## Part 6 (extra): A printed case for the Pi

The folder `case/` holds a two-part case for the Raspberry Pi Zero W, ready for a 3D printer, in
two heights: one for a Pi with the row of pins, a slim one for a Pi without. You need four small
screws. See [case/README.md](case/README.md).

---

## If something does not work

| What you see | What to check |
|---|---|
| The Pi cannot be reached after the first start | wait ten minutes; check the Wi-Fi name and password in the Imager settings; the Pi Zero W only uses 2.4 GHz Wi-Fi |
| The page at home shows no sensors | on the bridge's web page: does the top say MQTT is connected? Are host (the Pi's address), user and password right? |
| The bridge shows strange signs or hangs right after flashing | it is still powered by the adapter; power it from its own USB socket |
| The bridge's console says `ZbState 99 Abort` | the Zigbee chip still has its old software; do step 7 of Part 2 |
| A sensor does not join | start `ZbPermitJoin 1` again and hold the sensor's button five seconds, close to the bridge |
| One sensor stops reporting | take its batteries out for ten seconds; look at `http://climate-pi.local:8086/events` for what happened |
| An extra "sensor" with a name like `0x3F7C` appears | the sensor sent readings before it had a name; name sensors right away. To tidy up, rename those lines in the month's data file (see `docs/operations.md`) |
| The web page outside is old | on the Pi: `systemctl --user status tempview-export` shows the last upload and any error |
| Everything stopped after the router got a new setting | the Pi or the bridge got a new address; give both fixed addresses in the router (steps 1.6 and 2.3) |

After a power cut you do not have to do anything. The Pi, the post office, the collector, the
upload and the bridge all start again by themselves.

**Where your data lives:** on the Pi in the folder `~/.local/share/tempview/`, one file per
month. Copy that folder now and then, and you have a complete backup.
