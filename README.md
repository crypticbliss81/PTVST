# PTVST

## Änderungen 0.7.2

Overdrive, Bit-Tiefe, Reverb Send und Delay Send reagieren auch auf gehaltene Töne.
Die Leertaste startet und stoppt die interne Wiedergabe. Im Song-Fenster beginnt
sie an der gewählten Songposition, sonst am Pattern-Cursor. Läuft der DAW-Transport,
schaltet die Leertaste die Wiedergabe von PTVST stumm oder wieder an.
Die DAW muss das Plugin auch bei gestopptem Transport verarbeiten, damit die
interne Vorschau hörbar ist.

## Änderungen 0.7.1

Filtertypen lassen sich direkt anklicken. Hoch und Runter folgen der sichtbaren
Reihenfolge der Filterliste. Filteränderungen wirken auch auf gehaltene Töne.
Neue WAV-Instrumente starten mit vollständig geöffnetem Cutoff.

## Änderungen 0.7.0

- Neue Fenster starten mit 18 px Schrift. Gespeicherte DAW-Zoomwerte bleiben erhalten.
- Doppelklick auf einen Instrumentbalken setzt ihn auf die Mitte. Im Sample Editor
  setzt Doppelklick den gewählten Marker auf 50 %.
- Die Audioengine liest CE-Hüllkurven und LFOs für Lautstärke, Panorama und Filter.
  Sie hat Tempo-Delay, einfachen Reverb, resonante Filter und weitere Step-FX
  für Tonhöhe, Filter, Richtung, Slice, Chance und Verzerrung.

Die Effekte und Hüllkurven sind portable Annäherungen. Vollständige CE-Gleichheit,
Granular/Wavetable, Synths und komplexe Sequencer-FX fehlen weiterhin.

## Änderungen 0.6.1

Neu importierte WAV-Samples starten bei 0 dB. Bei PTI-Dateien bleiben die
gespeicherten Instrumentwerte erhalten. Die PC-Klaviertasten spielen das gewählte
Instrument auch im Sample Editor und in den übrigen Zusatzfenstern. Nur im Pattern
schreibt REC Noten ins Raster. `+` und `−` ändern die Oktave auch in den Zusatzfenstern.

## Audio ab 0.6.0

Beim Start der DAW-Wiedergabe spielt PTVST die Sample-Spuren des aktuellen Patterns
über den Stereo-Ausgang. Im Song Mode wird die Songliste abgespielt. PC-Tastatur und
MIDI-Eingang spielen das gewählte Instrument zur Vorschau.

Die erste portable Engine orientiert sich an der Tracker CE. Sie unterstützt Tuning,
Start und Ende, Vorwärts-, Rückwärts- und Ping-Pong-Schleifen, Lautstärke, Panorama,
einfache Filter, Bit-Tiefe, Overdrive sowie Volume- und Pan-FX pro Step.
Vollständige Hüllkurven, LFOs, Delay/Reverb, weitere FX, Slice/Granular/Wavetable
und Synth-Instrumente fehlen noch. Der Klang ist daher noch nicht CE-identisch.
Sample-Dateien bleiben über ihren Pfad verknüpft und müssen verfügbar bleiben.

## Noteneingabe ab 0.5.1

Esc aktiviert den roten REC-Rahmen. Im Pattern auf die Notenspalte gehen und die Klaviertasten drücken. Die Tastenpositionen entsprechen BlissDaw. `+` und `-` ändern die Oktave, Strg+Hoch/Runter wählt das Instrument. `1` oder `^` setzt Note Off. In der Instrumentspalte können zwei Ziffern eingegeben werden.

Bei ausgeschaltetem REC werden Noten zur Vorschau und über den MIDI-Ausgang zum Host geschickt. Die Standardanzeige „New project“ in der Titelzeile entfällt.

## Stand 0.5.0

- **FILE** enthält New, Open, Save, Save as und den Export von Tracker-Projekten, Samples und einfachen WAV-Spuren.
- **VIEW** öffnet Song Mode, Sample Editor und Sample Recorder. F4 öffnet den Sample Editor (Sample bearbeiten), nochmal F4 Sample Playback (Start, Loop, Slices, Wavetable, Granular). Siehe „Stand 0.13.0“.
- Instrument Parameters lassen sich mit Mausrad oder Ziehen ändern. Im Sample Loader öffnen Doppelklick und Enter Ordner oder importieren Dateien. WAV und PTI können auch auf das Plugin gezogen werden und belegen den nächsten freien Instrumentplatz.
- **HARDWARE** enthält VST mode und Card as drive. Neue Projekte und importierte WAV-Instrumente erhalten Vorschlagsnamen.
- Der Recorder nimmt bis zu 120 Sekunden Stereo auf. Die DAW routet ihre Audioquelle auf **Record input**. ASIO- und Wave-Geräte werden über die DAW ausgewählt. Save to slot schreibt eine WAV-Datei und importiert sie.
- Der einfache Stem-Export berücksichtigt Noten, Tuning, Lautstärke und Panorama. Tracker-FX, Hüllkurven und Schleifen fehlen. MIDI-Spuren werden nicht als Audio gerendert.
- Tracker-Export und Aufnahme wurden noch nicht in einer echten DAW oder auf einer Tracker-Karte geprüft. Export legt einen neuen Projektordner an. Vorhandene fremde Ordner werden nicht überschrieben.

`sources\patcher.ps1` erstellt und installiert lokale Dateipakete ohne neue Patch-EXE. Vorhandene Dateien werden unter `sources\backup` gesichert. Änderungen am C++-Code benötigen weiterhin einen Build.

```powershell
.\sources\patcher.ps1 -Package C:\PTVST-patch -CreatePackage -Files 'sources/src/version.h'
.\sources\patcher.ps1 -Package C:\PTVST-patch -WhatIf
.\sources\patcher.ps1 -Package C:\PTVST-patch
```

Der Pattern-Editor des Trackers als VST3-Plugin für BlissDaw und andere DAWs, mit allen Spuren nebeneinander.
Kostenlos. Nicht von Polyend.

## Starten
- Das Plugin ist der Ordner `C:\PTVST\PTVST.vst3`. Installiert ist eine Kopie in
  `C:\Program Files\Common Files\VST3\PTVST.vst3`, dort findet BlissDaw es.
- Nach einem neuen Build die Kopie erneuern (DAW vorher schließen, Windows fragt nach Adminrechten):
  `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\install_windows.ps1`
- Log: `%LOCALAPPDATA%\PTVST\ptvst.log` (vorheriger Lauf: `ptvst.log.old`). Lädt eine DAW das Plugin
  direkt aus `C:\PTVST`, liegt das Log in `C:\PTVST`.

## Tracker-Fenster (neu in 0.4.0)
Wie am Tracker gibt es neben dem Pattern weitere Fenster (Menü **VIEW** oder Tasten):
| Taste | Fenster | Tracker-Taste |
|---|---|---|
| F1 | Pattern | Pattern |
| F2 | Instrument Parameters (Seite 1), nochmal F2 = Instrument Effects (Seite 2) | Params |
| F3 | Sample Loader | Sample Load |

