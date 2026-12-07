<img src="assets/icon-256.png" width="96" alt="Saerch icon">

# Saerch


A native Windows launcher that looks and works like macOS Spotlight, with a Windows 11 Mica finish. It is one small `.exe` (about 1 MB), and it doesn't depend on Windhawk. With [Everything](https://www.voidtools.com/) running it finds any file on your PC instantly.

## Why it's fast

- **The bar opens instantly.** The window and its graphics are created once at startup and kept hidden. The hotkey only shows the window.
- **Typing doesn't lag.** Apps and files are indexed on background threads and searched in memory. Only the rows on screen are drawn.
- **Nothing slow runs while you type.** Icons, the file index, exchange rates and online answers all load in the background; online answers wait until you pause.
- **Opening something never freezes the bar.** The bar hides first, then the app or file opens.

## Using it

Download **`Saerch-Setup.exe`** from the [latest release](https://github.com/Amith-John/Saerch/releases/latest) and run it. It installs for your account only (no admin prompt), adds Saerch to the Start menu, can start it with Windows, and can install Everything for you. Uninstall it from **Settings → Apps** like any other app. Prefer no installer? Download `Saerch.zip`, unzip it anywhere and run `Saerch.exe`.

Windows SmartScreen may warn because the app isn't code-signed: choose **More info → Run anyway**, or build it yourself (see Building). Saerch sits in the tray. Press **Alt+Space** to open it, or tap **Left Ctrl** twice (both can be changed in Settings; a key written twice, like `Ctrl+Ctrl`, is a double-tap shortcut). A tap means press and release: holding the key down never opens the bar.

| Key | Action |
| --- | --- |
| Type | Search apps, files and folders, Windows Settings, commands, maths, conversions, quick answers and the web |
| ` (empty bar) | Search files only; Backspace goes back to everything |
| ↑ / ↓, PgUp / PgDn | Move the selection |
| Ctrl+↑ / Ctrl+↓ | Jump to the previous / next section |
| Enter | Open the selected result (for an answer, copy it) |
| Ctrl+K | Actions for the selected result: run as admin, Quick Look, open with, show in Explorer, copy path, properties… |
| Ctrl+Y or Shift+Space | Quick Look with the free QuickLook app, or the built-in preview when it is not running |
| Ctrl+1 / 2 / 3 / 4 | All / Applications / Files / Actions (or click the round buttons on the bar) |
| Hold Alt | Show file paths and row numbers |
| Alt+1 … Alt+9 | Open that row |
| Alt+Enter | Properties |
| Ctrl+Enter | Show in File Explorer |
| Ctrl+Shift+Enter | Run as administrator |
| Tab | Fill the bar with the selected result's name |
| → (cursor at the end) | Preview the selected file in a split view; ← or Esc closes it |
| Ctrl+C (no text selected) | Copy the result (a path, an answer…) |
| Drag a row | Drop the file or app somewhere else |
| Esc | Clear the text, then close |

Results are grouped like Spotlight: **Applications** first, then each kind of file in its own section (Folders, PDF Documents, Images…), then Settings, Commands and the web. With a category selected and nothing typed, the bar lists everything in it (all apps A–Z, your newest files, all actions).

### Files

Your Desktop, Documents, Downloads, Pictures, Music, Videos and OneDrive folders are indexed (add more in Settings). If [Everything](https://www.voidtools.com/) is running, its results are used instead: every drive, instantly, newest matches first. By default Windows, Program Files, AppData and the Recycle Bin are left out, and you can limit Everything to your own folders (Settings → Files). Settings → Files shows whether Everything is connected and can start or install it. Filters:

| Filter | Example |
| --- | --- |
| Kind prefix | `pdf: invoice`, `doc: notes`, `xls:`, `ppt:`, `img:`, `video:`, `music:`, `folder:`, `code:`, `txt:`, `zip:`, `file:` |
| `kind:` | `kind:pdf invoice`, `kind:folder`, `kind:image`, `kind:video`, `kind:audio`, `kind:doc`, `kind:code` |
| `ext:` | `ext:docx`, `ext:md notes` |
| `size:` | `size:>10mb`, `size:<100kb` |
| `date:` | `date:today`, `date:week`, `date:month`, `date:>2026-01-01` |

A kind prefix searches just that kind. Aliases work too. `doc`, `docs` and `word` mean Word documents. `xls`, `excel`, `sheet` and `sheets` mean spreadsheets. `ppt`, `slides` and `powerpoint` mean presentations. `img`, `image`, `images`, `photo`, `photos`, `pic` and `pics` mean images. `video`, `videos` and `movie` mean movies. `audio`, `music` and `song` mean music. `folder`, `folders` and `dir` mean folders. `txt` and `text` mean text. `zip` and `archive` mean archives. `file` and `files` mean any file. A prefix on its own, such as `pdf:`, lists that kind, newest first. The prefixes can be combined with the filters above, for example `pdf: report size:>2mb date:week`.

### Preview

Select a file result, or a Start menu item that points to a file. Put the cursor at the end of the search text and press →. The search panel widens into a split view. The search field spans the full width, results stay on the left, and a preview of the selected file fills the right half. The results column narrows to about 420 pt to make room, and the preview is about 600 pt wide. The panel glides open and closed.

↑ and ↓ change the selection, and the preview follows. ← or Esc closes the preview. Page Up and Page Down scroll a PDF or image preview. The mouse wheel over the preview scrolls it too.

PDFs are drawn page by page with the PDF engine built into Windows. This works offline and needs no PDF app. Word, Excel, PowerPoint, plain text, code, Markdown, HTML and video use the Windows preview handlers from the apps you have installed. These are the same handlers File Explorer's preview pane uses. Anything else, such as images, folders and programs, shows a large thumbnail.

Quick Look (Ctrl+Y or Shift+Space) opens the free QuickLook app as a full-window alternative. When QuickLook is not running, it opens the built-in preview instead.

### Quick answers

- **Maths and units:** `12*(3+4)^2`, `15% of 80`, `10 km in miles`, `72 f to c`, `0xff to dec`
- **Currency:** `100 usd to inr`, `$20 in euros`, `50 gbp` (to your currency)
- **World clock:** `time in tokyo`, `london time`, `10am pst to ist`, `15:30 london in new york`
- **Dates:** `days until christmas`, `today + 30 days`, `in 3 weeks`, `10 days ago`, `what day is 25 dec 2027`
- **Definitions:** type a single word, or `define …`
- **Wikipedia:** `what is …`, `who is …`, `wiki …`, or end with `?`

Definitions, Wikipedia and exchange rates need the internet and send only the word or topic you typed. Turn them off in Settings.

### Actions

- **Timer:** `timer 10m tea`, `5 min timer`, `timer` lists running timers (Enter cancels one)
- **Reminder:** `remind me to call mum in 20 min`, `remind me at 5pm to stretch`, `reminder pay rent tomorrow at 9am`, `reminders` lists them. Reminders survive restarts; missed ones show when the app starts.
- **Note:** `note buy milk` adds a line to `notes.md`; `notes` opens it
- **Email:** `email anna@example.com lunch friday` opens your mail app

Shut down, restart, sign out, hibernate and Empty Recycle Bin ask you to press Enter a second time.

Web prefixes: `?` (default engine), `g:` Google, `y:` YouTube, `w:` Wikipedia, `d:` DuckDuckGo, `b:` Bing.

### Animations

The bar pops in. It fades in while growing from about 96% size. The panel's height glides when the number of results changes. The split view glides wider or narrower and stays centred. The selection highlight slides. Turn animations off in Settings (Animations).

## Settings

Right-click the tray icon and choose **Settings…**, open **Saerch Settings** from the Start menu, or type `preferences` (Ctrl+4) in the bar. Changes apply at once.

- **General:** the shortcut, start with Windows, remember the last search, which screen the bar opens on.
- **Appearance:** System, Light or Dark theme; accent colour (Windows' own or eight presets); Mica background and tint strength; animations; bar width, number of rows shown, position, the category buttons, always showing file paths.
- **Search:** web search engine; which result types appear (calculator and currency, world clock and dates, Windows Settings pages, commands, the web row); online answers; learning from what you open, and resetting it.
- **Files:** file search and extra folders; Everything status, scope and hiding system files; rescanning.
- **About:** version, check for updates, the project page, your data folder, and resetting all settings.

`Saerch.exe --settings` opens Settings directly; `--quit` closes a running copy.

Everything is stored in `%APPDATA%\Saerch`: `settings.ini`, `learned.tsv` (what you pick for each search), `reminders.tsv`, `notes.md` and `rates.json`.

## Building

On Windows, install the compiler once with `winget install BrechtSanders.WinLibs.POSIX.UCRT` and run `.\build.ps1`. On Linux or MSYS2, run `./build.sh`. The output is `build/Saerch.exe`.

To make the installer, also install Inno Setup (`winget install JRSoftware.InnoSetup`) and run `.\make-installer.ps1`. It builds `build\installer\Saerch-Setup.exe` and the portable `build\Saerch.zip`. `.\make-icons.ps1` previews the icons; `-Apply` writes them to `src\`.

## Licence

MIT (see `LICENSE`). The calculator engine and the list of Windows Settings pages are adapted from the "Spotlight Launcher" Windhawk mod by David Ravelo (MIT license).
