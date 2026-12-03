# Changelog

## 1.7.1

- The name is **pkgSnag** (1.7.0 called it pskSnag by mistake): on the
  page, in notifications, on the home screen icon, and in the payload
  file's name (pkgSnag-<version>.elf).

## 1.7.0

- Snag is now called **pskSnag**: on the page, in notifications, on the
  home screen icon, and in the payload file's name (pskSnag-<version>.elf).
  Settings, History and waiting downloads carry over (still in
  `/data/snag`), and folders on USB drives keep their name.

## 1.6.0

- History and Download History are one tab: **History**. Each link shows
  how its downloads went underneath (saved, failed, stopped, with size,
  speed, folder and errors), with **Delete File**, and the Saved / Failed or
  Stopped filters. A page opened with Open in Browser lists the files
  caught from it, instead of each file link getting its own entry.
- **Remove** on a link takes its download entries with it; **Clear
  History** clears both. Files are always kept.
- Old links to the Download History tab open History.

## 1.5.3

- New icon (on the home screen and the page). An icon already on the home
  screen is replaced when Snag starts.
- The build notices a new `assets/icon.png` even when the copied file kept
  an older date.

## 1.5.2

- Fixed: Stop on a running download needed two very quick presses. The
  progress refresh redrew the card and put back a plain Stop button, so the
  second press started over. "Stop?" now stays through the refresh (for 4
  seconds), and so do Remove, Delete and the other buttons that ask twice.

## 1.5.1

- Fixed: 1fichier links with something after the file's code
  (`1fichier.com/?abc123&af=...`) failed with "1fichier's page didn't have a
  download button", because 1fichier shows its home page for those. Snag
  now opens the page with the file's code alone.

## 1.5.0

- 1fichier (1fichier.com/?...): paste the link and press **Download**. Snag
  opens the page, waits out 1fichier's free-download countdown (60 s),
  presses its button the way the page does, and downloads the file's link
  it gets back. When 1fichier asks for a wait of some minutes between free
  downloads, Snag waits it out and carries on. If the file's link stops
  working partway (after a pause or a dropped connection), Snag gets a new
  one from the page. A file with a password can't be downloaded.

## 1.4.2

- FileDitch links are downloaded like any other link again (1.4.1 opened
  them in the browser, but FileDitch's visitor check needs WebAssembly,
  which the PS5's browser doesn't have). The link a computer's browser gets
  once it has passed the check downloads fine in Snag. A FileDitch link that
  only leads to the check now says so and explains how to get that link.

## 1.4.1

- FileDitch links (fileditchfiles.st/.../name.mp4): **Open in Browser**
  opens them in the console's browser instead of downloading them straight
  away. Their links end in the file's name but lead to a page that checks
  the visitor first, which only a browser passes. They get **Use Link** in
  the lists.
- A link that turns out to be a web page now also suggests Open in Browser.

## 1.4.0

- Gofile (gofile.io/d/...): Open in Browser downloads the files of a Gofile
  link. There's no captcha: as soon as the page loads in the console's
  browser, Snag takes its file links, finds the browser's Gofile visitor
  token (Gofile's servers only give files to their own visitors), checks it
  on the file, and downloads every file of the folder with it. Gofile page
  links get **Use Link** in the lists.
- Open in Browser now opens the page only after the watch has had its first
  look at the browser, so a link a site sends straight away isn't missed.

## 1.3.0

- AkiraBox (akirabox.to/<id>/file): Open in Browser catches its download
  link too. AkiraBox asks visitors for a Cloudflare check that often passes
  by itself; its reply carries the link as {"ok":true,"url":"..."}.
  AkiraBox page links get **Use Link** in the lists.
- The watch log also notes other "url" links that turn up, to help add
  sites whose replies look different.

## 1.2.9

- Faster downloads from far-away servers: each connection asks for a large
  receive buffer (up to 16 MB, as much as the system allows). With the
  small default, a server 200 ms away was limited to about 600 KB/s.
- `/api/diag` shows the receive buffer the console gave.

## 1.2.8

- Fixed: the link watch missed the link when the site handed out the same
  link as on an earlier visit (ViKiNG FiLE does this for the same file), so
  nothing downloaded and the browser didn't go back to Snag. Snag now counts
  the copies of each link in the browser's memory and takes the one whose
  count goes up when the site replies.
- The watch only reads the browser's own processes (SceNKWebProcess and
  SceNKNetworkProcess), so each look is quicker.

## 1.2.7

- Stop and Pause take effect at once, even when the server has stalled
  (before, Stop could sit on "Stopping" for up to 30 seconds and hold up the
  queue). The next download in the queue starts straight away.
- **Remove** on the card of a download that ended clears it from Current
  Download.

## 1.2.6

- Fixed: the file link Snag catches from ViKiNG FiLE (…/d/…/name.bin) was
  treated as a page, so Use Link opened it in the browser, which shows a
  blank page for a file. Only the site's /f/ pages count as pages now, and a
  link ending in a file name is always downloaded, even from Open in
  Browser.

## 1.2.5

- `/api/diag` lists the programs running on the console and the last
  requests to open the browser with the console's answers, to work out why
  the browser sometimes opens blank.

## 1.2.4

- Fixed: in the window the home screen icon opens, Open in Browser did
  nothing (1.2.3). On the console the page now goes to the link itself, and
  if that window can't leave Snag, Snag opens the console's browser instead
  after 2 seconds.

## 1.2.3

- Fixed: Open in Browser on the console gave a blank white page. When Snag's
  page is in the console's browser it now goes to the link in that same
  window, instead of asking the system to open the browser again.

## 1.2.2

- After Snag catches a download link, the browser goes back to Snag's
  Current Download page by itself, replacing the file site.

## 1.2.1

- Links to site pages (ones opened with Open in Browser, and ViKiNG FiLE
  links) show **Use Link** in History, Recent Links and Download History. It
  fills in the link box on the Download tab, ready for Open in Browser,
  instead of trying to download the page.

## 1.2.0

- **Open in Browser** now catches the download link from sites that make you
  solve a captcha first (like ViKiNG FiLE). Solve it in the console's
  browser; Snag spots the link the site sends back and downloads it. It only
  reads the browser's memory, and gives up after 10 minutes.
- What the watch did is logged at `/data/snag/grab.log`, also shown at
  `http://<PS5 address>:8892/api/grablog`.

## 1.1.0

- **Open in Browser** on the Download tab opens the link in the console's own
  web browser, even when Snag is being used from a phone or PC.

## 1.0.0

First version.

- Download, Current Download, History, Download History and Settings tabs, in
  the same look as Payload Watcher, usable with a controller, a phone or a PC.
- HTTP and HTTPS downloads with redirects, server-given file names, pause,
  resume, stop, and automatic retries that carry on from where they stopped.
- A queue: links added while something downloads wait their turn, and can be
  reordered or removed. The queue survives a restart of Snag.
- Choice of download folder, including USB and extended storage.
- Home screen icon that opens Snag in the console's browser.