- **Instrument Parameters**: Volume, Panning, Tune, Finetune, Filter, Cutoff, Resonance; Seite 2 Overdrive, Bit depth,
  Reverb send, Delay send. Werte und Balken wie am Tracker, aus den Instrument-Dateien des Projekts.
  Links/Rechts wählt den Wert, Enter (auf More/Back) wechselt die Seite, Strg + Hoch/Runter oder Bild hoch/runter wählt das Instrument.
- **Sample Loader**: links die Ordner und Dateien (.wav, .pti) – Start ist die Karte des Trackers (wenn als Laufwerk offen)
  oder die Karte/Kopie, auf der das Projekt liegt. In der Mitte die 48 Instrumente, rechts Angaben zur gewählten Datei.
  Hoch/Runter wählt, Links/Rechts wechselt die Liste, Enter oder Doppelklick öffnet einen Ordner, Rücktaste geht hoch.
- **Noch nicht**: Werte ändern, Vorhören, Importieren (kommt mit Klang und Bearbeiten). Sample Editor und die anderen Fenster folgen.

## Menü (neu in 0.3.1)
Oben links wie in BlissDaw: **FILE**, **EDIT**, **VIEW**, **TRACK**, **HARDWARE** (Stand 0.25.0). Klick auf einen Titel öffnet das Menü,
mit der Maus über die anderen Titel fahren wechselt, Klick daneben oder Esc schließt. Mit offenem Menü gehen
auch die Pfeiltasten (hoch/runter = Eintrag, links/rechts = anderes Menü) und Enter.
| Menü | Inhalt |
|---|---|
| FILE | Open project… (Strg + O), Reload project (Strg + R, liest den Ordner neu, bleibt beim Pattern), Show project folder (Explorer), Tracker: VST mode, Card as drive |
| EDIT | Record mode (Esc), voriges/nächstes Pattern, erster/letzter Step. Undo, Cut, Copy, Paste, Delete sind schon da, aber grau: Bearbeiten kommt später |
| VIEW | Pattern (F1), Instrument Parameters (F2), Instrument Effects, Sample Loader (F3), voriges/nächstes Instrument (seit 0.4.0) |
| TRACK | Steps per pattern, Song mixdown (seit 0.25.0) |
| EDIT > Preferences | Fenster mit Display (Zoom, Schriftgröße), Audio (nur EXE) und General (Pads leuchten beim Drücken, gehaltene Pfeiltasten wiederholen, Log-Datei öffnen) |

Die Tracker-Einstellungen gelten für alle Projekte und stehen in `%LOCALAPPDATA%\PTVST\settings.ini`;
Schriftgröße und Fenstergröße gehören zum DAW-Projekt.

## Tracker als Controller (VST-Mode, neu in 0.3.0)
Dafür braucht der Tracker die eigene PTVST-Firmware: `C:\PTVST\Firmware\PolyendTracker_VST_1.2.0b.ptf`
(Community Edition 1.2.0b mit VST-Mode; nur für den ursprünglichen Tracker, nicht Tracker+ oder Mini).

**Aufspielen (macht nur der Nutzer, nur über das Update-Menü des Trackers):** die Datei auf die Karte
des Trackers in den Ordner `Firmware` kopieren, dann am Tracker *Config > Firmware > Firmware update*.
Zurück geht es genauso mit einer normalen Firmware. Vorher sichern, was auf der Karte wichtig ist.

| Was | Wie |
|---|---|
| VST-Mode an | Knopf „VST mode“ oben im Plugin, oder am Tracker *Config > USB > VST mode*. Der Tracker meldet sich dann als „Tracker VST“ an (nur MIDI, kein Audio) und zeigt „VST mode“ |
| VST-Mode aus | Knopf „VST mode“ noch einmal, oder Power am Tracker, oder Kabel ziehen |
| Karte als Laufwerk | Knopf „Drive“ (nur im VST-Mode): die Karte erscheint als Laufwerk, ohne dass sich ein Explorer-Fenster öffnet; die Statuszeile zeigt den Buchstaben. „Open“ startet dann im Ordner `Projects` der Karte |
| Laufwerk zu | Knopf „Drive“ noch einmal: Windows schreibt alles fertig und gibt das Laufwerk frei, erst dann bekommt der Tracker die Karte zurück. Ist noch etwas darauf offen, bleibt es offen und die Statuszeile sagt es |
| Tasten am Tracker | Pfeile = Cursor (gehalten: wiederholt), Shift + Pfeil = Block auswählen, Rec = REC-Modus, Drehknopf = Steps (mit Shift 16), mit REC der Wert, Pattern gedrückt + Drehknopf = Pattern wechseln. Alle anderen Tasten: Stand 0.27.0 und 0.28.0 weiter unten |
| Pads | spielen Noten, mit REC schreiben sie sie ins Pattern (Stand 0.29.0 weiter unten). Sie leuchten beim Drücken auf |
| Statuszeile | „Tracker: not found / normal mode / VST mode“, dazu Laufwerk und Probleme |

Gut zu wissen:
- Jeder Wechsel (VST-Mode an/aus, Laufwerk auf/zu) meldet den Tracker neu an: MIDI ist dann etwa
  2 Sekunden weg, PTVST verbindet sich von selbst wieder.
- Ein MIDI-Anschluss kann unter Windows nur von einem Programm geöffnet sein. Hat die DAW den Anschluss
  „Tracker VST“ (oder zum Einschalten „Tracker“) schon offen, sagt die Statuszeile „in use“: dann den
  Anschluss in den MIDI-Einstellungen der DAW abwählen, oder den VST-Mode am Tracker im Menü einschalten.
- Die Windows-Einstellungen für automatische Wiedergabe bleiben unverändert; PTVST hält sie nur für die
  Karte des Trackers zurück, solange es läuft.

## Was 0.2.0 kann
| Was | Wie |
|---|---|
| Projekt öffnen | Knopf „Open“ oben oder Strg + O, dann den Projektordner wählen (der Ordner mit `project.mt`, z. B. `Projects\Mein Song`). PTVST liest nur, es ändert dort nichts |
| Pattern | „<“ und „>“ oben oder Strg + Bild auf/ab: voriges/nächstes Pattern des Projekts |
| Anzeige | Noten, Instrumente (01–48, M01–M16 für MIDI) und FX mit den Kürzeln wie am Tracker, Spurnamen aus dem Projekt; alte Dateien werden wie von der CE umgerechnet |
| REC | Esc schaltet den Aufnahme-Modus ein und aus; an = roter Rahmen um das Trackerfeld und „REC“ oben |
| Tasten | gehen ohne vorherigen Klick: PTVST holt sich den Fokus aus dem leeren Plugin-Fenster der DAW |
| Spuren | so viele wie im Projekt eingestellt (4, 8, 12 oder 16) nebeneinander, Farben wie die CE |
| Fenster | Größe frei; passt das Pattern ganz hinein, steht es oben, sonst scrollt es wie am Tracker |
| Schrift | automatisch 10–15 px, so dass alle Spuren passen; Strg + Rad oder Strg +/− ändert, Strg + 0 = automatisch |
| Cursor | Pfeile, Bild auf/ab (16 Steps), Pos1/Ende, Tab = nächste Spur, Mausklick, Mausrad |
| Transport | Tempo, Start/Stopp und Position kommen von der DAW, der Playhead läuft mit (4 Steps je Viertel) |
| Ton | Stereo-Ausgang, noch still; MIDI-Eingang und -Ausgang sind angemeldet |
| Speichern | das ganze geöffnete Projekt (alle Patterns, Song-Reihenfolge, Spurnamen), Fenstergröße und Zoom stehen im DAW-Projekt |

