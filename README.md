# pkgSnag

Downloads files from the internet straight onto a PS5. pkgSnag is a payload: load
it, then open it from its home screen icon (it opens in the console's browser)
or from a phone or PC at `http://<PS5 address>:8892`.

![pkgSnag's Download screen](screenshots/01-download.png)

## The screens

The menu on the left switches between four screens.

### Download

![Download](screenshots/01-download.png)

Paste or type a file's link (or several, one per line) and press **Download**.
**Save as** is optional: it names the file yourself instead of using the name
the server gives. **Open in Browser** opens the link in the console's web
browser instead, for sites that want a captcha ticked or a page loaded first
(see [Sites with a captcha](#sites-with-a-captcha)); pkgSnag catches the
download link there. Under the box is where files are saved and how much space
is free, with **Change** to pick another folder. **Recent Links** lists the
last few links for quick reuse.

### Current Download

![Current Download](screenshots/02-current-download.png)

The file that's downloading, with its progress, speed and time left, and
**Pause**, **Resume** and **Stop**. Links added while something is downloading
wait in **Up Next**, in order; **Go Next** moves one to the front, and each can
be removed. With nothing downloading, **Download a File** goes back to the
Download screen.

### History

![History](screenshots/03-history.png)

Every link you've entered, newest first, with how its downloads went underneath:
saved, failed, stopped or skipped, with size, speed, folder and any error. A
page opened with Open in Browser lists the files caught from it. Each link has
**Download Again** or **Try Again** (or **Use Link** for a page), **Edit** to
put it back in the link box, and **Remove** (the link and its entries); each
saved file has **Delete File**. **All**, **Saved** and **Failed or Stopped**
filter the list. **Clear History** empties it; removing or clearing never
deletes downloaded files.

### Settings

![Settings](screenshots/04-settings.png)

- **Downloads:** where files are saved (pkgSnag's folder on internal storage,
  or a USB or extended drive when one is plugged in) with the free space there,
  what to do when a file with the same name is already there (keep both by
  adding a number, replace it, or skip the download), and how many times to try
  again after a dropped connection.
- **Notifications:** a console notification when a file is saved or a download
  fails.
- **History:** whether to remember the links you enter.
- **Home Screen:** the pkgSnag icon on the PS5 home screen.
- **About:** the version, the address to open pkgSnag from a phone or PC, and
  **Stop pkgSnag**, which ends the payload (waiting downloads carry on the next
  time it starts).

## How downloads behave

- Files are written as `name.part` and renamed when they're complete, so a
  finished name always means a complete file.
- The file name comes from the server (`Content-Disposition`) when it gives
  one, otherwise from the link. Your own name in **Save as** takes priority.
- A dropped connection is retried, and the retry carries on from where it
  stopped when the server supports that. A pause works the same way.
- The queue is saved. Downloads that were waiting or half done carry on the
  next time pkgSnag starts.
- pkgSnag checks for free space first when the server says how big the file is.
- A link that leads to a web page instead of a file is reported as such,
  rather than saving the page.

## Sites with a captcha

Some file sites only give out the real link after you tick a captcha, and the
PS5's browser can't save files itself. For those, paste the site's page link
and press **Open in Browser**. Solve the captcha in the browser; pkgSnag watches
the browser's memory (it only reads it) for the reply that carries the link,
`{"link":"https://..."}` (ViKiNG FiLE) or `{"ok":true,"url":"https://..."}`
(AkiraBox), and downloads it.

Gofile (`gofile.io/d/...`) works the same way without a captcha: the page
gets its file links as soon as it loads. Gofile's file servers only give a
file to a request carrying the visitor's `accountToken` cookie, so pkgSnag
also finds that token in the browser's memory, checks it on the file, and
sends it with the download. Every file of a Gofile folder is downloaded.
A Gofile file link (`store-….gofile.io/download/…`) only works with that
token, which is why History lists Gofile files under their `gofile.io/d/`
page: **Use Link** on the page gets them again. You don't need to press the site's
Download button: once pkgSnag has the link, the browser switches to pkgSnag's
Current Download page by itself. The watch stops after 10 minutes or with **Stop Watching**.
Because a site may send the same link again, pkgSnag counts the copies of each
link in memory and takes the one whose count goes up when the site replies.

FileDitch can't be done this way: its check needs WebAssembly, which the
PS5's browser doesn't have. Start the download on a computer or phone, copy
the link from the browser's downloads list, and paste it into pkgSnag.

If nothing happens, `http://<PS5 address>:8892/api/grablog` shows what the
watch saw.

## 1fichier

1fichier links (`1fichier.com/?...`) are downloaded with **Download**, no
browser needed. Like the site itself, pkgSnag waits out the free-download
countdown (60 s), and any wait of some minutes 1fichier asks for between
free downloads; Current Download shows the time left. Free downloads from
1fichier are slow, which pkgSnag can't change.

## Files on the console

| Path | What |
| --- | --- |
| `/data/snag/downloads` | Default download folder (change it in Settings) |
| `/data/snag/settings.json` | Settings |
| `/data/snag/links.json` | History: the links |
| `/data/snag/downloads.json` | History: how each download went |
| `/data/snag/queue.json` | Downloads waiting or in progress |
| `/data/snag/grab.log` | What the last link watch did |
| `/user/app/SNAG00001` | The home screen icon |

## Building

```sh
export LLVM_CONFIG=/opt/homebrew/opt/llvm@18/bin/llvm-config
export PS5_PAYLOAD_SDK=$HOME/ps5-payload-sdk
make            # pkgSnag.elf
make dist       # also dist/pkgSnag-<version>.elf
make host       # pkgSnag_host: runs on a Mac/PC, keeps its files in ./test-data
```

## Versions

The version is in the `VERSION` file. It shows on the page title and header,
in Settings, and in the notification when pkgSnag starts. To release a new
version, change `VERSION`, add a section to `CHANGELOG.md`, and run
`make dist`.

## Icon

`assets/icon.png` is the home screen icon and the page's logo (512×512 PNG).
Replace it with your own and rebuild. `assets/icon-source.html` is the drawing
the current one was made from.
