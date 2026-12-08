# VXOS

A 64-bit operating system written from scratch in C and a little assembly,
running on its own kernel, **TaskBoard**. (VXOS doesn't stand for anything.)

VXOS grew out of OpenOS and keeps all of it: its own bootloader (OpenBIOS),
dual boot, a persistent drive store, a network stack with DHCP/DNS/TCP/HTTP,
a browser, Paint with a PNG codec, a JavaScript interpreter, A/B kernel
updates and an NVIDIA display-engine layer.

## 2.0.0 — the first VXOS

- **Modernised classic desktop**: taskbar with a Start button, one button per
  window and a real clock; a Start menu; desktop icons you double-click to open
- **Floating windows**: drag, minimise, maximise (or double-click the title
  bar), click to raise
- **Fast**: everything draws into a RAM back buffer and only the changed
  rectangle goes to the screen; apps open instantly
- **TaskBoard boot screen** with the board logo
- **FileSafe**: lock files with a password — AES-256-CTR + HMAC-SHA256,
  PBKDF2 key stretching, the original wiped from RAM and the drive
- **PCsafe**: built-in antivirus by rules — only programs whose SHA-256
  matches an official fingerprint may run; anything else is killed
- **SkyHop**: the first game — flap through the gaps

## 2.1 (in progress on `dev`)

- **Bug fixes**: Enter, Backspace and Tab work in the Shell again (a 1.7.2
  key-code clash); window toolbars survive being covered and dragged; the
  TaskBoard logo shows on dark backgrounds; the boot screen is visible
- **Resize** windows by dragging the bottom-right corner
- **Alt+Tab** switches windows, **Alt+F4** closes one
- **Right-click the desktop**: open apps, new note, next wallpaper,
  refresh, lock files, scan for viruses
- **Wallpapers**: Ocean, Sunset, Forest, Graphite, Grape (remembered)
- **Print Screen** saves a screenshot (opens in Paint), with a notification
- **Start menu search**: just start typing
- **SkyHop** remembers your best score

## 2.2 (in progress on `dev`) — a real file system

- **File Explorer**: back / forward / up, an address bar of clickable
  folders, search, a sidebar (Desktop, Documents, Pictures, Downloads,
  Recycle Bin), icons with picture thumbnails or a details list with
  sortable columns, and a disk-space bar
- **Work with files**: new folder, new file, rename (F2), cut / copy /
  paste (Ctrl+X / C / V), delete, select with Ctrl, Shift or a drag box,
  drag files onto folders (or out onto the desktop), right-click menus,
  Properties
- **Recycle Bin**: deleted files can be restored to where they came from,
  or emptied for good (wiped off the disk too)
- **Bigger disk**: room for 512 files and 8 MB, with dates on every file
- **Notepad** edits real files: double-click any .txt to change it
- Screenshots and paintings are saved in **Pictures**
- The **mouse wheel** scrolls

## Build and run

Needs gcc, nasm, ld, python3, grub-mkrescue, xorriso and qemu-system-x86_64
(on Windows, build in WSL).

```
make openos.img store.img   # the boot disk + your files drive
make run                    # boot it in QEMU
```

To boot a real BIOS PC, write `openos.img` to a USB stick.

Use the code and change it if you want. Use at your own risk.