## Rechtliches
- VST3-C-Schnittstelle: Steinberg, MIT (`PTVST.vst3\Contents\Resources\LICENSE-VST3.txt`).
- Farben, Datenaufbau, Dateiformate und FX-Anzeige aus der Polyend Tracker Community Edition, MIT mit
  Einschränkung (`LICENSE-TRACKER-CE.txt`). PTVST darf deshalb nicht verkauft werden.
- Die Firmware ist eine geänderte Community Edition (Quellen und Lizenz in `sources\firmware\tracker-ce`).
  „PolyendTrac…“ im Dateinamen verlangt der Bootloader des Trackers, sonst zeigt er die Datei nicht an.

## English
New in 0.6.0: PTVST renders sample tracks to the stereo output. Start the DAW transport
to hear the current pattern, or open Song mode to play the song order. The PC keyboard
and incoming MIDI notes preview the selected sample instrument. The portable engine
supports sample tuning, start/end points, forward/backward/ping-pong loops, volume,
panning, basic filtering, bit depth and overdrive. Volume and panning step FX are supported.

The engine is an initial CE-based implementation. Full CE envelopes, LFOs, delay/reverb,
advanced step FX, slice/granular/wavetable playback and synth instruments are still missing.
Sample files remain referenced by path. Keep the project folder or imported files available.
PTVST shows the Tracker pattern editor with all tracks side by side as a VST3 plugin.

New in 0.4.0: Tracker screens rebuilt after the CE: Instrument Parameters (pages 1 and 2) and Sample Loader (file browser, instrument list, file facts), menu VIEW, keys F1/F2/F3 and the Tracker's Pattern/Params/Sample Load buttons. Instrument files are now read completely (all values, old versions translated like the CE). Values are shown only; changing them comes later.

New in 0.3.1: a menu bar in the manner of BlissDaw: FILE (open, reload, show folder, VST mode, card as drive), EDIT (record mode, patterns, first/last step; editing entries greyed until editing exists), PREFERENCES (font size, Tracker pad lights and button repeat, open the log). Global preferences live in `%LOCALAPPDATA%\PTVST\settings.ini`.

New in 0.3.0: VST mode. With its own firmware (`Firmware\PolyendTracker_VST_1.2.0b.ptf`, the Tracker CE with VST mode) the Tracker becomes a USB MIDI controller "Tracker VST" (no audio): its buttons, pads and encoder move the cursor, toggle record mode and switch patterns, and the plugin lights its pads. The "VST mode" button switches the mode on and off; the "Drive" button opens the Tracker's card as a drive without an Explorer window (AutoPlay is held back for it) and gives it back safely (flushed, locked and dismounted first).

New in 0.2.0: opens a Tracker project folder (Open button or Ctrl+O) read-only: all patterns, song order, track names and instrument names, with the same old-version conversions as the Tracker CE. Steps show the Tracker's own FX labels and instrument numbers. Ctrl+PgUp/PgDn or the < > buttons switch patterns. The whole project is stored in the DAW project.

0.1.0: first plugin: VST3 bundle, resizable editor with all 16 tracks, host transport with a moving playhead, silent stereo output, MIDI in/out buses, state saved in the DAW project. Esc toggles record mode (red frame), keys work without clicking into the window first.

## Stand 0.8.0

Beim Stoppen bleibt der Cursor an der letzten Position. Leertaste startet die lokale
Wiedergabe wieder dort. Startet die DAW neu, folgt PTVST ihrer Zeitposition.

Sample-Slices, Wavetable und Granular sind in vereinfachter Form verfügbar.
Roll, Gate, Glide, Slides, Zufallswerte und Akkord-Arpeggios wurden ergänzt.
Die DAW kann sieben zusätzliche Stereo-Ausgänge aktivieren. MIDI-Spuren senden
Noten und Akkorde über MIDI Out. Die vollständige CE-Synth-Engine und ein
Klangvergleich mit der CE stehen noch aus.
## Stand 0.9.0

- [PTVST.exe](PTVST.exe) startet den Editor eigenständig unter Windows.
  Oben lassen sich BPM, Wiedergabe, Audio-Ausgang und MIDI-Ausgang einstellen.
  Die Aufnahme nutzt bei Bedarf den Windows-Standard-Audioeingang.
- Die EXE verwendet dieselben Projektdateien, Fenster und die gleiche Audio-Engine
  wie das VST. Audio läuft über Windows WaveOut, mit 48 kHz oder 44,1 kHz.
- Im VST wird gültiges DAW-Tempo auch bei gestopptem Transport übernommen.
  Ohne gültige Tempoangabe zeigt der Editor Tempo --. Der Host muss dafür
  Verarbeitung mit einem gültigen VST3-Prozesskontext ausführen.
## Stand 0.10.0

- Stop hält die letzte Position. Der nächste Start beginnt bei Step 1, auch wenn
  die DAW an einer anderen Zeitposition startet.
- VIEW öffnet Instrument Envelopes (F5), Mixer (F6), Performance (F7) und
  Project Config (F8). Werte lassen sich per Maus, Rad oder Pfeiltasten ändern.
- Der Mixer steuert Lautstärke, Panorama, Mute und Solo je Spur. Performance
  bietet zusätzlich Transposition. Die Werte werden im DAW-Projekt gespeichert.
- Im Pattern wählt Shift + Pfeile Schritte und Spuren aus. Strg+C/X/V sowie
  Strg+Z/Y kopieren, schneiden, fügen ein oder machen Änderungen rückgängig.
- Die eigenständige EXE wird für diesen Build nicht neu gebaut.

## Stand 0.10.2

- Startet die DAW, folgt PTVST immer ihrer Position. Leertaste im PTVST-Fenster startet eigenständig bei Step 1.
  Startet die DAW währenddessen, übernimmt sie. Leertaste bei laufender DAW pausiert PTVST und steigt
  danach an der DAW-Position wieder ein.

## Stand 0.10.1

- Änderungen an Hüllkurven und LFOs (F5) werden beim Speichern auch in Instrumente aus
  geladenen Projekten und PTI-Dateien geschrieben.
- F5: LFO amount, Grain length, Grain position und Fine tune wirken jetzt auf den Klang.
  Loop 0 = Hüllkurve, 1 = LFO, 2 = Wavetable-Hüllkurve, 3 = Wavetable-LFO (wie die CE).
  Bei 2 und 3 heißt die Form "WT shape" (0-255). Warp und Freeze-Punkt werden aus der Datei
  gelesen, lassen sich aber noch nicht im Fenster ändern.
- LFOs laufen im richtigen Tempo (vorher viermal zu langsam).
- Der Stem-Export nutzt dieselbe Lautstärkekurve wie die Wiedergabe.
- PTVST.exe ist auf demselben Stand wie das VST.

## Stand 0.11.0

