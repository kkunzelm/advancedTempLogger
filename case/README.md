# Printed case for the Raspberry Pi Zero W

A two-part case, made of plastic so that the Wi-Fi is not shielded. Two variants:

| Variant | For | Outside size | Screws |
|---|---|---|---|
| `pi-zero-case` | board **with** soldered 2×20 pin header (header covered) | 71 × 33.1 × 19 mm | 4 × M2.5 × 12 countersunk |
| `pi-zero-case-slim` | board **without** pin header | 71 × 33.1 × 10.7 mm | 4 × M2.5 × 8 countersunk |

![slim variant, assembled](renders/9-slim-front-assembled.png)
![slim variant, exploded](renders/11-slim-front-exploded.png)

State: the slim variant was printed once without problems; the check of its fit on the board
was still open when this was written. Of the tall variant only an earlier, 1 mm shorter version
was printed. So go through "To check on the first print" below.

## Files

| File | What |
|---|---|
| `pi-zero-case-cover.stl`, `pi-zero-case-slim-cover.stl` | cover, already upside down (top face on the bed) |
| `pi-zero-case-bottom.stl`, `pi-zero-case-slim-bottom.stl` | lid, floor on the bed |
| `pi-zero-case.FCStd`, `pi-zero-case-slim.FCStd` | FreeCAD files with the two parts `Cover` and `Bottom`, assembled |
| `build_case.py`, `build_case_slim.py` | the FreeCAD scripts that build the parts; all sizes are at the top of `build_case.py` |
| `renders/` | pictures of the two case parts without the board (1, 8: tall variant; 9, 11: slim variant) |

The scripts build the case around a 3D model of the board, check that no part touches it, and
export everything. That board model (a STEP file named `Raspberry PI Zero W.step`) is **not
included**, because it is somebody else's work. To rebuild after changing a size, get a STEP
model of the Pi Zero W (for example from the CAD model libraries on the web), put it next to
the scripts under that name, and run `freecadcmd build_case.py` or
`freecadcmd build_case_slim.py` in this folder. It prints `CLASH ... none` when no part touches
the board. The scripts expect the board corner at the origin, the long edge along X, and a pin
header solid labelled `HDRV40`; with another model, adjust the board data at the top of the
script.

## Design

- Corners R2 (seen from above), top and lower edges R0.8. Walls and top 2 mm.
- Air around the board 0.5 mm; 1.5 mm at the camera-connector end, because that connector
  sticks out about 1 mm past the board. That end is closed (no camera window).
- **HDMI and USB sockets are flush with the outside.** Their metal sticks out only 0.65 mm past
  the board edge, so there is no room for a wall in front of the board there. The front is a
  sandwich: cover wall above the board, the board edge visible as a recessed line, a lid lip
  below. Every plug that fits the bare board fits the case.
- Lid: sits inside the cover walls with 0.2 mm play. Four posts Ø6 carry the board at its
  mounting holes. Holes Ø2.9 with a 90° countersink.
- Cover: posts Ø6 above all four holes clamp the board against the lid posts. Pilot holes Ø2.2.
- Rounded window at the microSD end, tall enough for a fingernail.
- 8 vent slots 2 × 14 mm over the main chip, the same 8 in the lid below it.
- Tall variant: lid 3 mm, board 3 mm above the lid (the pin ends stick out 1.4 mm underneath),
  1 mm of air above the pin tips. Slim variant: lid 2 mm, board 1.2 mm above the lid, 0.6 mm of
  air above the HDMI socket, which is then the tallest part. **The slim case does not fit a
  board with pin header.**

## Parts and printing

- **Screws:** 4 × M2.5 countersunk, DIN 7991 (hex socket) or DIN 965 (cross head); length 12 mm
  for the tall, 8 mm for the slim variant (the length of a countersunk screw includes the head).
  They go in from below through lid and board and cut their own thread in the cover posts. Do
  not overtighten.
- **Assembly:** board on the lid posts, cover over it, turn over, screws in.
- **Print:** 0.2 mm layers, 3 walls, no supports. Cover upside down (as in the STL): the front
  openings are open towards the board and need no bridge; the microSD window bridges 16 mm.
  Lid floor down; the countersinks then open towards the bed (45° overhang, prints without
  supports). The slim variant was printed in PLA (215 °C nozzle, 60 °C bed, 3 mm brim): both
  parts on one plate, about 13 g and 65 minutes. PETG works as well and stands more heat.

## To check on the first print

- Camera connector: 1.5 mm of air at that end. If it still touches, raise `GAP_CAM`.
- Flush front: the board edge line (2 × 0.2 mm gaps) depends on the print being true to size;
  if the cover wall or the lid lip touches the board, raise `FRONT_GAP`.
- Pilot hole Ø2.2: if the screws are too hard to drive, open it to Ø2.3–2.4 (`PILOT`).
- The activity LED is not visible from outside (closed case).
