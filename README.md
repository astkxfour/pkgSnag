# pskSnag

Downloads files from the internet straight onto a PS5. pskSnag is a payload: load
it, then open it from its home screen icon (it opens in the console's browser)
or from a phone or PC at `http://<PS5 address>:8892`.

## The menu

| Tab | What it's for |
| --- | --- |
| **Download** | Enter a link (or several, one per line) and an optional name to save the file as. **Open in Browser** opens the link in the console's web browser instead. The last few links are listed below the box for quick reuse. |
| **Current Download** | Progress, speed and time left for the file that is downloading, with Pause, Resume and Stop. Links added while something is downloading wait in **Up Next**; **Go Next** moves one to the front. |
| **History** | Every link you've entered, newest first, with how its downloads went underneath: saved, failed, stopped or skipped, with size, speed, folder and any error. A page opened with Open in Browser lists the files caught from it. **Download Again** / **Try Again** (or **Use Link** for a page), **Edit**, **Delete File**, and **Remove** (the link and its entries; files are kept). Filter by Saved or Failed or Stopped. **Clear History** keeps the files. |
| **Settings** | Download folder (internal storage, or a USB or extended drive when one is plugged in), what to do when a file with the same name exists, how many times to retry after a dropped connection, notifications, whether to remember links, the home screen icon, and Stop pskSnag. |

## How downloads behave

- Files are written as `name.part` and renamed when they're complete, so a
  finished name always means a complete file.
- The file name comes from the server (`Content-Disposition`) when it gives
  one, otherwise from the link. Your own name in **Save as** takes priority.
- A dropped connection is retried, and the retry carries on from where it
  stopped when the server supports that. A pause works the same way.
- The queue is saved. Downloads that were waiting or half done carry on the
  next time pskSnag starts.
- pskSnag checks for free space first when the server says how big the file is.
- A link that leads to a web page instead of a file is reported as such,
  rather than saving the page.

## Sites with a captcha

Some file sites only give out the real link after you tick a captcha, and the
PS5's browser can't save files itself. For those, paste the site's page link
and press **Open in Browser**. Solve the captcha in the browser; pskSnag watches
the browser's memory (it only reads it) for the reply that carries the link,
`{"link":"https://..."}` (ViKiNG FiLE) or `{"ok":true,"url":"https://..."}`
(AkiraBox), and downloads it.

Gofile (`gofile.io/d/...`) works the same way without a captcha: the page
gets its file links as soon as it loads. Gofile's file servers only give a
file to a request carrying the visitor's `accountToken` cookie, so pskSnag
also finds that token in the browser's memory, checks it on the file, and
sends it with the download. Every file of a Gofile folder is downloaded.
A Gofile file link (`store-….gofile.io/download/…`) only works with that
token, which is why History lists Gofile files under their `gofile.io/d/`
page: **Use Link** on the page gets them again. You don't need to press the site's
Download button: once pskSnag has the link, the browser switches to pskSnag's
Current Download page by itself. The watch stops after 10 minutes or with **Stop Watching**.
Because a site may send the same link again, pskSnag counts the copies of each
link in memory and takes the one whose count goes up when the site replies.

FileDitch can't be done this way: its check needs WebAssembly, which the
PS5's browser doesn't have. Start the download on a computer or phone, copy
the link from the browser's downloads list, and paste it into pskSnag.

If nothing happens, `http://<PS5 address>:8892/api/grablog` shows what the
watch saw.

## 1fichier

1fichier links (`1fichier.com/?...`) are downloaded with **Download**, no
browser needed. Like the site itself, pskSnag waits out the free-download
countdown (60 s), and any wait of some minutes 1fichier asks for between
free downloads; Current Download shows the time left. Free downloads from
1fichier are slow, which pskSnag can't change.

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
make            # pskSnag.elf
make dist       # also dist/pskSnag-<version>.elf
make host       # pskSnag_host: runs on a Mac/PC, keeps its files in ./test-data
```

## Versions

The version is in the `VERSION` file. It shows on the page title and header,
in Settings, and in the notification when pskSnag starts. To release a new
version, change `VERSION`, add a section to `CHANGELOG.md`, and run
`make dist`.

## Icon

`assets/icon.png` is the home screen icon and the page's logo (512×512 PNG).
Replace it with your own and rebuild. `assets/icon-source.html` is the drawing
the current one was made from.
