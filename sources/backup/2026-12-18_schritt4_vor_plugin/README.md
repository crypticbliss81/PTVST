# PTVST

Der Pattern-Editor des Trackers als VST3-Plugin für BlissDaw und andere DAWs, mit allen Spuren nebeneinander.
Kostenlos. Nicht von Polyend.

## Starten
- Das Plugin ist der Ordner `C:\PTVST\PTVST.vst3`. Installiert ist eine Kopie in
  `C:\Program Files\Common Files\VST3\PTVST.vst3`, dort findet BlissDaw es.
- Nach einem neuen Build die Kopie erneuern (DAW vorher schließen, Windows fragt nach Adminrechten):
  `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\install_windows.ps1`
- Log: `%LOCALAPPDATA%\PTVST\ptvst.log` (vorheriger Lauf: `ptvst.log.old`). Lädt eine DAW das Plugin
  direkt aus `C:\PTVST`, liegt das Log in `C:\PTVST`.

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

## English
PTVST shows the Tracker pattern editor with all tracks side by side as a VST3 plugin.

New in 0.2.0: opens a Tracker project folder (Open button or Ctrl+O) read-only: all patterns, song order, track names and instrument names, with the same old-version conversions as the Tracker CE. Steps show the Tracker's own FX labels and instrument numbers. Ctrl+PgUp/PgDn or the < > buttons switch patterns. The whole project is stored in the DAW project.

0.1.0: first plugin: VST3 bundle, resizable editor with all 16 tracks, host transport with a moving playhead, silent stereo output, MIDI in/out buses, state saved in the DAW project. Esc toggles record mode (red frame), keys work without clicking into the window first.
