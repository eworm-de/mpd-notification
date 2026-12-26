/*
 * (C) 2011-2026 by Christian Hesse <mail@eworm.de>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#ifndef MPD_NOTIFICATION_H
#define MPD_NOTIFICATION_H

#define _GNU_SOURCE

#include <getopt.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* systemd headers */
#ifdef HAVE_SYSTEMD
#include <systemd/sd-daemon.h>
#endif /* HAVE_SYSTEMD */

#include <iniparser/iniparser.h>
#include <libnotify/notify.h>
#include <mpd/client.h>

#include "config.h"
#include "version.h"

#define PROGNAME	"mpd-notification"

#define OPT_FILE_WORKAROUND UCHAR_MAX + 1

struct art_buffer {
    unsigned char *data;
    size_t size;
};

/*** art_fetch_fn ***/
typedef int (*art_fetch_fn)(struct mpd_connection *, const char *, unsigned, void *, size_t);
/*** fetch_into_buffer ***/
static int fetch_into_buffer(struct mpd_connection *conn, const char *uri,
			     struct art_buffer *out, art_fetch_fn fetch_fn);
/*** fetch_cover_with_fallback ***/
static int fetch_cover_with_fallback(struct mpd_connection *conn, const char *uri,
				     struct art_buffer *out);
/*** pixbuf_from_buffer ***/
static GdkPixbuf *pixbuf_from_buffer(const struct art_buffer *art);

/*** mpdn_sd_notify ***/
static int mpdn_sd_notify(int unset_environment, const char *format, ...);

/*** sig_callback ***/
static void sig_callback(int signal);

/*** format_text ***/
static char * format_text(const char* format, const char* title, const char* artist, const char* album, unsigned int duration);

/*** main ***/
int main(int argc, char ** argv);

#endif /* MPD_NOTIFICATION_H */