- PTVST.exe spielt über WASAPI, WASAPI exklusiv, ASIO oder WaveOut. Oben in der Leiste: Treiber, Gerät,
  Puffergröße, "Panel" (Einstellfenster des ASIO-Treibers), MIDI. Die Audio-Auswahl wird gemerkt
  (`standalone.ini` neben `settings.ini`).
- ASIO: Ausgabe auf Kanal 1/2 in der Abtastrate des Treibers, Aufnahme von Eingang 1/2.
- Fällt ein Gerät aus, versucht PTVST es mehrmals neu zu öffnen.
- WaveOut hält jetzt mindestens 64 ms Ton vor. Mit den vorherigen 16 ms lief es an einer MOTU M Series zu langsam.

ASIO ist eine Marke der Steinberg Media Technologies GmbH.

## Stand 0.12.0

- F5 bis F8 sind neu gebaut, nach dem Aufbau der CE: Listen und Balken in Spalten, Beschriftung unten,
  roter Rahmen um die gewählte Spalte. Links/Rechts wechselt die Spalte, Hoch/Runter oder Rad ändert, Klick wählt.
- F5: Ziel, Typ (Off, Envelope, LFO, WT Env, WT LFO), dann die passenden Regler. Warp ist jetzt einstellbar. Delay und
  Hold zeigt die CE nicht; Werte aus Dateien bleiben erhalten und wirken weiter.
- F6: Pegelanzeige, Lautstärke in dB, Panorama, Mute und Solo je Spur. MIDI-Spuren haben nur Mute und Solo.
- F7: echte Performance-Effekte. Unten Spuren anklicken, oben einen Wert anklicken. Rad auf dem Wert ändert ihn, Rad auf
  dem Namen wählt einen anderen Effekt. Beim Verlassen der Seite enden die Effekte, die Werte bleiben gespeichert.
  Auf MIDI-Spuren wirken nur Volume/Velocity und Tune, jeweils ab der nächsten Note.
- F8: Gruppe, Einstellung, Wert. Transpose liegt jetzt hier statt auf F7.
- PTVST.exe hat ein eigenes Icon.

## Stand 0.13.0

- **F4 ist jetzt der Sample Editor der CE.** Links die Wellenform, rechts die Effekte, unten die Knöpfe. Mit der Maus einen
  Bereich ziehen (Doppelklick: alles), Rad über der Wellenform zoomt. Effekt wählen, dann „Select effect“: Regler einstellen,
  Preview hören, Apply übernimmt. Crop und Reverse haben keine Regler und wirken sofort.
- 17 Effekte: Normalizer, Crop, Reverse, Amplifier, Overdrive, Delay, Bitcrusher, Chorus, Flanger, Equalizer, Limiter,
  Compressor, WT Smoother, Timestretch Beat und Note, Fade In, Fade Out. „More“ zeigt Load WAV und Export WAV.
- Deine Originaldatei wird nie verändert. Jedes Apply schreibt eine neue WAV in den Ordner `samples` neben `settings.ini`.
  Dort wird nichts automatisch gelöscht. Undo geht bis zu 32 Schritte zurück, solange der Editor offen ist und das
  Projekt nicht neu geladen wurde.
- **Nochmal F4: Sample Playback.** Rechts die acht Abspielarten, links die Punkte zum Ziehen. Slices lassen sich setzen,
  verschieben, entfernen und gleichmäßig verteilen. Wavetable und Granular haben ihre eigenen Werte.
- **F7 hat sechs neue Effekte:** Sample position, Sample end, Sample playback (vorwärts/rückwärts), Step repeater,
  Pattern play mode (rückwärts, zufällig, C1 bis C20) und Pattern length. Pattern length wirkt immer auf alle Spuren.
  Bei einer Schleife über das ganze Sample bewirkt Sample position nichts, wie in der CE.
- Speichern: 16-Bit-Samples mit 44,1 kHz bleiben Bit für Bit gleich. Eine alte `.pti` auf demselben Platz wird im
  Zielordner in `.pti.old` umbenannt, sonst würde sie beim Öffnen vor dem bearbeiteten Sample geladen.
- Nicht dabei: die „Modular“-Effekte (Programme für den Prozessor des Trackers) und die CC-Zeile auf F7.

## Stand 0.14.0

- **Automatische Slices:** F4, F4, Abspielart Slice oder Beat Slice, „More“, dann „Slice Auto“. Ein neuer Slice beginnt dort, wo
  das Sample plötzlich lauter wird. Es sind höchstens 48, und zwischen zwei Slices liegen mindestens etwa 0,2 Sekunden.
- Sind schon Slices da, fragen „Slice Auto“ und „Slice Evenly“ nach: nochmal drücken ersetzt sie, alles andere bricht ab.

## Stand 0.15.0

- **PTVST.exe: die graue Leiste oben ist weg.** Treiber, Ausgang, Puffergröße, ASIO-Einstellfenster und MIDI-Ausgang liegen
  jetzt im Klappmenü **AUDIO** (seit 0.25.0: EDIT > Preferences > Audio) mit Untermenüs, wie in BlissDaw. Rechts im Menü steht, was gerade gewählt ist.
- Tempo und Play stehen in der Titelzeile. Tempo: anklicken und tippen (Enter übernimmt, Esc bricht ab) oder Mausrad.
- FILE hat in der EXE „Quit“ (Alt+F4). Gibt es keinen Ton, steht der Grund rot in der Statuszeile.
- Im VST-Plugin ändert sich nichts: Audio und Tempo kommen dort von der DAW.
- Seit 0.15.1 stehen die ASIO-Treiber einzeln unter AUDIO > Driver. PTVST wählt keinen mehr von selbst.
- Seit 0.15.2: Tempo mit gedrückter Maustaste hoch/runter ziehen ändert es in 1er-Schritten, mit Umschalt in 0,1er-Schritten.

## Stand 0.16.0

- **PTVST.exe hat einen MIDI-Eingang** (AUDIO > MIDI input): Tracker im normalen Modus oder ein beliebiges Keyboard spielt das
  gewählte Instrument, mit Anschlagstärke. Bei REC im Pattern-Fenster werden die Noten eingetragen: gestoppt am Cursor (der rückt weiter),
  bei laufender Wiedergabe an der gerade gespielten Zeile. Die Anschlagstärke wird nicht eingetragen.
- **AUDIO > Follow MIDI clock and start/stop:** Tempo, Start, Continue und Stop kommen vom MIDI-Eingang. PTVST hält auch die Position
  nach. Das Tempo des Projekts wird dabei übernommen.
- Am Tracker unter *Config > MIDI*: „MIDI out“, „Clock out“ und „Transport out“ auf USB. Pads senden nur Noten, wenn ein
  MIDI-Instrument gewählt ist. „Tracker VST“ steht nicht in der Liste, den Anschluss nutzt der VST-Mode.

## Stand 0.17.0

- **Song-Fenster wie in der Tracker CE** (VIEW > Song mode): links ein Raster mit einem Block je Spur und Pattern (weiß = belegt, grau =
  stumm), daneben die Pattern-Liste, rechts das Tempo, unten die acht Tasten. Geändert wird nur bei REC (Esc), wie am Gerät.
