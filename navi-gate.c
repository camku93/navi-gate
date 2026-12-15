/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <locale.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <linux/kd.h>

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/Xinerama.h>

#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MAXUSERS 64
#define MAXSESSIONS 64

enum { L_USER, L_PASS, L_SESSION, NLINES };
enum { K_NONE, K_CHAR, K_BACK, K_ENTER, K_TAB, K_BTAB, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_ESC,
       K_F1, K_F2, K_F3, K_F4, K_F5 };
enum { S_X11, S_WAYLAND, S_SHELL };

struct session { char name[128]; char exec[512]; char desktop[128]; int kind; };
struct colors { char base[8], text[8], dim[8], accent[8], warn[8], border[8]; };

#include "config.h"

static char users[MAXUSERS][64];
static int nusers, cur_user;
static struct session sessions[MAXSESSIONS];
static int nsessions, cur_session;
static char other[64];
static char password[256];
static int line = L_PASS;
static char message[256];
static int message_is_error;
static int use24h;
static int can_hibernate;
static char layouts[4][40];
static int nlayouts, cur_layout;
static struct colors col;
static int greetd = -1;

/* settings and state */

static int
valid_word(const char *s, const char *extra, size_t max)
{
	size_t n = strlen(s);

	if (!n || n > max)
		return 0;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr(extra, *s))
			return 0;
	return 1;
}

static int
valid_hex(const char *s)
{
	int i;

	if (s[0] != '#' || strlen(s) != 7)
		return 0;
	for (i = 1; i < 7; i++)
		if (!isxdigit((unsigned char)s[i]))
			return 0;
	return 1;
}

static void
trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		memmove(s, s + 1, strlen(s));
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = '\0';
}

static int
set_color(struct colors *c, const char *key, char *v)
{
	if (*v == '\'' || *v == '"')
		v++;
	v[7 < strlen(v) ? 7 : strlen(v)] = '\0';
	if (!valid_hex(v))
		return 0;
	if (!strcmp(key, "base")) strcpy(c->base, v);
	else if (!strcmp(key, "text")) strcpy(c->text, v);
	else if (!strcmp(key, "dim")) strcpy(c->dim, v);
	else if (!strcmp(key, "accent")) strcpy(c->accent, v);
	else if (!strcmp(key, "warn")) strcpy(c->warn, v);
	else if (!strcmp(key, "border")) strcpy(c->border, v);
	else return 0;
	return 1;
}

static void
load_theme(const char *name)
{
	char path[512], buf[256], *eq, *v;
	FILE *f;

	col = default_colors;
	if (!valid_word(name, "-_", 40))
		return;
	snprintf(path, sizeof(path), "%s/%s", THEMEDIR, name);
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		if (!(eq = strchr(buf, '=')))
			continue;
		*eq = '\0';
		v = eq + 1;
		trim(buf);
		trim(v);
		set_color(&col, buf, v);
	}
	fclose(f);
}

static int
is_color_key(const char *k)
{
	return !strcmp(k, "base") || !strcmp(k, "text") || !strcmp(k, "dim") ||
	       !strcmp(k, "accent") || !strcmp(k, "warn") || !strcmp(k, "border");
}

