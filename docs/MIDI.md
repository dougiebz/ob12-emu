# MIDI

What the unit's firmware does with MIDI IN, measured on the emulator with firmware 1.52. A plug-in passes the
host's notes and controllers to that input as they come, so this is what a keyboard, a controller box or an
automation lane can move. The plug-ins send no MIDI back to the host.

## Controllers that always work

| CC | What it does |
|---|---|
| 1 | modulation wheel |
| 5 | portamento time |
| 7 | amplifier amount (volume) |
| 10 | pan |
| 11 | master volume |
| 64 | sustain pedal |
| 65 | portamento on, off |
| 68 | legato on, off |
| 126, 127 | mono, poly |
| 99, 98, 38 | any parameter of a program: see NRPN below |
| 0, 32 | bank, before a program change: see Programs |

Pitch bend and channel aftertouch work as well. As the unit comes, the other controllers do nothing.

## A controller for every knob and slider

The unit can give each of its 50 knobs and sliders a controller of its own:

1. Press SYSTEM, then 2 (MIDI CONTROLS).
2. Turn the data dial one step up: SETTING goes from PRESET to CUSTOM.
3. Press PROGRAM to leave. The unit stores the setting, so this is done once.

They then have these numbers. On the same page SLIDER picks a control and CC N. gives it another number.

| CC | Control | CC | Control |
|---|---|---|---|
| 0 | LFO1 Rate | 25 | Filter Resonance |
| 1 | LFO1 Fade | 26 | Filter Attack |
| 2 | Osc 2 level (balance) | 27 | Filter Decay |
| 3 | Ring Mod | 28 | Filter Sustain |
| 4 | Noise | 29 | Filter Release |
| 5 | Common Attack | 30 | Filter Env Depth |
| 6 | Common Decay | 31 | Filter LFO1 Depth |
| 7 | Common Env Depth | 32 | Amp Attack |
| 8 | Osc 1 saw level | 33 | Amp Decay |
| 9 | Osc 1 triangle level | 34 | Amp Sustain |
| 10 | Osc 1 pulse level | 35 | Amp Release |
| 11 | Osc 1 FM | 36 | Amp Amount |
| 12 | Osc 1 LFO1 Depth | 37 | Amp LFO1 Depth |
| 13 | Osc 1 Wave Ctrl | 38 | LFO2 Rate |
| 14 | Osc 1 PWM Depth | 39 | LFO2 Depth |
| 15 | Osc 2 saw level | 40 | Portamento time |
| 16 | Osc 2 triangle level | 41 | Overdrive |
| 17 | Osc 2 pulse level | 42 | Chorus |
| 18 | Osc 2 LFO1 Depth | 43 | Delay |
| 19 | Osc 2 Fine | 44 | Reverb |
| 20 | Osc 2 Width | 45 | EQ Low |
| 21 | Osc 2 PWM Depth | 46 | EQ Freq |
| 22 | Osc 2 Range | 47 | EQ B/C |
| 23 | Filter Frequency | 48 | EQ Q |
| 24 | Filter KBD Track | 49 | EQ High |

A number given to a control belongs to it, and that gets in the way of some others:

- 1, 5, 7, 10 and 11 still do what the first table says and move the control as well: the modulation wheel also moves
  LFO 1 fade.
- 38 no longer carries an NRPN's value, until LFO2 Rate has another number.
- 0 and 32 no longer select a bank, so a program change stays in bank A. The plug-ins' own program list reaches both
  banks all the same.

In CUSTOM the knobs also send these controllers on MIDI OUT; in PRESET they send NRPNs.

## NRPN

Every parameter of a program, with SETTING on PRESET as the unit comes: CC 99 with the number's MSB, CC 98 with
its LSB, then the value on **CC 38** (data entry LSB). CC 6 (data entry MSB), which many controllers send by default, does nothing here. The
number stays selected, so a sweep needs CC 38 alone after the first time. The numbers are from the operating
manual, pages 225 and 226; each was sent at both ends of its range and the unit kept the value (the level of a wave that is
switched off stays at 0).

Switches are 0 for off and 64 for on.

### LFO 1

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 72 | Wave type | 0 to 3 |
| 0 | 73 | Rate | 0 to 127 |
| 0 | 74 | Delay time | 0 to 127 |
| 0 | 75 | Fade time | 0 to 127 |
| 0 | 76 | Cutoff ratio | 0 to 7 |