- Play Song startet am gewählten Eintrag. Während der Wiedergabe macht „Loop Pattern“ aus dem laufenden Pattern eine Schleife,
  „Continue Song“ spielt von dort weiter. „Play Pattern“ wiederholt nur den gewählten Eintrag.
- Tasten: Leertaste Song, Umschalt+Leertaste Pattern. Bei REC: Bild auf/ab ändert das Pattern (Umschalt: 10er-Schritte), Einfg
  fügt einen Eintrag hinzu (Umschalt: mit leerem Pattern), Entf löscht. Pfeil links geht ins Raster, Umschalt+Pfeile oder Ziehen wählt
  Blöcke, Strg+C, Strg+V und Strg+Z kopieren, fügen ein und nehmen zurück. Ein einzelner Block + Umschalt+Leertaste: nur diese Spur anhören.
- Der Fensterwechsel ändert eine laufende Wiedergabe nicht mehr. Das Pattern-Fenster zeigt beim Song das gerade gespielte Pattern.
- Läuft die DAW, zählt ihre Position: „Continue Song“ springt dann dorthin, wo die DAW steht. Ihr Tempo gilt, im Song-Fenster „Ext Tempo“.
- **VST: Bei REC trägt PTVST MIDI-Noten der DAW ins Pattern ein**, wie die EXE: gestoppt am Cursor, sonst an der gespielten Zeile. Das
  PTVST-Fenster muss offen sein und das Pattern zeigen.
- Nicht dabei: Namen der Patterns in der Liste.

## Stand 0.18.0

- **Pattern-Namen:** F9 oder EDIT > Name pattern, auch per Klick auf „Pattern 01“ oben. Höchstens 30 Zeichen, keine Umlaute
  (wie am Gerät). Enter übernimmt, Esc bricht ab, ein leerer Name löscht ihn. Im Song-Fenster gilt es für den gewählten Eintrag.
- Die Namen stehen in der Song-Liste und in der Titelzeile. Sie werden aus Tracker-Projekten gelesen, beim Speichern
  mitgeschrieben (`patterns/patternsMetadata`) und liegen auch im DAW-Projekt.
- **Pattern in den Song einfügen:** VIEW > Song mode, Esc (REC), Eintrag wählen, „Add Slot“ (Einfg), dann mit Bild auf/ab
  das Pattern wählen.

## Stand 0.19.0

- **F9 öffnet den Song-Modus.** Umbenannt wird jetzt per Doppelklick: auf das Pattern oben in der Titelzeile oder in der Song-Liste.
- **Klick auf einen Block schaltet die Spur an dieser Stelle im Song an oder aus**, ohne REC. Weiß = spielt, leer mit Rahmen = aus,
  leer ohne Rahmen = die Spur hat im Pattern keine Noten. Die Noten bleiben erhalten. Beim Abspielen wirkt es ab dem nächsten Schritt.
- Auch Add Slot, Delete Slot und die Wahl des Patterns gehen ohne REC. Nur was Noten ändert (Einfügen, Blöcke löschen, Undo), braucht Esc.
- Ziehen über Blöcke wählt sie weiterhin aus. Ein Pattern öffnen: Enter.
- Der Tracker kennt das Ausschalten je Song-Stelle nicht: Er spielt in gespeicherten Projekten alle Spuren. PTVST merkt es sich im
  DAW-Projekt und im Projektordner (`.ptvst-project`).

## Stand 0.20.0

- **Song-Modus: auch Blöcke ohne Noten lassen sich an- und ausschalten.** Hellgrau = an, aber noch ohne Noten; weiß = an mit Noten;
  leer mit Rahmen = aus. Kommen später Noten dazu, wird der Block von selbst weiß.
- **Freie Zeile unter der Song-Liste („+ 2“):** Ein Klick hängt das nächste Pattern an den Song an.
- **„>“ neben „Pattern 01“ (Strg+Bild ab) geht jetzt immer weiter**, bis 255, auch zu Patterns, die noch leer sind.
- Behoben: Ein leeres Pattern im Song spielte das gerade gezeigte Pattern. Jetzt bleibt es dort still.

## Stand 0.20.1

- Song-Modus: Die Titelzeile und der Knopf „< Pattern 3 >“ unten zeigen immer das Pattern des gewählten Eintrags. Die Pfeile oben, unten,
  Bild auf/ab und Strg+Bild auf/ab ändern alle diesen Eintrag. An- und ausgeschaltete Blöcke bleiben dabei stehen.
- F9 wählt den Eintrag, der das zuletzt bearbeitete Pattern enthält.

## Stand 0.21.0

- **Frage bei ungespeicherten Änderungen:** beim Schließen der EXE sowie bei New, Open und Reload (auch im VST). Ja speichert, Nein verwirft,
  Abbrechen lässt alles, wie es ist. Ohne Änderung kommt keine Frage. Beim Herunterfahren meldet Windows das offene Projekt.
- **Rückgängig im Song-Modus:** Strg+Z oder „Undo“ nimmt Einträge, Pattern-Wechsel und geschaltete Blöcke zurück, Strg+Y stellt sie wieder her.
  Bis zu 100 Schritte, ohne Esc. Mehrmals „>“ am selben Eintrag ist ein Schritt.
- Nicht im Undo: Tempo und Pattern-Namen.

## Stand 0.22.0 (22.12.2026)

- VIEW: "Song mode" (F9) steht direkt unter "Project Config" (F8).
- **Öffnen** zeigt jetzt Dateien: `project.mt` eines Tracker-Projekts, `.mod` oder `.it`. Vorher war es eine reine Ordnerauswahl ohne sichtbare Dateien.
- **Speichern und Export** melden Erfolg und Fehler (Statuszeile, Fenster, Log). Namen werden passend gemacht (höchstens 32 Zeichen, ä wird ae). Ein leerer Ordner als Ziel ist erlaubt. Nach einem Fehler fragt der Dialog erneut.
- Samples und Stems kommen immer in einen eigenen neuen Ordner ("<Projekt> samples", "<Projekt> stems", danach " 2" und so weiter). Noten ohne Sample bleiben im Stem still.
- **FILE > Import file...** und Ziehen auf das Fenster: MOD und IT werden ein neues Projekt, MTP kommt in das erste leere Pattern, PTI, MTI und WAV in den nächsten freien Instrumentenplatz.
- Grenzen beim Import: 8 Sample-Spuren; Arpeggio, Vibrato, Lautstärke-Slides und Sprünge fehlen; komprimierte IT-Samples fehlen; OctaMED (.med), XM und S3M werden nicht gelesen. Tempowechsel stehen als T-Effekt im Pattern, PTVST selbst spielt nur das Starttempo.
- Samples aus Modulen liegen in `%LOCALAPPDATA%\PTVST\samples`, bis das Projekt gespeichert wird.

## Stand 0.23.0 (22.12.2026)

