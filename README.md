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

## Themes

navi-gate comes with all of Navi's themes. To see them run `navi-gate --themes`, to select one just run `navi-gate --theme frost` (for example). If you have Navi, the login screen follows your desktop's theme on its own, but a theme you pick yourself will stay, even when you change a theme on Navi. To go back to following Navi's theme, run `navi-gate --theme follow`.