### Osc common

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 12 | Osc1 envelope depth | 0 to 127 |
| 0 | 31 | Osc2 envelope depth | 0 to 127 |
| 0 | 33 | Balance 1 (Osc2 level) | 0 to 127 |
| 0 | 34 | Balance 2 (ring mod) | 0 to 127 |
| 0 | 35 | Balance 3 (noise) | 0 to 127 |
| 0 | 36 | Attack time | 0 to 127 |
| 0 | 37 | Decay 1 time | 0 to 127 |
| 0 | 38 | Decay 1 level | 0 to 127 |
| 0 | 39 | Decay 2 time | 0 to 127 |

### Oscillator 1

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 1 | Saw level | 0 to 127 |
| 0 | 2 | Triangle level | 0 to 127 |
| 0 | 3 | Pulse level | 0 to 127 |
| 0 | 4 | Saw shape | 0 to 127 |
| 0 | 5 | Triangle offset | 0 to 127 |
| 0 | 6 | Pulse width | 0 to 127 |
| 0 | 7 | FM | 0 to 127 |
| 0 | 8 | LFO 1 depth | 0 to 127 |
| 0 | 9 | PWM depth, LFO 1 | 0 to 127 |
| 0 | 10 | PWM depth, LFO 2 | 0 to 127 |
| 0 | 11 | PWM depth, EG | 0 to 127 |

### Oscillator 2

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 15 | Saw level | 0 to 127 |
| 0 | 16 | Triangle level | 0 to 127 |
| 0 | 17 | Pulse level | 0 to 127 |
| 0 | 20 | Pulse width | 0 to 127 |
| 0 | 21 | LFO 1 depth | 0 to 127 |
| 0 | 22 | PWM depth, LFO 1 | 0 to 127 |
| 0 | 23 | PWM depth, LFO 2 | 0 to 127 |
| 0 | 24 | PWM depth, EG | 0 to 127 |
| 0 | 25 | Sync | 0, 64 |
| 0 | 26 | Keyboard track | 0, 64 |
| 0 | 27 | Fixed pitch range | 0 to 127 |
| 0 | 28 | Fixed pitch fine | 14 to 114 |
| 0 | 29 | Pitch shift range | 40 to 88 |
| 0 | 30 | Pitch shift fine | 14 to 114 |

### Filters

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 51 | Attack | 0 to 127 |
| 0 | 52 | Decay 1 | 0 to 127 |
| 0 | 53 | Sustain | 0 to 127 |
| 0 | 54 | Release | 0 to 127 |
| 0 | 55 | Delay | 0 to 127 |
| 0 | 56 | Decay breakpoint | 0 to 127 |
| 0 | 57 | Decay 2 | 0 to 127 |
| 0 | 58 | Sustain time | 0 to 127 |
| 0 | 59 | Filter 1 type | 0 to 2 |
| 0 | 60 | Filter 1 frequency | 0 to 127 |
| 0 | 61 | Filter 2 type | 0 to 2 |
| 0 | 62 | Filter 2 delta | 0 to 127 |
| 0 | 63 | Resonance | 0 to 127 |
| 0 | 64 | Envelope depth | 0 to 127 |
| 0 | 65 | LFO 1 depth | 0 to 127 |
| 0 | 66 | Keyboard track | 0 to 127 |
| 0 | 67 | Routing | 0 to 2 |
| 0 | 68 | Balance | 0 to 127 |
| 0 | 69 | Filter 1 in | 0 to 4 |
| 0 | 70 | Filter 2 in | 0 to 4 |

### Amplifier

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 40 | Attack | 0 to 127 |
| 0 | 41 | Decay 1 | 0 to 127 |
| 0 | 42 | Sustain | 0 to 127 |
| 0 | 43 | Release | 0 to 127 |
| 0 | 44 | Delay | 0 to 127 |
| 0 | 45 | Decay breakpoint | 0 to 127 |
| 0 | 46 | Decay 2 | 0 to 127 |
| 0 | 47 | Sustain time | 0 to 127 |
| 0 | 48 | LFO 1 depth | 0 to 127 |
| 0 | 49 | Autopan | 0, 64 |