- **Tempowechsel:** Der Effekt T wirkt jetzt auch in PTVST, wie auf dem Tracker: ab seinem Step, bis die Wiedergabe endet. T mit STP hält nach dem Step an. Der nächste Start beginnt wieder mit dem Projekttempo.
- Er gilt nur, wenn PTVST selbst den Takt vorgibt. In einer DAW oder mit MIDI-Clock bleibt deren Tempo maßgeblich.
- Ein von Hand geändertes Tempo gilt sofort, bis zum nächsten T. Die Titelleiste der EXE zeigt beim Spielen das laufende Tempo.
- Der Stem-Export rechnet die Tempowechsel mit.
- Der MOD/IT-Import schreibt T an jede Stelle, an der das Modul das Tempo setzt (Schritte von 2 BPM). Früher importierte Module dafür neu importieren.
- Ersetzt die Einschränkung "PTVST selbst spielt nur das Starttempo" aus 0.22.0.

## Stand 0.24.0 (22.12.2026)

- **Mixer:** Neue Projekte starten mit allen Spuren auf 80. Die Skala ist jetzt die des Trackers: 86 = 0 dB, 80 = -2,4 dB, 100 = +6 dB (vorher Prozent, 100 = 0 dB). Alte DAW-Stände und alte PTVST-Projekte werden umgerechnet und bleiben gleich laut.
- Lautstärke und Mute der Spuren 1-8 werden aus `project.mt` gelesen und dort gespeichert. Panorama, Solo und Mute der MIDI-Spuren stehen in `.ptvst-project`. Stems enthalten Lautstärke und Panorama des Mixers.
- **Master-Pegel** in der Titelzeile rechts neben Step: links oben, rechts unten, am Ende je ein Feld, das bei Übersteuerung zwei Sekunden rot bleibt.
- **Save, Save as, Export > Tracker project** fragen nach einer `.mt`-Datei. Aus `Song.mt` wird der Ordner `Song` mit `project.mt`, Patterns, Instrumenten und Samples, weil der Tracker sie so braucht. Fremde Projekte werden nicht überschrieben.
- **FILE > Import** ist ein Untermenü: Module, Pattern, Instrument, Sample, All files.

## Stand 0.24.1 (22.12.2026)

- **FILE:** Import steht jetzt unter dem Trennstrich, Export direkt darunter und ebenfalls als Untermenü: Project (MT), Samples (WAV), Stems (WAV).

## Stand 0.25.0 (22.12.2026)

- **Steps pro Pattern:** Das Feld "Length" in der Titelzeile ist einstellbar (EXE und VST): anklicken und tippen (1-128), mit gedrückter Maustaste hoch/runter ziehen (Umschalt = 8er-Schritte) oder Mausrad. Feste Werte unter TRACK > Steps per pattern. Gilt für alle 16 Spuren des Patterns. Beim Kürzen bleiben die Noten hinter dem Ende erhalten.
- **Neues Menü TRACK** mit **Song mixdown** (WAV, 44,1 kHz, 16 Bit, stereo): der ganze Song, wie PTVST ihn spielt, mit Mixer, Mute/Solo, Effekten, Tempowechseln und Ausklang. Ohne Song das gezeigte Pattern. Nicht enthalten: Effekte der Performance-Seite und MIDI-Spuren. Übersteuert der Song, sagt PTVST um wie viel dB.
- **FILE > Export > Instruments (PTI):** jedes Instrument als `.pti` in einem neuen Ordner "<Projekt> instruments".
- **EDIT > Preferences** öffnet ein Fenster mit den Seiten Display (Display zoom, Font size), Audio (nur EXE, bisher Menü AUDIO) und General (Tracker-Schalter, Log-Datei). Die Menüs PREFERENCES und AUDIO gibt es nicht mehr.
- **Display zoom** wie in BlissDaw: Automatic (Wert von Windows), 100, 125, 150, 175, 200 %. Er vergrößert alles, soweit die Titelzeile ins Fenster passt, und gilt für EXE und VST. PTVST.exe merkt sich jetzt auch die Schriftgröße.
- PTVST.exe ist bei Windows-Skalierung über 100 % jetzt scharf, vorher zog Windows das Bild groß.
- **Fehler behoben:** Stereo-Samples in `.pti` liegen beim Tracker als "erst alles links, dann alles rechts". PTVST las sie abwechselnd und spielte sie falsch.

## Stand 0.25.1 (23.12.2026)

- **MOD und IT leiser:** Samples aus Modulen kommen mit einem Drittel des Pegels herein. Die Mixer-Regler bleiben auf 80, die Pegelanzeige einer Spur geht damit bis höchstens 80 %, und vier Spuren zusammen übersteuern den Master nicht mehr. Schon gespeicherte Projekte ändern sich nicht; dafür das Modul neu importieren. XM liest PTVST weiterhin nicht.
- **Neues Projekt stoppt die Wiedergabe**, ebenso das Öffnen eines anderen Projekts oder Moduls. Der Cursor steht danach auf Step 1. "Reload project" spielt weiter. Läuft die DAW, bestimmt sie wie bisher.

## Stand 0.26.0 (23.12.2026)

- **Karte ohne VST-Mode:** HARDWARE > "Card as drive" geht jetzt auch allein. "VST mode" und "Card as drive" sind unabhängig: Wer den VST-Mode abwählt, behält das Laufwerk, und umgekehrt. Erst wenn beide aus sind, ist der Tracker wieder normal. Ist nur die Karte an, bewirken Tasten, Pads und Drehknopf in PTVST nichts. Es ist keine neue Firmware nötig; der Tracker zeigt dabei weiter "VST mode" auf seinem Display, und Power beendet beides.
- **Play am Tracker** startet und stoppt im VST-Mode die Wiedergabe, wie die Leertaste. Im Song-Fenster spielt Shift + Play nur das Pattern.
- **Schrittweite nach einer Note:** TRACK > Steps after a note (0 bis 16), auch mit Umschalt + Plus/Minus. Gilt für PC-Tastatur und MIDI-Noten bei gestoppter Wiedergabe. Die Statuszeile zeigt sie als "Add". Bleibt gespeichert (für alle Projekte). Am Ende des Patterns bleibt der Cursor stehen.

## Stand 0.26.1 (23.12.2026)

- **Tote Verbindung zum Tracker:** PTVST fragt den Tracker jetzt jede Sekunde nach seinem Zustand. Kommt keine Antwort, öffnet es den MIDI-Port neu (nach etwa 3 Sekunden). Ein Klick auf "VST mode" oder "Card as drive" geht dabei nicht verloren.
- **Power am Tracker bei offener Karte:** Aus dem VST-Mode heraus bleibt der Kartenmodus: Das Laufwerk verschwindet für einige Sekunden und kommt von selbst zurück. Noch einmal Power beendet auch die Karte. Nicht drücken, solange der PC auf die Karte schreibt.

## Stand 0.27.0 (23.12.2026)

- **Fenster mit den Tasten des Trackers umschalten (VST-Mode):** Song, Sample Playback, Sample Editor, Sample Recorder, Performance, Master (öffnet den Mixer) und Config. Params blättert durch Parameters, Effects und Envelopes.
- **Die acht Tasten unter dem Display:** Mixer: Mute, mit Shift Solo, gehalten + Drehknopf = Lautstärke. Performance: Spur an/aus, mit Shift Mute; nochmal Performance = Spuren 9-16. Recorder: 1 = Aufnahme/Stopp, 2 = Speichern; auch Rec startet und stoppt. Envelopes und Config: wählt die Spalte.
- **Pads in Performance:** wie am Tracker, Spalte = Effekt, Reihe = Wert (oberste Reihe = aus). Der Drehknopf ändert danach diesen Wert.
- **Frage beim Beenden (PTVST.exe):** Ist der Tracker noch im VST- oder Kartenmodus, fragt PTVST, ob er zurück in den normalen Modus soll. Ja gibt auch die Karte sauber frei. Ist darauf noch etwas offen, bleibt PTVST offen und sagt es. In der DAW kommt keine Frage.

