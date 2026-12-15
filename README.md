# navi-gate

navi-gate is my login screen for greetd.

It was made for [Navi](https://navi-desktop.org), but you don't need Navi to use it. It works on any Arch-based system, and I've tested it on systemd, OpenRC, runit, dinit and s6. If Navi is installed, the login screen follows your desktop's color theme, keyboard layout and 12/24-hour clock. On its own it just uses its default theme.

## Install

```
git clone https://github.com/camku93/navi-gate
cd navi-gate
./install.sh
```

## Undo

If you want your old login screen back, run this from the same folder:

```
./install.sh --undo
```

This removes navi-gate and puts back the login screen you had before.

## License

navi-gate is free software under the GPL, version 3 or later. See COPYING.