### LFO 2

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 13 | Depth on Osc1 | 0 to 127 |
| 0 | 32 | Depth on Osc2 | 0 to 127 |
| 0 | 50 | Depth on amplifier | 0 to 127 |
| 0 | 71 | Depth on filters | 0 to 127 |
| 0 | 77 | Wave select | 0 to 3 |
| 0 | 78 | Rate | 0 to 127 |
| 0 | 79 | Cutoff ratio | 0 to 7 |

### Unison

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 80 | Status | 0, 64 |
| 0 | 81 | Detune fine | 0 to 100 |
| 0 | 82 | Detune coarse | 0 to 24 |
| 0 | 83 | Fine random influence | 0 to 127 |

### Keyboard

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 0 | Osc1 octave shift | 62 to 66 |
| 0 | 14 | Osc2 octave shift | 62 to 66 |
| 0 | 84 | Voice reserve | 1 to 12 |

### Velocity

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 85 | Status | 0, 64 |
| 0 | 86 | Type | 0 to 1 |
| 0 | 87 | Curve | 0 to 7 |
| 0 | 88 | Dynamic value | 1 to 127 |
| 0 | 89 | Amp amount | 0 to 127 |
| 0 | 90 | Amp attack | 0 to 127 |
| 0 | 91 | Amp decay | 0 to 127 |
| 0 | 92 | Filter cutoff | 0 to 127 |
| 0 | 93 | Filter attack | 0 to 127 |
| 0 | 94 | Filter decay | 0 to 127 |
| 0 | 95 | Filter envelope depth | 0 to 127 |
| 0 | 96 | Balance 1 | 0 to 127 |
| 0 | 97 | Balance 2 | 0 to 127 |
| 0 | 98 | Balance 3 | 0 to 127 |
| 0 | 99 | Osc common attack | 0 to 127 |
| 0 | 100 | Osc common decay | 0 to 127 |
| 0 | 101 | Osc common depth 1 | 0 to 127 |
| 0 | 102 | Osc common depth 2 | 0 to 127 |
| 0 | 103 | Osc1 pulse width | 0 to 127 |
| 0 | 104 | Osc2 pulse width | 0 to 127 |
| 0 | 105 | LFO 1 fade | 0 to 127 |
| 0 | 106 | Osc1 FM | 0 to 127 |
| 0 | 107 | Osc2 detune | 0 to 127 |

### Aftertouch

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 0 | 108 | Status | 0, 64 |
| 0 | 109 | Curve | 0 to 7 |
| 0 | 110 | Amp amount | 0 to 127 |
| 0 | 111 | Filter cutoff | 0 to 127 |
| 0 | 112 | Balance 1 | 0 to 127 |
| 0 | 113 | Balance 2 | 0 to 127 |
| 0 | 114 | Balance 3 | 0 to 127 |
| 0 | 115 | Osc1 pulse width | 0 to 127 |
| 0 | 116 | Osc2 pulse width | 0 to 127 |
| 0 | 117 | LFO 1 to Osc1 | 0 to 127 |
| 0 | 118 | LFO 1 to Osc2 | 0 to 127 |
| 0 | 119 | LFO 1 to filters | 0 to 127 |
| 0 | 120 | LFO 1 to amp | 0 to 127 |
| 0 | 121 | Osc1 FM | 0 to 127 |
| 0 | 122 | Osc2 detune | 0 to 127 |
| 0 | 123 | LFO 1 rate | 0 to 127 |
| 0 | 124 | LFO 2 rate | 0 to 127 |

### Equalizer

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 1 | 0 | Bypass | 0, 64 |
| 1 | 1 | Type | 0 to 1 |
| 1 | 2 | Graphic low | 52 to 76 |
| 1 | 3 | Graphic mid low | 52 to 76 |
| 1 | 4 | Graphic mid center | 52 to 76 |
| 1 | 5 | Graphic mid high | 52 to 76 |
| 1 | 6 | Graphic high | 52 to 76 |
| 1 | 7 | Parametric low | 52 to 76 |
| 1 | 8 | Parametric mid frequency | 52 to 76 |
| 1 | 9 | Parametric mid Q | 52 to 76 |
| 1 | 10 | Parametric mid boost/cut | 52 to 76 |
| 1 | 11 | Parametric high | 52 to 76 |

