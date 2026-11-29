# WD monitoring for OBS Studio (formerly Recording Renamer)

After you stop a recording, a small window asks for a name and puts it in front of the file name:

```
 - PS4 - 19.11.2026 19-48-55.mp4  ->  Johnny hack - PS4 - 19.11.2026 19-48-55.mp4
```

- Watch Dogs monitor: "Disconnect session" dock button (and Stream Deck request `disconnect`) - wd_monitor.py briefly turns off the PS4 port on the TP-Link switch to drop the online session.
- Watch Dogs monitor: can start recording when someone invades you and stop it when the invasion ends (dock checkboxes "Auto rec start (invaded)" / "Auto rec stop (invaded)").
- Watch Dogs monitor: fills in the detected name (e.g. "drsimbl invader") from wd_monitor.py; saves it when the countdown ends unless you change it.
- Remembers names: typing shows a dropdown of matching names saved before (stored in names.txt).
- Red undo arrow = remove the last word (press again for the next one).
- Delete = move the clip to the Recycle Bin (asks first).
- Enter = save, Esc / Skip / timeout = keep the original name. Typing pauses the countdown.
- **WD script** dock with a checkbox to turn it on or off.
- **Tools → WD script settings**: on/off, timeout (or no timeout), test on last recording.
- Uses OBS's own Qt interface, so it follows the OBS theme.

Built for Windows x64, OBS 31 or newer. Builds run on GitHub Actions on every push.