## Stand 0.28.0 (23.12.2026)

Die restlichen Tasten des Trackers sind im VST-Mode belegt wie in der CE:

- **Note, Instr, Fx1, Fx2 (Pattern):** wählen die Spalte. Instr gehalten + Pad, Pfeil oder Drehknopf wählt das Instrument (auch in den anderen Fenstern), mit REC bekommt es auch der Step. Fx gehalten + Pad, Pfeil oder Drehknopf wählt den Effekt.
- **Drehknopf mit REC** ändert den Wert unter dem Cursor, mit Shift bei Noten eine Oktave. Ohne REC bewegt er wie bisher den Cursor.
- **Copy** kopiert, **Shift + Copy** fügt ein. Mit gehaltener Note-, Instr- oder Fx-Taste nur diese Spalte, mit gehaltener Pattern-Taste das ganze Pattern. Auch in Song, Performance (Effekt) und Sample Loader (Instrument).
- **Shift + Pfeile** wählen einen Block aus (vorher: 16 Steps bzw. nächste Spur). Pattern gehalten + hoch/runter wechselt das Pattern.
- **Insert** fügt einen leeren Step ein, **Shift + Insert** springt an den Anfang. Im Sample Loader öffnet oder lädt Insert, in Sample Playback setzt es einen Slice.
- **Delete** löscht, was die Spalte zeigt (in der Notenspalte den ganzen Step), **Shift + Delete** nimmt den Step darüber heraus. In Parameters, Effects, Envelopes, Sample Editor und Playback stellt es den Standardwert ein (bei Slices: Slice löschen), im Mixer mit gehaltener Spurtaste Lautstärke 80.
- **File** öffnet das Menü FILE: Pfeile oder Drehknopf wählen, Insert oder die erste Taste unter dem Display bestätigt, Delete oder File schließt.
- Kopieren, Einfügen und Löschen im Pattern gehen wie am Tracker nur mit REC. Strg + Z macht Änderungen im Pattern rückgängig.
- Anders als am Tracker: Delete im Sample Loader löscht kein Instrument, denn beim Speichern müssten dafür Dateien des Projekts verschwinden. Beim Einfügen einer einzelnen Spalte bleibt der Rest des Steps stehen. Die Ansicht für Volume/Micromove (zweimal Note) gibt es noch nicht.

## Stand 0.29.0 (23.12.2026)

- **Pads spielen Noten (VST-Mode):** in allen Fenstern außer Performance, mit dem gewählten Instrument. Unten links ist der tiefste Ton (C3), jede Reihe eine Oktave höher. Tonleiter, Grundton und Anordnung kommen aus dem Projekt, so wie sie am Tracker eingestellt sind. Bei Beat Slice spielt jedes Pad einen Slice.
- **Noten eingeben (REC, gestoppt):** Das Pad schreibt die Note, der Cursor geht um die Schrittweite weiter. Steht dort schon eine Note, bleibt ihr Instrument. In der Instrument-Spalte wählt das Pad das Instrument, in den Fx-Spalten den Wert.
- **Akkord eingeben:** mit Shift + rechts mehrere Spuren auf einem Step auswählen, dann mehrere Pads halten. Der Cursor geht weiter, wenn alle losgelassen sind.
- **Aufnehmen im Lauf (REC + Play, Notenspalte):** Die Note kommt auf den nächstgelegenen Step ab der gewählten Spur, beim Loslassen schreibt PTVST OFF. Mehrere Pads verteilen sich auf die nächsten Spuren. Belegte Steps bleiben stehen, dann nimmt PTVST die nächste freie Spur.
- **Fehler behoben:** Neue Projekte von PTVST hatten eine falsche Pad-Anordnung gespeichert, am Tracker lagen die Noten dadurch falsch auf den Pads. Einmal öffnen und speichern repariert es.

## Stand 0.30.0 (23.12.2026)

- **Tonleiter für die Pads einstellen:** VIEW > Project Config (F8), Gruppe Project: `Notes scale` (39 Tonleitern wie am Tracker), `Root note` (Grundton) und `Notes layout` (um wie viele Töne die nächste Pad-Reihe höher liegt, 12 = eine Oktave bei Chromatic). Gilt sofort und wird im Projekt gespeichert, der Tracker übernimmt es.
- **Stumme PTI-Instrumente behoben:** Bei vielen Beat-Slice-Dateien steht im Kopf eine etwas zu große Länge. PTVST lud dann das Instrument ohne Klang. Jetzt liest es solche Dateien wie der Tracker.
- **PC-Tastatur bei Beat Slice:** In Oktave 4 spielt die Taste Z (auf deutschen Tastaturen Y) den ersten Slice, die nächsten Tasten die folgenden. Vorher traf sie nur den letzten.
- Hat eine Datei keinen lesbaren Klang, meldet PTVST das beim Laden.

## Stand 0.31.0 (23.12.2026)

- **Sample Editor:** Pads und PC-Tastatur spielen den gewählten Bereich (Start bis End) in der Tonhöhe der Taste, egal welcher Play Mode eingestellt ist. Wie am Tracker ohne Filter, Hüllkurven und Effekte des Instruments.
- **Beat Slice von Hand gespielt:** Der Ton beginnt am Slice der Taste und läuft bis zum Ende des Samples weiter, solange du hältst. In Sample Playback wird der gespielte Slice zugleich ausgewählt.
- **Marker:** In Sample Editor und Sample Playback läuft eine Linie (seit 0.31.1 rot) an der Stelle mit, die gerade klingt (bei mehreren Tasten die zuletzt gedrückte, nicht bei Wavetable).
- Noten im Pattern und MIDI aus der DAW enden weiter am nächsten Slice, außer `Play Thru` ist an (Sample Playback, `More`).

## Stand 0.31.1 (23.12.2026)

- **MIDI-Keyboard im Sample Editor:** spielt jetzt wie Pads und PC-Tastatur ab `Start` bis zum Loslassen (höchstens bis `End`), die Taste bestimmt die Tonhöhe. Vorher kamen dort Slices, meist nur der letzte.
- Bei gestoppter Wiedergabe gilt ein MIDI-Keyboard auch sonst als von Hand gespielt: Beat Slices laufen weiter, solange die Taste gehalten wird. Slice 1 liegt auf MIDI-Note 36. Läuft die Wiedergabe, enden MIDI-Noten wie bisher am nächsten Slice.
- **Farben wie am Tracker:** Start, End und Loop-Punkte sind weiß, die Abspielposition ist rot. Slices bleiben gelb, der gewählte rot.

## Stand 0.31.2 (23.12.2026)

