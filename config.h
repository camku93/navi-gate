/* SPDX-License-Identifier: GPL-3.0-or-later */
#define VERSION "0.1"
#define SETTINGS "/var/lib/navi-gate/settings"
#define STATEDIR "/var/cache/navi-gate"
#define XSESSION "/usr/lib/navi-gate/x-session"
#define THEMEDIR "/usr/share/navi-gate/themes"

#define FONT_CLOCK "JetBrainsMono Nerd Font Propo,JetBrains Mono,monospace:size=%.1f"
#define FONT_DATE "JetBrainsMono Nerd Font Propo,JetBrains Mono,monospace:size=%.1f"
#define FONT_PROMPT "JetBrainsMono Nerd Font Propo,JetBrains Mono,monospace:size=%.1f"

static const struct colors default_colors = {
	.base = "#0d0d12", .text = "#e8eaf0", .dim = "#8b9ab8",
	.accent = "#b8567f", .warn = "#cc3333", .border = "#6e3a52",
};