static void
locale_name(char *out, size_t n)
{
	const char *keys[] = { "LC_ALL", "LC_TIME", "LANG" };
	char buf[256], *v;
	FILE *f;
	size_t i;

	*out = '\0';
	for (i = 0; i < LEN(keys); i++)
		if ((v = getenv(keys[i])) && *v) {
			snprintf(out, n, "%s", v);
			return;
		}
	if (!(f = fopen("/etc/locale.conf", "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		trim(buf);
		v = buf + (strncmp(buf, "LC_TIME=", 8) ? 5 : 8);
		if (strncmp(buf, "LC_TIME=", 8) && strncmp(buf, "LANG=", 5))
			continue;
		if (*v == '"')
			v++;
		v[strcspn(v, "\"")] = '\0';
		if (!*out || !strncmp(buf, "LC_TIME=", 8))
			snprintf(out, n, "%s", v);
	}
	fclose(f);
}

static int
locale_24h(void)
{
	const char *twelve[] = { "en_US", "en_CA", "en_AU", "en_NZ", "en_PH", "en_IN" };
	char name[128];
	const char *fmt;
	size_t i;
	int r;

	locale_name(name, sizeof(name));
	if (!*name)
		return 0;
	if (setlocale(LC_TIME, name)) {
		fmt = nl_langinfo(T_FMT);
		r = !(strstr(fmt, "%r") || strstr(fmt, "%I") || strstr(fmt, "%l"));
		setlocale(LC_TIME, "C");
		return r;
	}
	for (i = 0; i < LEN(twelve); i++)
		if (!strncmp(name, twelve[i], strlen(twelve[i])))
			return 0;
	return 1;
}

static void
add_layout(const char *l)
{
	int i;

	if (!valid_word(l, ":_-", 39) || nlayouts >= (int)LEN(layouts))
		return;
	for (i = 0; i < nlayouts; i++)
		if (!strcmp(layouts[i], l))
			return;
	strcpy(layouts[nlayouts++], l);
}

static void
console_layout(void)
{
	char buf[256], *v, *p;
	FILE *f;

	if (!(f = fopen("/etc/vconsole.conf", "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		if (strncmp(buf, "KEYMAP=", 7))
			continue;
		v = buf + 7;
		trim(v);
		if (*v == '"')
			memmove(v, v + 1, strlen(v));
		if ((p = strchr(v, '"')))
			*p = '\0';
		if ((p = strchr(v, '-')))
			*p = '\0';
		for (p = v; *p && !isdigit((unsigned char)*p); p++)
			;
		*p = '\0';
		if (!strcmp(v, "uk"))
			strcpy(v, "gb");
		add_layout(v);
	}
	fclose(f);
}

static void
x_layout(void)
{
	char buf[256], lay[128] = "", var[128] = "", *p, *q, *l, *vv, one[40];
	FILE *f;

	if (!(f = fopen("/etc/X11/xorg.conf.d/00-keyboard.conf", "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		if (!(p = strstr(buf, "\"XkbLayout\"")) && !(p = strstr(buf, "\"XkbVariant\"")))
			continue;
		q = strchr(p + 1, '"');
		if (!q || !(q = strchr(q + 1, '"')))
			continue;
		q++;
		q[strcspn(q, "\"")] = '\0';
		snprintf(strstr(p, "Layout") ? lay : var, sizeof(lay), "%s", q);
	}
	fclose(f);
	for (l = lay, vv = var; l && *l; ) {
		if ((p = strchr(l, ',')))
			*p++ = '\0';
		q = vv ? strchr(vv, ',') : NULL;
		if (q)
			*q++ = '\0';
		trim(l);
		if (vv && *vv)
			snprintf(one, sizeof(one), "%s:%s", l, vv);
		else
			snprintf(one, sizeof(one), "%s", l);
		add_layout(one);
		l = p;
		vv = q;
	}
}

static void
load_settings(void)
{
	char buf[256], *eq, *v, theme[64] = "";
	struct colors over;
	char keys[6][8];
	int nover = 0, clockset = 0, i;
	FILE *f;

	memset(&over, 0, sizeof(over));
	if ((f = fopen(SETTINGS, "r"))) {
		while (fgets(buf, sizeof(buf), f)) {
			if (!(eq = strchr(buf, '=')))
				continue;
			*eq = '\0';
			v = eq + 1;
			trim(buf);
			trim(v);
			if (!strcmp(buf, "theme") && valid_word(v, "-_", 40))
				snprintf(theme, sizeof(theme), "%s", v);
			else if (!strcmp(buf, "clock") && (!strcmp(v, "12") || !strcmp(v, "24"))) {
				use24h = !strcmp(v, "24");
				clockset = 1;
			} else if (!strcmp(buf, "layout"))
				add_layout(v);
			else if (is_color_key(buf) && nover < 6 && set_color(&over, buf, v))
				snprintf(keys[nover++], sizeof(keys[0]), "%s", buf);
		}
		fclose(f);
	}
	load_theme(theme);
	for (i = 0; i < nover; i++) {
		char tmp[8];
		if (!strcmp(keys[i], "base")) strcpy(tmp, over.base);
		else if (!strcmp(keys[i], "text")) strcpy(tmp, over.text);
		else if (!strcmp(keys[i], "dim")) strcpy(tmp, over.dim);
		else if (!strcmp(keys[i], "accent")) strcpy(tmp, over.accent);
		else if (!strcmp(keys[i], "warn")) strcpy(tmp, over.warn);
		else strcpy(tmp, over.border);
		set_color(&col, keys[i], tmp);
	}
	if (!clockset)
		use24h = locale_24h();
	if (!nlayouts)
		x_layout();
	if (!nlayouts)
		console_layout();
	add_layout("us");
}

static void
state_path(char *buf, size_t n, const char *name)
{
	snprintf(buf, n, "%s/%s", STATEDIR, name);
}

static void
read_state(const char *name, char *out, size_t n)
{
	char path[512];
	FILE *f;

	*out = '\0';
	state_path(path, sizeof(path), name);
	if (!(f = fopen(path, "r")))
		return;
	if (fgets(out, n, f))
		trim(out);
	fclose(f);
}

static void
write_state(const char *name, const char *value)
{
	char path[512];
	FILE *f;

	state_path(path, sizeof(path), name);
	if ((f = fopen(path, "w"))) {
		fprintf(f, "%s\n", value);
		fclose(f);
	}
}

/* users and sessions */

static void
load_users(void)
{
	struct passwd *pw;
	const char *sh;
	size_t n;

	setpwent();
	while ((pw = getpwent()) && nusers < MAXUSERS - 1) {
		if (pw->pw_uid < 1000 || pw->pw_uid >= 60000)
			continue;
		sh = pw->pw_shell ? pw->pw_shell : "";
		n = strlen(sh);
		if (n >= 7 && !strcmp(sh + n - 7, "nologin"))
			continue;
		if (n >= 5 && !strcmp(sh + n - 5, "false"))
			continue;
		snprintf(users[nusers++], sizeof(users[0]), "%s", pw->pw_name);
	}
	endpwent();
}

static const char *
user_name(void)
{
	return cur_user == nusers ? other : users[cur_user];
}

static void
strip_codes(char *s)
{
	char *r = s, *w = s;

	while (*r) {
		if (r[0] == '%' && r[1]) {
			r += 2;
			continue;
		}
		*w++ = *r++;
	}
	*w = '\0';
	trim(s);
}

static void
read_desktop(const char *path, int kind)
{
	char buf[1024], *v;
	struct session s = { .kind = kind };
	int hidden = 0, i;
	FILE *f;

	if (nsessions >= MAXSESSIONS - 1 || !(f = fopen(path, "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		buf[strcspn(buf, "\n")] = '\0';
		if (!strncmp(buf, "Name=", 5) && !*s.name)
			snprintf(s.name, sizeof(s.name), "%s", buf + 5);
		else if (!strncmp(buf, "Exec=", 5))
			snprintf(s.exec, sizeof(s.exec), "%s", buf + 5);
		else if (!strncmp(buf, "DesktopNames=", 13))
			snprintf(s.desktop, sizeof(s.desktop), "%s", buf + 13);
		else if (!strcmp(buf, "Hidden=true") || !strcmp(buf, "NoDisplay=true"))
			hidden = 1;
	}
	fclose(f);
	strip_codes(s.exec);
	if (hidden || !*s.name || !*s.exec)
		return;
	for (v = s.desktop; (v = strchr(v, ';')); )
		*v = ':';
	if (*s.desktop && s.desktop[strlen(s.desktop) - 1] == ':')
		s.desktop[strlen(s.desktop) - 1] = '\0';
	for (i = 0; i < nsessions; i++)
		if (!strcmp(sessions[i].name, s.name))
			return;
	sessions[nsessions++] = s;
}

static int
by_name(const void *a, const void *b)
{
	return strcasecmp(((const struct session *)a)->name, ((const struct session *)b)->name);
}

static void
load_dir(const char *dir, int kind)
{
	char path[1024];
	struct dirent *e;
	size_t n;
	DIR *d;

	if (!(d = opendir(dir)))
		return;
	while ((e = readdir(d))) {
		n = strlen(e->d_name);
		if (n < 9 || strcmp(e->d_name + n - 8, ".desktop"))
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		read_desktop(path, kind);
	}
	closedir(d);
}

static void
load_sessions(void)
{
	load_dir("/usr/share/xsessions", S_X11);
	load_dir("/usr/share/wayland-sessions", S_WAYLAND);
	qsort(sessions, nsessions, sizeof(sessions[0]), by_name);
	snprintf(sessions[nsessions].name, sizeof(sessions[0].name), "Shell");
	sessions[nsessions++].kind = S_SHELL;
}

static void
remember_choices(void)
{
	char key[128], buf[128];
	int i;

	cur_session = 0;
	snprintf(key, sizeof(key), "session-%s", user_name());
	read_state(key, buf, sizeof(buf));
	for (i = 0; i < nsessions; i++)
		if (!strcmp(sessions[i].name, buf))
			cur_session = i;
}

static void
pick_last_user(void)
{
	char buf[64];
	int i;

	cur_user = 0;
	read_state("last-user", buf, sizeof(buf));
	for (i = 0; i < nusers; i++)
		if (!strcmp(users[i], buf))
			cur_user = i;
	if (!nusers)
		cur_user = 0;
	line = (cur_user == nusers) ? L_USER : L_PASS;
	remember_choices();
}

static void
check_hibernate(void)
{
	char buf[256];
	long mem = 0, swap = 0, v;
	FILE *f;

	if ((f = fopen("/sys/power/state", "r"))) {
		if (!fgets(buf, sizeof(buf), f) || !strstr(buf, "disk")) {
			fclose(f);
			return;
		}
		fclose(f);
	} else {
		return;
	}
	if (!(f = fopen("/proc/meminfo", "r")))
		return;
	while (fgets(buf, sizeof(buf), f)) {
		if (sscanf(buf, "MemTotal: %ld", &v) == 1) mem = v;
		if (sscanf(buf, "SwapTotal: %ld", &v) == 1) swap = v;
	}
	fclose(f);
	can_hibernate = mem && swap >= mem;
}

/* greetd */

static void
json_str(char *out, size_t n, const char *s)
{
	size_t o = 0;

	if (o < n - 1) out[o++] = '"';
	for (; *s && o < n - 8; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			out[o++] = '\\';
			out[o++] = c;
		} else if (c < 0x20) {
			o += snprintf(out + o, n - o, "\\u%04x", c);
		} else {
			out[o++] = c;
		}
	}
	if (o < n - 1) out[o++] = '"';
	out[o] = '\0';
}

static int
greetd_send(const char *json)
{
	uint32_t len = strlen(json);

	if (write(greetd, &len, 4) != 4 || write(greetd, json, len) != (ssize_t)len)
		return -1;
	return 0;
}

static int
greetd_recv(char *buf, size_t n)
{
	uint32_t len;
	size_t got = 0;
	ssize_t r;

	if (read(greetd, &len, 4) != 4 || len >= n)
		return -1;
	while (got < len) {
		if ((r = read(greetd, buf + got, len - got)) <= 0)
			return -1;
		got += r;
	}
	buf[len] = '\0';
	return 0;
}

static void
json_get(const char *json, const char *key, char *out, size_t n)
{
	char pat[64];
	const char *p;
	size_t o = 0;

	*out = '\0';
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	for (p = json; (p = strstr(p, pat)); ) {
		p += strlen(pat);
		while (*p == ' ')
			p++;
		if (*p == ':')
			break;
	}
	if (!p)
		return;
	for (p++; *p == ' '; p++)
		;
	if (*p != '"')
		return;
	for (p++; *p && *p != '"' && o < n - 1; p++) {
		if (*p == '\\' && p[1]) {
			p++;
			out[o++] = *p == 'n' ? ' ' : *p;
		} else {
			out[o++] = *p;
		}
	}
	out[o] = '\0';
}

static void
set_message(int error, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(message, sizeof(message), fmt, ap);
	va_end(ap);
	message_is_error = error;
}

static void
pam_message(const char *m)
{
	const char *p;
	int mins;

	if ((p = strstr(m, "minutes left")) || strstr(m, "locked")) {
		mins = 0;
		if (p) {
			while (p > m && !isdigit((unsigned char)p[-1]))
				p--;
			while (p > m && isdigit((unsigned char)p[-1]))
				p--;
			mins = atoi(p);
		}
		if (mins > 0)
			set_message(1, "Too many tries. Try again in %d minute%s.", mins, mins == 1 ? "" : "s");
		else
			set_message(1, "Too many tries. Try again later.");
		return;
	}
	if (*m && !(message_is_error && strstr(message, "Too many")))
		set_message(1, "%s", m);
}

static int
greetd_connect(void)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	const char *path = getenv("GREETD_SOCK");

	if (!path) {
		set_message(1, "greetd isn't running this greeter.");
		return -1;
	}
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
	if ((greetd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0)
		return -1;
	if (connect(greetd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(greetd);
		greetd = -1;
		set_message(1, "Couldn't reach greetd.");
		return -1;
	}
	return 0;
}

static void
build_start(char *out, size_t n)
{
	struct session *s = &sessions[cur_session];
	char line[600], q[1300], cmd[1400], env[1600], desk[200];
	struct passwd *pw;

	*desk = '\0';
	if (*s->desktop) {
		snprintf(line, sizeof(line), "XDG_CURRENT_DESKTOP=%s", s->desktop);
		json_str(q, sizeof(q), line);
		snprintf(desk, sizeof(desk), ", %s", q);
	}
	switch (s->kind) {
	case S_SHELL:
		pw = getpwnam(user_name());
		json_str(q, sizeof(q), pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh");
		snprintf(cmd, sizeof(cmd), "[%s, \"-l\"]", q);
		snprintf(env, sizeof(env), "[\"XDG_SESSION_TYPE=tty\"]");
		break;
	case S_WAYLAND:
		snprintf(line, sizeof(line), "exec %s", s->exec);
		json_str(q, sizeof(q), line);
		snprintf(cmd, sizeof(cmd), "[\"/bin/sh\", \"-c\", %s]", q);
		snprintf(env, sizeof(env), "[\"XDG_SESSION_TYPE=wayland\"%s]", desk);
		break;
	default:
		snprintf(line, sizeof(line), "NAVI_GATE_EXEC=%s", s->exec);
		json_str(q, sizeof(q), line);
		snprintf(cmd, sizeof(cmd), "[\"startx\", \"%s\"]", XSESSION);
		snprintf(env, sizeof(env), "[\"XDG_SESSION_TYPE=x11\", %s%s]", q, desk);
		break;
	}
	snprintf(out, n, "{\"type\": \"start_session\", \"cmd\": %s, \"env\": %s}", cmd, env);
}

/* returns 1 when the session was started */
static int
login(void (*redraw)(void))
{
	char buf[4096], out[3200], type[64], mtype[32], text[512], u[200], p[600], key[128];
	int sent_password = 0;

	if (!*user_name()) {
		set_message(1, "Type a user name first.");
		return 0;
	}
	if (greetd < 0 && greetd_connect() < 0)
		return 0;
	set_message(0, "Logging in...");
	redraw();
	json_str(u, sizeof(u), user_name());
	snprintf(out, sizeof(out), "{\"type\": \"create_session\", \"username\": %s}", u);
	if (greetd_send(out) < 0)
		goto lost;
	for (;;) {
		if (greetd_recv(buf, sizeof(buf)) < 0)
			goto lost;
		json_get(buf, "type", type, sizeof(type));
		if (!strcmp(type, "auth_message")) {
			json_get(buf, "auth_message_type", mtype, sizeof(mtype));
			json_get(buf, "auth_message", text, sizeof(text));
			if (!strcmp(mtype, "secret") || !strcmp(mtype, "visible")) {
				if (sent_password) {
					greetd_send("{\"type\": \"cancel_session\"}");
					greetd_recv(buf, sizeof(buf));
					set_message(1, "This login asks for more than a password.");
					return 0;
				}
				json_str(p, sizeof(p), password);
				snprintf(out, sizeof(out), "{\"type\": \"post_auth_message_response\", \"response\": %s}", p);
				explicit_bzero(p, sizeof(p));
				sent_password = 1;
			} else {
				pam_message(text);
				snprintf(out, sizeof(out), "{\"type\": \"post_auth_message_response\", \"response\": null}");
			}
			if (greetd_send(out) < 0)
				goto lost;
			explicit_bzero(out, sizeof(out));
		} else if (!strcmp(type, "success")) {
			write_state("last-user", user_name());
			snprintf(key, sizeof(key), "session-%s", user_name());
			write_state(key, sessions[cur_session].name);
			build_start(out, sizeof(out));
			if (greetd_send(out) < 0 || greetd_recv(buf, sizeof(buf)) < 0)
				goto lost;
			json_get(buf, "type", type, sizeof(type));
			if (!strcmp(type, "success"))
				return 1;
			json_get(buf, "description", text, sizeof(text));
			set_message(1, "Couldn't start %s: %s", sessions[cur_session].name, text);
			greetd_send("{\"type\": \"cancel_session\"}");
			greetd_recv(buf, sizeof(buf));
			return 0;
		} else {
			json_get(buf, "error_type", mtype, sizeof(mtype));
			json_get(buf, "description", text, sizeof(text));
			if (!(message_is_error && strstr(message, "Too many")))
				set_message(1, "%s", !strcmp(mtype, "auth_error") ? "Wrong password. Try again." : (*text ? text : "Login failed."));
			greetd_send("{\"type\": \"cancel_session\"}");
			greetd_recv(buf, sizeof(buf));
			explicit_bzero(password, sizeof(password));
			return 0;
		}
	}
lost:
	set_message(1, "Lost the connection to greetd.");
	close(greetd);
	greetd = -1;
	return 0;
}

static void
power(int key)
{
	const char *what = key == K_F1 ? "suspend" : key == K_F2 ? "reboot" : key == K_F3 ? "poweroff" : "hibernate";
	pid_t pid;
	int st = 1;

	if (key == K_F4 && !can_hibernate)
		return;
	if ((pid = fork()) == 0) {
		int fd = open("/dev/null", O_RDWR);
		dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
		if (access("/run/systemd/system", F_OK) == 0)
			execlp("systemctl", "systemctl", what, (char *)NULL);
		else
			execlp("loginctl", "loginctl", what, (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		waitpid(pid, &st, 0);
	if (pid < 0 || !WIFEXITED(st) || WEXITSTATUS(st))
		set_message(1, key == K_F1 ? "Couldn't put the computer to sleep." : key == K_F2 ? "Couldn't reboot." :
		            key == K_F3 ? "Couldn't power off." : "Couldn't hibernate.");
}

/* shared key handling; returns 1 when logged in */
static int
handle_key(int key, const char *chars, void (*redraw)(void), void (*layout)(void))
{
	size_t n;

	switch (key) {
	case K_TAB: case K_DOWN:
		line = (line + 1) % NLINES;
		break;
	case K_BTAB: case K_UP:
		line = (line + NLINES - 1) % NLINES;
		break;
	case K_LEFT: case K_RIGHT:
		if (line == L_USER && nusers) {
			cur_user = (cur_user + (key == K_RIGHT ? 1 : nusers)) % (nusers + 1);
			remember_choices();
			explicit_bzero(password, sizeof(password));
		} else if (line == L_SESSION) {
			cur_session = (cur_session + (key == K_RIGHT ? 1 : nsessions - 1)) % nsessions;
		}
		break;
	case K_BACK:
		if (line == L_PASS && (n = strlen(password)))
			password[n - 1] = '\0';
		else if (line == L_USER && cur_user == nusers && (n = strlen(other)))
			other[n - 1] = '\0';
		break;
	case K_ESC:
		explicit_bzero(password, sizeof(password));
		*message = '\0';
		break;
	case K_ENTER:
		if (line == L_USER && cur_user == nusers) {
			line = L_PASS;
			break;
		}
		if (login(redraw))
			return 1;
		break;
	case K_F1: case K_F2: case K_F3: case K_F4:
		power(key);
		break;
	case K_F5:
		if (layout)
			layout();
		break;
	case K_CHAR:
		if (line == L_PASS) {
			if (strlen(password) + strlen(chars) < sizeof(password) - 1)
				strcat(password, chars);
			if (message_is_error && !strstr(message, "Too many"))
				*message = '\0';
		} else if (line == L_USER && cur_user == nusers) {
			if (strlen(other) + strlen(chars) < sizeof(other) - 1 && valid_word(chars, "._-", 8))
				strcat(other, chars);
		}
		break;
	}
	return 0;
}

static void
clock_text(char *clk, size_t cn, char *date, size_t dn)
{
	time_t now = time(NULL);
	struct tm *tm = localtime(&now);
	size_t n;

	strftime(clk, cn, use24h ? "%H:%M" : "%I:%M", tm);
	if (!use24h && clk[0] == '0')
		memmove(clk, clk + 1, strlen(clk));
	n = strftime(date, dn, "%A, %B ", tm);
	snprintf(date + n, dn - n, "%d", tm->tm_mday);
}

static const char *
hints_right(void)
{
	return can_hibernate ? "F1 sleep  F2 reboot  F3 power off  F4 hibernate  Ctrl+Alt+F3 console"
	                     : "F1 sleep  F2 reboot  F3 power off  Ctrl+Alt+F3 console";
}

/* text mode */

static struct termios saved_tio;
static int is_console;

static void
hexrgb(const char *h, int *r, int *g, int *b)
{
	unsigned v = strtoul(h + 1, NULL, 16);
	*r = v >> 16 & 255; *g = v >> 8 & 255; *b = v & 255;
}

static void
tcolor(int fg, const char *hex)
{
	int r, g, b, idx;

	if (is_console) {
		idx = hex == col.text ? 15 : hex == col.dim ? 8 : hex == col.accent ? 5 : hex == col.warn ? 1 : hex == col.border ? 4 : 0;
		if (fg)
			printf("\033[%s%dm", idx >= 8 ? "1;" : "22;", 30 + (idx & 7));
		else
			printf("\033[%dm", 40 + (idx & 7));
		return;
	}
	hexrgb(hex, &r, &g, &b);
	printf("\033[%d;2;%d;%d;%dm", fg ? 38 : 48, r, g, b);
}

static void
console_palette(void)
{
	const char *map[16] = { col.base, col.warn, col.base, col.base, col.border, col.accent, col.base, col.text,
	                        col.dim, col.warn, col.base, col.base, col.border, col.accent, col.base, col.text };
	int i;

	for (i = 0; i < 16; i++)
		printf("\033]P%X%s", i, map[i] + 1);
}

static const char *big[11][5] = {
	{ "█████", "█   █", "█   █", "█   █", "█████" },
	{ "    █", "    █", "    █", "    █", "    █" },
	{ "█████", "    █", "█████", "█    ", "█████" },
	{ "█████", "    █", "█████", "    █", "█████" },
	{ "█   █", "█   █", "█████", "    █", "    █" },
	{ "█████", "█    ", "█████", "    █", "█████" },
	{ "█████", "█    ", "█████", "█   █", "█████" },
	{ "█████", "    █", "    █", "    █", "    █" },
	{ "█████", "█   █", "█████", "█   █", "█████" },
	{ "█████", "█   █", "█████", "    █", "█████" },
	{ "  ", "▀ ", "  ", "▀ ", "  " },
};

static int rows, cols;
static const char *g_line = "▔", *g_dot = "•", *g_caret = "▏", *g_left = "‹ ", *g_right = " ›";

static void
tmove(int r, int c)
{
	printf("\033[%d;%dH", r < 1 ? 1 : r, c < 1 ? 1 : c);
}

static int
ulen(const char *s)
{
	int n = 0;
	for (; *s; s++)
		n += ((unsigned char)*s & 0xc0) != 0x80;
	return n;
}

static void
tcenter(int r, const char *fgc, const char *s)
{
	tmove(r, (cols - ulen(s)) / 2 + 1);
	tcolor(1, fgc);
	fputs(s, stdout);
}

static void
tdraw(void)
{
	struct winsize ws;
	char clk[16], date[64], val[300];
	int r, c, i, w, top, left, caps = 0;
	long led = 0;
	const char *p;

	if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row) {
		rows = ws.ws_row;
		cols = ws.ws_col;
	} else {
		rows = 25;
		cols = 80;
	}
	if (is_console && ioctl(0, KDGKBLED, &led) == 0)
		caps = (led & K_CAPSLOCK) != 0;
	clock_text(clk, sizeof(clk), date, sizeof(date));
	tcolor(0, col.base);
	printf("\033[2J");

	tmove(1, 2);
	tcolor(1, col.dim);
	printf("Keyboard: ");
	tcolor(1, col.text);
	printf("%s", layouts[cur_layout]);

	top = rows / 2 - 8;
	if (top < 2)
		top = 2;
	for (w = 0, p = clk; *p; p++)
		w += *p == ':' ? 3 : 6;
	for (r = 0; r < 5; r++) {
		tmove(top + r, (cols - w) / 2 + 1);
		tcolor(1, col.text);
		for (p = clk; *p; p++) {
			i = *p == ':' ? 10 : *p - '0';
			if (i < 0 || i > 10)
				continue;
			printf("%s ", big[i][r]);
		}
	}
	tcenter(top + 6, col.dim, date);

	left = (cols - 38) / 2 + 1;
	r = top + 9;
	for (i = 0; i < NLINES; i++, r += 2) {
		int on = line == i;
		tmove(r, left);
		tcolor(1, on ? col.text : col.dim);
		printf("%s%-10s\033[22m", on ? "\033[1m" : "", i == L_USER ? "User" : i == L_PASS ? "Password" : "Session");
		tmove(r, left + 12);
		if (i == L_USER && cur_user == nusers) {
			if (*other) {
				tcolor(1, col.text);
				printf("%s%s", other, on ? g_caret : "");
			} else {
				tcolor(1, col.dim);
				printf("%stype a user name", on ? g_caret : "");
			}
			tmove(r + 1, left + 12);
			tcolor(1, on ? col.accent : col.border);
			for (c = 0; c < 26; c++) fputs(g_line, stdout);
		} else if (i == L_PASS) {
			tcolor(1, col.text);
			for (c = 0; c < (int)strlen(password) && c < 24; c++) fputs(g_dot, stdout);
			if (on) fputs(g_caret, stdout);
			tmove(r + 1, left + 12);
			tcolor(1, message_is_error && *message ? col.warn : on ? col.accent : col.border);
			for (c = 0; c < 26; c++) fputs(g_line, stdout);
		} else {
			snprintf(val, sizeof(val), "%s", i == L_USER ? user_name() : sessions[cur_session].name);
			tcolor(1, on ? col.accent : col.dim);
			fputs(g_left, stdout);
			tcolor(1, col.text);
			fputs(val, stdout);
			tcolor(1, on ? col.accent : col.dim);
			fputs(g_right, stdout);
		}
		if (i == L_PASS && (*message || caps)) {
			r++;
			tmove(r + 1, left + 12);
			if (*message) {
				tcolor(1, message_is_error ? col.warn : col.dim);
				fputs(message, stdout);
			} else {
				tcolor(1, col.warn);
				fputs("Caps Lock is on", stdout);
			}
			r++;
		}
	}

	tmove(rows, 2);
	tcolor(1, col.dim);
	fputs("Tab next line  ← → change", stdout);
	tmove(rows, cols - ulen(hints_right()));
	fputs(hints_right(), stdout);
	fflush(stdout);
}

static void
trestore(void)
{
	printf("\033[0m\033[2J\033[H\033[?25h");
	if (is_console)
		printf("\033]R");
	fflush(stdout);
	tcsetattr(0, TCSANOW, &saved_tio);
}

static unsigned char ibuf[256];
static size_t ilen;

static int
starts(const char *seq, size_t *used)
{
	size_t n = strlen(seq);

	if (ilen >= n && !memcmp(ibuf, seq, n)) {
		*used = n;
		return 1;
	}
	return 0;
}

static int
tkey(char *chars)
{
	static const struct { const char *seq; int key; } seqs[] = {
		{ "\033[A", K_UP }, { "\033[B", K_DOWN }, { "\033[C", K_RIGHT }, { "\033[D", K_LEFT },
		{ "\033[Z", K_BTAB },
		{ "\033[[A", K_F1 }, { "\033OP", K_F1 }, { "\033[11~", K_F1 },
		{ "\033[[B", K_F2 }, { "\033OQ", K_F2 }, { "\033[12~", K_F2 },
		{ "\033[[C", K_F3 }, { "\033OR", K_F3 }, { "\033[13~", K_F3 },
		{ "\033[[D", K_F4 }, { "\033OS", K_F4 }, { "\033[14~", K_F4 },
		{ "\033[[E", K_F5 }, { "\033[15~", K_F5 },
	};
	size_t used = 1, i, n;
	int key = K_NONE;
	unsigned char c;

	*chars = '\0';
	if (!ilen)
		return K_NONE;
	c = ibuf[0];
	if (c == 27) {
		key = ilen == 1 ? K_ESC : K_NONE;
		for (i = 0; i < LEN(seqs); i++)
			if (starts(seqs[i].seq, &used)) {
				key = seqs[i].key;
				break;
			}
		if (key == K_NONE && ilen > 1) {
			for (used = 1; used < ilen && !(ibuf[used] >= 0x40 && ibuf[used] <= 0x7e && used > 1); used++)
				;
			used = used < ilen ? used + 1 : ilen;
		}
	} else if (c == '\r' || c == '\n') {
		key = K_ENTER;
	} else if (c == '\t') {
		key = K_TAB;
	} else if (c == 127 || c == 8) {
		key = K_BACK;
	} else if (c >= 32) {
		n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
		if (n > ilen)
			n = ilen;
		memcpy(chars, ibuf, n);
		chars[n] = '\0';
		used = n;
		key = K_CHAR;
	}
	memmove(ibuf, ibuf + used, ilen - used);
	ilen -= used;
	return key;
}

static int
run_text(void)
{
	struct termios t;
	struct pollfd pfd = { .fd = 0, .events = POLLIN };
	char chars[16];
	const char *term = getenv("TERM");
	char kbtype;
	int key;

	is_console = ioctl(0, KDGKBTYPE, &kbtype) == 0;
	(void)term;
	tcgetattr(0, &saved_tio);
	t = saved_tio;
	t.c_lflag &= ~(ICANON | ECHO | ISIG);
	t.c_iflag &= ~(IXON | ICRNL);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	tcsetattr(0, TCSANOW, &t);
	if (is_console) {
		console_palette();
		g_line = "─";
		g_caret = "_";
		g_left = "< ";
		g_right = " >";
	}
	printf("\033[?25l");
	tdraw();
	for (;;) {
		if (poll(&pfd, 1, 1000) > 0) {
			ssize_t r = read(0, ibuf + ilen, sizeof(ibuf) - ilen);
			if (r > 0)
				ilen += r;
			while (ilen) {
				key = tkey(chars);
				if (key != K_NONE && handle_key(key, chars, tdraw, NULL)) {
					trestore();
					return 0;
				}
			}
			explicit_bzero(ibuf, sizeof(ibuf));
		}
		tdraw();
	}
}

/* graphical mode */

static Display *dpy;
static Window win;
static Pixmap buf;
static XftDraw *xd;
static GC gc;
static int sw, sh;
static XftColor xc_base, xc_text, xc_dim, xc_accent, xc_warn, xc_border;

static XftFont *
font_at(int role, double size)
{
	static XftFont *cache[3];
	static double cached[3];
	static const char *pattern[3] = { FONT_CLOCK, FONT_DATE, FONT_PROMPT };
	char name[300];

	if (cache[role] && cached[role] == size)
		return cache[role];
	if (cache[role])
		XftFontClose(dpy, cache[role]);
	snprintf(name, sizeof(name), pattern[role], size);
	if (!(cache[role] = XftFontOpenName(dpy, DefaultScreen(dpy), name)))
		cache[role] = XftFontOpenName(dpy, DefaultScreen(dpy), "monospace");
	cached[role] = size;
	return cache[role];
}

static int
xwidth(XftFont *f, const char *s)
{
	XGlyphInfo g;
	XftTextExtentsUtf8(dpy, f, (const FcChar8 *)s, strlen(s), &g);
	return g.xOff;
}

static void
xtext(XftFont *f, XftColor *c, int x, int y, const char *s)
{
	XftDrawStringUtf8(xd, c, f, x, y, (const FcChar8 *)s, strlen(s));
}

static void
xrect(XftColor *c, int x, int y, int w, int h)
{
	XftDrawRect(xd, c, x, y, w, h);
}

static int
xcaps(void)
{
	unsigned int state = 0;
	XkbGetIndicatorState(dpy, XkbUseCoreKbd, &state);
	return state & 1;
}

static void
xmonitor(int mx, int my, int mw, int mh)
{
	char clk[16], date[64], stars[100], val[300];
	double s = mh / 1080.0;
	XftFont *fc, *fd, *fp, *fs;
	int cx = mx + mw / 2, y, lx, vx, gap, i, n, lw, field;

	if (s < 0.7) s = 0.7;
	if (s > 2.5) s = 2.5;
	fc = font_at(0, 56 * s);
	fd = font_at(1, 15 * s);
	fp = font_at(2, 12 * s);
	fs = fp;
	clock_text(clk, sizeof(clk), date, sizeof(date));
	gap = fp->height;

	xtext(fs, &xc_dim, mx + 36 * s, my + 28 * s + fs->ascent, "Keyboard: ");
	xtext(fs, &xc_text, mx + 36 * s + xwidth(fs, "Keyboard: "), my + 28 * s + fs->ascent, layouts[cur_layout]);

	y = my + mh / 2 - gap * 6;
	xtext(fc, &xc_text, cx - xwidth(fc, clk) / 2, y, clk);
	y += fd->height + gap / 2;
	xtext(fd, &xc_dim, cx - xwidth(fd, date) / 2, y, date);

	field = xwidth(fp, "M") * 26;
	lw = xwidth(fp, "Password") + gap * 2;
	lx = cx - (lw + field) / 2;
	vx = lx + lw;
	y += gap * 3;
	for (i = 0; i < NLINES; i++) {
		int on = line == i;
		XftColor *lc = on ? &xc_text : &xc_dim;
		xtext(fp, lc, lx, y, i == L_USER ? "User" : i == L_PASS ? "Password" : "Session");
		if (on)
			xtext(fp, lc, lx + 1, y, i == L_USER ? "User" : i == L_PASS ? "Password" : "Session");
		if (i == L_PASS || (i == L_USER && cur_user == nusers)) {
			if (i == L_PASS) {
				n = strlen(password);
				if (n > 30) n = 30;
				stars[0] = '\0';
				while (n--) strcat(stars, "•");
				xtext(fp, &xc_text, vx + 2, y, stars);
			} else {
				if (*other)
					xtext(fp, &xc_text, vx + 2, y, other);
				else
					xtext(fp, &xc_dim, vx + 2, y, "type a user name");
			}
			xrect(i == L_PASS && message_is_error && *message ? &xc_warn : on ? &xc_accent : &xc_border,
			      vx, y + gap / 3, field, gap > 30 ? 3 : 2);
		} else {
			snprintf(val, sizeof(val), "%s", i == L_USER ? user_name() : sessions[cur_session].name);
			xtext(fp, on ? &xc_accent : &xc_dim, vx + 2, y, "‹ ");
			xtext(fp, &xc_text, vx + 2 + xwidth(fp, "‹ "), y, val);
			xtext(fp, on ? &xc_accent : &xc_dim, vx + 2 + xwidth(fp, "‹ ") + xwidth(fp, val), y, " ›");
		}
		y += gap * 2;
		if (i == L_PASS && *message) {
			xtext(fs, message_is_error ? &xc_warn : &xc_dim, vx + 2, y - gap * 2 / 3, message);
			y += gap;
		} else if (i == L_PASS && xcaps()) {
			xtext(fs, &xc_warn, vx + 2, y - gap * 2 / 3, "Caps Lock is on");
			y += gap;
		}
	}

	y = my + mh - 28 * s;
	xtext(fs, &xc_dim, mx + 36 * s, y, "Tab next line  ← → change  F5 layout");
	xtext(fs, &xc_dim, mx + mw - 36 * s - xwidth(fs, hints_right()), y, hints_right());
}

static void
xdraw(void)
{
	XineramaScreenInfo *xi;
	int i, n = 0;

	xrect(&xc_base, 0, 0, sw, sh);
	if (XineramaIsActive(dpy) && (xi = XineramaQueryScreens(dpy, &n)) && n > 0) {
		for (i = 0; i < n; i++)
			xmonitor(xi[i].x_org, xi[i].y_org, xi[i].width, xi[i].height);
		XFree(xi);
	} else {
		xmonitor(0, 0, sw, sh);
	}
	XCopyArea(dpy, buf, win, gc, 0, 0, sw, sh, 0, 0);
	XFlush(dpy);
}

static void
xlayout(void)
{
	char lay[40], var[40] = "", *c;
	pid_t pid;

	if (nlayouts < 2)
		return;
	cur_layout = (cur_layout + 1) % nlayouts;
	snprintf(lay, sizeof(lay), "%s", layouts[cur_layout]);
	if ((c = strchr(lay, ':'))) {
		*c = '\0';
		snprintf(var, sizeof(var), "%s", c + 1);
	}
	if ((pid = fork()) == 0) {
		if (*var)
			execlp("setxkbmap", "setxkbmap", "-layout", lay, "-variant", var, (char *)NULL);
		else
			execlp("setxkbmap", "setxkbmap", "-layout", lay, (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

static void
xalloc(XftColor *c, const char *hex)
{
	XftColorAllocName(dpy, DefaultVisual(dpy, DefaultScreen(dpy)), DefaultColormap(dpy, DefaultScreen(dpy)), hex, c);
}

static int
run_x11(void)
{
	XSetWindowAttributes wa = { .override_redirect = True, .event_mask = KeyPressMask | ExposureMask | StructureNotifyMask };
	struct pollfd pfd;
	char chars[32], marker[512];
	const char *m = getenv("NAVI_GATE_STATE");
	KeySym ks;
	XEvent ev;
	Pixmap blank;
	Cursor nocursor;
	XColor black = { 0 };
	char nodata[8] = { 0 };
	int scr, key, i, n;
	FILE *f;

	if (!(dpy = XOpenDisplay(NULL)))
		return 3;
	scr = DefaultScreen(dpy);
	sw = DisplayWidth(dpy, scr);
	sh = DisplayHeight(dpy, scr);
	win = XCreateWindow(dpy, RootWindow(dpy, scr), 0, 0, sw, sh, 0, CopyFromParent, InputOutput,
	                    CopyFromParent, CWOverrideRedirect | CWEventMask, &wa);
	blank = XCreateBitmapFromData(dpy, win, nodata, 8, 8);
	nocursor = XCreatePixmapCursor(dpy, blank, blank, &black, &black, 0, 0);
	XDefineCursor(dpy, win, nocursor);
	XDefineCursor(dpy, RootWindow(dpy, scr), nocursor);
	XMapRaised(dpy, win);
	buf = XCreatePixmap(dpy, win, sw, sh, DefaultDepth(dpy, scr));
	gc = XCreateGC(dpy, win, 0, NULL);
	xd = XftDrawCreate(dpy, buf, DefaultVisual(dpy, scr), DefaultColormap(dpy, scr));
	xalloc(&xc_base, col.base);
	xalloc(&xc_text, col.text);
	xalloc(&xc_dim, col.dim);
	xalloc(&xc_accent, col.accent);
	xalloc(&xc_warn, col.warn);
	xalloc(&xc_border, col.border);
	for (i = 0; i < 100; i++) {
		if (XGrabKeyboard(dpy, RootWindow(dpy, scr), True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess)
			break;
		usleep(20000);
	}
	if (nlayouts && cur_layout == 0 && strcmp(layouts[0], "us")) {
		cur_layout = nlayouts - 1;
		xlayout();
	}
	if (m) {
		snprintf(marker, sizeof(marker), "%s/shown", m);
		if ((f = fopen(marker, "w")))
			fclose(f);
	}
	xdraw();
	pfd.fd = ConnectionNumber(dpy);
	pfd.events = POLLIN;
	for (;;) {
		if (!XPending(dpy) && poll(&pfd, 1, 1000) <= 0) {
			xdraw();
			continue;
		}
		while (XPending(dpy)) {
			XNextEvent(dpy, &ev);
			if (ev.type == ConfigureNotify && ev.xconfigure.window == win) {
				continue;
			}
			if (ev.type != KeyPress)
				continue;
			n = XLookupString(&ev.xkey, chars, sizeof(chars) - 1, &ks, NULL);
			chars[n > 0 ? n : 0] = '\0';
			key = K_NONE;
			switch (ks) {
			case XK_Return: case XK_KP_Enter: key = K_ENTER; break;
			case XK_Tab: key = K_TAB; break;
			case XK_ISO_Left_Tab: key = K_BTAB; break;
			case XK_BackSpace: key = K_BACK; break;
			case XK_Escape: key = K_ESC; break;
			case XK_Up: key = K_UP; break;
			case XK_Down: key = K_DOWN; break;
			case XK_Left: key = K_LEFT; break;
			case XK_Right: key = K_RIGHT; break;
			case XK_F1: key = K_F1; break;
			case XK_F2: key = K_F2; break;
			case XK_F3: key = K_F3; break;
			case XK_F4: key = K_F4; break;
			case XK_F5: key = K_F5; break;
			default:
				if (n > 0 && (unsigned char)chars[0] >= 32 && chars[0] != 127)
					key = K_CHAR;
			}
			if (key != K_NONE && handle_key(key, chars, xdraw, xlayout)) {
				if (m) {
					snprintf(marker, sizeof(marker), "%s/done", m);
					if ((f = fopen(marker, "w")))
						fclose(f);
				}
				explicit_bzero(chars, sizeof(chars));
				XCloseDisplay(dpy);
				return 0;
			}
			explicit_bzero(chars, sizeof(chars));
		}
		xdraw();
	}
}

static int
cmpstr(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int
list_themes(void)
{
	char cur[64] = "", buf[256], *names[128];
	struct dirent *e;
	FILE *f;
	DIR *d;
	int n = 0, i;

	if ((f = fopen(SETTINGS, "r"))) {
		while (fgets(buf, sizeof(buf), f))
			if (!strncmp(buf, "theme=", 6)) {
				snprintf(cur, sizeof(cur), "%s", buf + 6);
				trim(cur);
			}
		fclose(f);
	}
	if (!(d = opendir(THEMEDIR))) {
		fprintf(stderr, "navi-gate: can't open %s\n", THEMEDIR);
		return 1;
	}
	while ((e = readdir(d)) && n < (int)LEN(names))
		if (valid_word(e->d_name, "-_", 40))
			names[n++] = strdup(e->d_name);
	closedir(d);
	qsort(names, n, sizeof(names[0]), cmpstr);
	for (i = 0; i < n; i++) {
		printf("%c %s\n", strcmp(names[i], *cur ? cur : "navi") ? ' ' : '*', names[i]);
		free(names[i]);
	}
	return 0;
}

static int
set_theme(const char *name)
{
	char path[512], buf[256], key[64], *lines[64], *eq;
	FILE *f;
	int n = 0, i;
	int follow = !strcmp(name, "follow");

	snprintf(path, sizeof(path), "%s/%s", THEMEDIR, name);
	if (!follow && (!valid_word(name, "-_", 40) || access(path, R_OK))) {
		fprintf(stderr, "navi-gate: there's no theme called %s. See navi-gate --themes.\n", name);
		return 1;
	}
	if ((f = fopen(SETTINGS, "r"))) {
		while (fgets(buf, sizeof(buf), f) && n < (int)LEN(lines)) {
			snprintf(key, sizeof(key), "%s", buf);
			if ((eq = strchr(key, '=')))
				*eq = '\0';
			trim(key);
			if (strcmp(key, "follow") && (follow || (strcmp(key, "theme") && !is_color_key(key))))
				lines[n++] = strdup(buf);
		}
		fclose(f);
	}
	if (!(f = fopen(SETTINGS, "w"))) {
		fprintf(stderr, "navi-gate: can't change %s: %s\n", SETTINGS, strerror(errno));
		for (i = 0; i < n; i++)
			free(lines[i]);
		return 1;
	}
	for (i = 0; i < n; i++) {
		fputs(lines[i], f);
		free(lines[i]);
	}
	if (follow) {
		fclose(f);
		puts("The login screen will follow your Navi theme again.");
		return 0;
	}
	fprintf(f, "theme=%s\nfollow=no\n", name);
	fclose(f);
	printf("The login screen will use %s from now on.\n", name);
	return 0;
}

int
main(int argc, char *argv[])
{
	int x11 = argc > 1 && !strcmp(argv[1], "--x11");

	if (argc > 1 && !strcmp(argv[1], "--version")) {
		puts("navi-gate " VERSION);
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--themes"))
		return list_themes();
	if (argc > 1 && !strcmp(argv[1], "--theme")) {
		if (argc != 3) {
			fputs("usage: navi-gate --theme name|follow\n", stderr);
			return 1;
		}
		return set_theme(argv[2]);
	}
	signal(SIGPIPE, SIG_IGN);
	load_settings();
	load_users();
	load_sessions();
	check_hibernate();
	pick_last_user();
	return x11 ? run_x11() : run_text();
}