- **Fehler in `PTVST.exe` behoben:** Im Sample Editor spielte jede Taste den letzten Slice. Die Änderungen aus 0.31.0 und 0.31.1 (ab `Start` in der Tonhöhe der Taste, Beat Slice läuft beim Halten weiter) wirkten nur im Plugin, jetzt auch in der EXE.
- **Auch nur in der EXE:** Pads, die bei laufender Wiedergabe im Aufnahmemodus gespielt werden, werden jetzt ins Pattern geschrieben.

## Stand 0.32.0 (23.12.2026)

- **Samples spielen eine Oktave tiefer, wie am Tracker:** Ein Sample klingt bei C5 so, wie es aufgenommen ist (vorher bei C4). Gilt für alle Fenster, das Pattern, MIDI und den Export der Spuren als WAV. Notennamen und Projektdateien bleiben gleich.
- **Beat Slices** laufen in Originaltempo statt doppelt so schnell.
- **Wavetable** ist unverändert (A4 = 440 Hz, wie am Tracker).
- **`Preview` in Sample Playback** spielt das Sample wie aufgenommen, also gleich hoch wie bisher.
- **Songs, die in PTVST nach Gehör entstanden sind,** klingen hier jetzt eine Oktave tiefer. Am Tracker klingen sie wie bisher.
- **MOD- und IT-Import:** Neue Importe schreiben die Noten eine Oktave höher und klingen deshalb gleich hoch wie bisher. Vorher importierte Songs bitte neu importieren.

## Stand 0.33.0 (23.12.2026)

- **Alt halten = Instrumente, AltGr halten = Effekte:** wie die gehaltenen Tasten Instr und Fx1/Fx2 am Tracker. Eine Liste geht auf, Hoch/Runter geht einen Eintrag weiter, Links/Rechts zwölf. Beim Loslassen wird der Eintrag übernommen.
- **AltGr** (nur im Pattern) nimmt Fx 1, oder Fx 2, wenn der Cursor schon dort steht. Mit `1` und `2` wechselt die Liste die Spalte. `- - None` löscht den Effekt.
- **Alt** geht in allen Fenstern. Auf den Spuren ab 9 zeigt die Liste die 16 MIDI-Kanäle.
- Ins Pattern geschrieben wird nur mit REC, auch in alle markierten Steps. Ohne REC wird nur gewählt. Ein Instrument auf einem leeren Step setzt dort C5, wie am Tracker.
- Mausrad und Klick wählen auch. `Esc` bricht ab. Kurzes Antippen und Alt+Tab ändern nichts.

## Stand 0.33.1 (23.12.2026)

- Die Listen von Alt und AltGr zeigen unten keine Hinweistexte mehr.

## Stand 0.34.0 (23.12.2026)

- **Fill** wie am Tracker: im Pattern mit REC `Strg+F`, EDIT > Fill... oder am Tracker die vierte Taste unter dem Bildschirm. Füllt die Markierung, ohne Markierung die ganze Spur.
  - Where?: Note, No Note, Fx, No Fx, Random (Prozent), Each (jeder n-te Step), Euclidean (Anzahl gleichmäßig verteilt). Fill Type: Constant, From-To, Random. Bei Noten dazu die Tonleiter, bei Fx der Effekt.
  - Links/Rechts Spalte, Hoch/Runter Wert, `1`-`4` Noten/Instrumente/Fx 1/Fx 2, `Enter` füllt, `Esc` bricht ab. Maus und Mausrad gehen auch. Ein Fill ist ein Undo-Schritt.
- **Step** oben neben Length: so viele Schritte geht der Cursor nach einer Note weiter (0-16). Klicken und tippen, ziehen, Mausrad oder Umschalt und `+`/`-`.
- **Am Tracker** im Pattern: Taste 1, 2 oder 3 unter dem Bildschirm halten und drehen ändert Pattern, Length oder Step.
- Die Statusleiste zeigt nur noch den Zustand des Trackers und Meldungen. Oktave und Instrument stehen oben. Die Position heißt oben jetzt `Row`.

## Stand 0.35.0 (23.12.2026)

- **Fill auch für Micro-move und Volume:** Tasten `5` und `6` im Fill-Fenster oder die Reiter anklicken. Werte 0 bis 100. "Fx" und "No Fx" bei Where? heißt dort: Step hat schon einen Wert oder noch keinen.
- **Fill geht ohne REC**, `Strg+Z` auch.
- **Ansicht Micro-move und Volume:** `Strg+M`, VIEW > Micro-move and Volume, oder am Tracker `Note` noch einmal drücken, wenn der Cursor schon in der Notenspalte steht. Die beiden Fx-Spalten zeigen dann `m` und `V`. Mit REC ändern Rad, Pads und Delete am Tracker diese Werte.
- **Micro-move ist jetzt zu hören**, auch als Effekt `m`: die Note kommt später, bis fast einen ganzen Step. Gilt auch für MIDI, Song-Mixdown und Stems.
- **Volume pro Step wie am Tracker:** ersetzt die Lautstärke des Instruments und gilt bis zur nächsten Note, auch auf Steps ohne Note. Vorher wurde es dazugerechnet und galt nur einen Step.

## Stand 0.36.0 (23.12.2026)

- **Micro-move und Volume mit der PC-Tastatur:** Ansicht mit `Strg+M`, REC an, Cursor in die Spalte `m` oder `V`. Zahl tippen (0-100, auch Nummernblock), `Enter` geht weiter (um Step, mindestens einen). `+`/`-` ändert um 1. `Entf` löscht und geht weiter, die Rücktaste löscht nur. Alles gilt auch für eine Markierung.
- **Fill** steht jetzt ganz oben im Menü VIEW statt in EDIT und geht von jedem Fenster aus. `Strg+F` geht weiter im Pattern.
- Im Menü TRACK ist die Erklärung unten weg.

## Stand 0.37.0 (23.12.2026)

- **Werte der Effekte mit der PC-Tastatur:** mit REC in der Spalte Fx 1 oder Fx 2 tippen, was der Step zeigen soll, z. B. `120` bei Tempo oder `-20` bei Panning. `Enter`, `+`/`-`, `Entf` und Rücktaste wie bei Micro-move und Volume.
- Brüche ohne Strich: `13` ist 1/3. Hüllkurven (`w`, `y`) und MIDI Chord nehmen auch `A` bis `F`. Ein Roll behält beim Tippen seine Art. Sonderwerte ohne Zahl (z. B. Chance GL oder 1:2) gehen mit `+`/`-`.
- Ein Step ohne Effekt bekommt den zuletzt benutzten. In einer Markierung ändern sich nur Steps, die schon einen Effekt haben.
- `Entf` mit Markierung löscht in den Spalten Fx 1 und Fx 2 nur noch diese Spalte und braucht REC, wie am Tracker. In den Spalten Note und Instrument löscht es weiter ganze Steps.

## Stand 0.37.1 (24.12.2026)

- **VST: Pfeiltasten gehen direkt nach dem Einfügen**, auch wenn die DAW eigene Bedienelemente um PTVST legt (z. B. Studio One). PTVST holt sich den Tastaturfokus in der ersten Sekunde nach dem Öffnen und wenn die DAW ihn meldet, danach nicht mehr. Textfelder der DAW behalten ihre Tasten. Nach einem Klick außerhalb: einmal in PTVST klicken.
- Die Leertaste steuert dann ebenfalls PTVST, nicht die DAW.