### Effects

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 1 | 12 | Router | 0 to 10 |
| 1 | 13 | Configuration | 1 to 23 |
| 1 | 14 | Aux mode | 0 to 1 |
| 1 | 15 | Overdrive status | 0, 64 |
| 1 | 16 | Overdrive level | 0 to 127 |
| 1 | 17 | Overdrive drive | 0, 64 |
| 1 | 18 | Overdrive type | 0 to 10 |
| 1 | 19 | Overdrive high damp | 0 to 15 |
| 1 | 20 | Chorus status | 0, 64 |
| 1 | 21 | Chorus level | 1 to 127 |
| 1 | 22 | Chorus rate | 1 to 127 |
| 1 | 23 | Chorus depth | 1 to 127 |
| 1 | 24 | Chorus feedback | 14 to 114 |
| 1 | 25 | Chorus pre-delay | 0 to 100 |
| 1 | 26 | Delay status | 0, 64 |
| 1 | 27 | Delay level | 0 to 127 |
| 1 | 28 | Delay time | 0 to 127 |
| 1 | 29 | Delay feedback | 14 to 114 |
| 1 | 30 | Delay high damp | 0 to 15 |
| 1 | 31 | Delay modulation depth | 0 to 127 |
| 1 | 32 | Delay modulation rate | 0 to 127 |
| 1 | 33 | Reverb status | 0, 64 |
| 1 | 34 | Reverb level | 0 to 127 |
| 1 | 35 | Reverb time | 0 to 119 |
| 1 | 36 | Reverb type | 0 to 5 |
| 1 | 37 | Reverb pre-delay | 0 to 100 |
| 1 | 38 | Reverb high damp | 1 to 15 |

### Parts

| MSB | LSB | Parameter | Values |
|---|---|---|---|
| 1 | 39 | Part 1 bus | 0 to 5 |
| 1 | 40 | Part 2 bus | 0 to 5 |
| 1 | 41 | Part 3 bus | 0 to 5 |
| 1 | 42 | Part 4 bus | 0 to 5 |
| 1 | 43 | Part 1 level | 0 to 127 |
| 1 | 44 | Part 2 level | 0 to 127 |
| 1 | 45 | Part 3 level | 0 to 127 |
| 1 | 46 | Part 4 level | 0 to 127 |
| 1 | 47 | LFO 1 link, part 1 | 0 to 3 |
| 1 | 48 | LFO 1 link, part 2 | 0 to 3 |
| 1 | 49 | LFO 1 link, part 3 | 0 to 3 |
| 1 | 50 | LFO 1 link, part 4 | 0 to 3 |
| 1 | 51 | Chorus link | 0 to 3 |
| 1 | 52 | Delay link | 0 to 3 |
| 1 | 53 | Part 1 low key | 21 to 108 |
| 1 | 54 | Part 1 high key | 21 to 108 |
| 1 | 55 | Part 2 low key | 21 to 108 |
| 1 | 56 | Part 2 high key | 21 to 108 |
| 1 | 57 | Part 3 low key | 21 to 108 |
| 1 | 58 | Part 3 high key | 21 to 108 |
| 1 | 59 | Part 4 low key | 21 to 108 |
| 1 | 60 | Part 4 high key | 21 to 108 |
| 1 | 61 | Part 1 transpose | 52 to 76 |
| 1 | 62 | Part 2 transpose | 52 to 76 |
| 1 | 63 | Part 3 transpose | 52 to 76 |
| 1 | 64 | Part 4 transpose | 52 to 76 |
| 1 | 65 | Transpose | 52 to 76 |

## Programs

Bank select and program change call up a program from any page of the unit but WRITE:

| CC 0 | CC 32 | Program change 0 to 127 |
|---|---|---|
| 64 | 0 | programs A-001 to A-128 |
| 64 | 64 | programs B-001 to B-128 |
| 0 | 0 | timbres A-001 to A-128, into the part in use |
| 0 | 64 | timbres B-001 to B-128, into the part in use |

The plug-ins also give the host the list of the 256 programs with their names, the user's own included:

- **VST3:** a program list, and a parameter named Program that a host without a menu for such lists shows with the
  names as its values. It can be automated.
- **CLAP:** presets inside the plug-in, for a host with a preset browser.
- **Audio Unit:** factory presets.

A host may repeat the program it has stored when it opens a project. That does not call the program up again, so
an edited sound that came back with the project stays.

If a controller does nothing, look at SYSTEM, 1 (MIDI COMMON), IN FLT: CC, PG and SYS-EX must be OFF there (a filter
that is ON drops the messages).
