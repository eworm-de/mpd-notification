/*
 * (C) 2011-2027 by Christian Hesse <mail@eworm.de>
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

#include "mpd-notification.h"

const static char optstring[] = "hH:p:s:t:vV";
const static struct option options_long[] = {
	/* name		has_arg			flag	val */
	{ "help",	no_argument,		NULL,	'h' },
	{ "host",	required_argument,	NULL,	'H' },
	{ "port",	required_argument,	NULL,	'p' },
	{ "scale",	required_argument,	NULL,	's' },
	{ "timeout",	required_argument,	NULL,	't' },
	{ "verbose",	no_argument,		NULL,	'v' },
	{ "version",	no_argument,		NULL,	'V' },
	{ "notification-file-workaround",
			no_argument,		NULL,	OPT_FILE_WORKAROUND },
	{ 0, 0, 0, 0 }
};

/* global variables */
char *program = NULL;
NotifyNotification * notification = NULL;
struct mpd_connection * conn = NULL;
uint8_t doexit = 0;
uint8_t verbose = 0;

/* fetch the cover from mpd */
static int fetch_into_buffer(struct mpd_connection *conn, const char *uri,
                             struct art_buffer *art, art_fetch_fn fetch_fn) {
	const size_t chunk_size = 8192;
	unsigned char *data = NULL;
	size_t size = 0;

	for (;;) {
		unsigned char *tmp = realloc(data, size + chunk_size);
		if (!tmp) {
			free(data);
			return -1;
		}
		data = tmp;

		int n = fetch_fn(conn, uri, (unsigned)size, data + size, chunk_size);
		if (n < 0) {
			free(data);
			return -1;
		}
		if (n == 0) {
			break;
		}

		size += (size_t)n;
	}

	if (size == 0) {
		free(data);
		return -1;
	}

	art->data = data;
	art->size = size;
	return 0;
}

/* fetch the cover from mpd, wrapper for functions */
static int fetch_cover_with_fallback(struct mpd_connection *conn, const char *uri,
                                     struct art_buffer *out) {
	/* try album artwork first, e.g cover.jpg, ... */
	if (fetch_into_buffer(conn, uri, out, mpd_run_albumart) == 0) {
		return 0;
	}

	/* fall back to embedded picture in media file */
	if (mpd_connection_get_error(conn) == MPD_ERROR_SERVER &&
	    mpd_connection_get_server_error(conn) == MPD_SERVER_ERROR_NO_EXIST) {
		mpd_connection_clear_error(conn);

		if (fetch_into_buffer(conn, uri, out, mpd_run_readpicture) == 0) {
			return 0;
		}
	}

	return -1;
}

/* get pixbuf from a buffer */
static GdkPixbuf *pixbuf_from_buffer(const struct art_buffer *art) {
	GInputStream *stream;
	GdkPixbuf *pixbuf;

	stream = g_memory_input_stream_new_from_data(
		art->data, (gssize)art->size, NULL);
	if (!stream) {
		return NULL;
	}

	pixbuf = gdk_pixbuf_new_from_stream(stream, NULL, NULL);
	g_object_unref(stream);
	return pixbuf;
}

/* wrapper for sd_notify() to avoid #ifdef */
static int mpdn_sd_notify(int unset_environment, const char *format, ...) {
	int r = 0;

#ifdef HAVE_SYSTEMD
	va_list args;
	char *string;
	size_t str_len;

	va_start(args, format);
	str_len = vsnprintf(NULL, 0, format, args) + 1;
	va_end(args);

	string = malloc(str_len);

	va_start(args, format);
	vsnprintf(string, str_len, format, args);
	va_end(args);

	r = sd_notify(unset_environment, string);
	free(string);
#endif /* HAVE_SYSTEMD */

	return r;
}

/*** sig_callback ***/
static void sig_callback(int signal) {
	GError * error = NULL;

	switch (signal) {
		case SIGINT:
		case SIGTERM:
			if (verbose > 0)
				printf("%s: Received signal %s, preparing exit.\n", program, strsignal(signal));

			doexit++;
			mpd_send_noidle(conn);
			break;

		case SIGHUP:
		case SIGUSR1:
			if (verbose > 0)
				printf("%s: Received signal %s, showing last notification again.\n", program, strsignal(signal));

			if (notify_notification_show(notification, &error) == FALSE) {
				g_printerr("%s: Error \"%s\" while trying to show notification again.\n", program, error->message);
				g_error_free(error);
			}
			break;
		default:
			fprintf(stderr, "%s: Reveived signal %s (%d), no idea what to do...\n", program, strsignal(signal), signal);
	}
}

/*** format_text ***/
static char * format_text(const char* format, const char* title, const char* artist, const char* album, unsigned int duration) {
	char * formatted, * tmp = NULL;
	size_t len;

	if (format == NULL || strlen(format) == 0)
		return NULL;

	formatted = strdup("");
	len = 0;

	do {
		if (*format == '%') {
			format++;

			switch (*format) {
				case 'a':
					tmp = g_markup_escape_text(artist, -1);
					break;

				case 'A':
					tmp = g_markup_escape_text(album, -1);
					break;

				case 'd':
					size_t size;
					size = snprintf(tmp, 0, "%d:%02d", duration / 60, duration % 60) + 1;
					tmp = malloc(size);
					snprintf(tmp, size, "%d:%02d", duration / 60, duration % 60);
					break;

				case 't':
					tmp = g_markup_escape_text(title, -1);
					break;

				default:
					formatted = realloc(formatted, len + 2);
					sprintf(formatted + len, "%%");
					format--;
					break;
			}

			if (tmp != NULL) {
				formatted = realloc(formatted, len + strlen(tmp) + 1);
				sprintf(formatted + len, "%s", tmp);
				free(tmp);
				tmp = NULL;
			}
		} else if (*format == '\\') {
			format++;
			formatted = realloc(formatted, len + 2);

			if (*format == 'n') {
				sprintf(formatted + len, "\n");
			} else {
				sprintf(formatted + len, "\\");
				format--;
			}
		} else {
			formatted = realloc(formatted, len + 2);
			sprintf(formatted + len, "%c", *format);
		}
		len = strlen(formatted);
	} while (*format++);

	return formatted;
}

/*** main ***/
int main(int argc, char ** argv) {
	dictionary * ini = NULL;
	const char * title = NULL, * artist = NULL, * album = NULL;
	char * notifystr = NULL;
	GdkPixbuf * pixbuf = NULL;
	GError * error = NULL;
	enum mpd_state state = MPD_STATE_UNKNOWN, last_state = MPD_STATE_UNKNOWN;
	const char * mpd_host, * mpd_port_str, * text_topic = TEXT_TOPIC,
		* text_play = TEXT_PLAY, * text_pause = TEXT_PAUSE, * text_stop = TEXT_STOP, * uri = NULL;
	unsigned mpd_port = MPD_PORT, mpd_timeout = MPD_TIMEOUT, notification_timeout = NOTIFICATION_TIMEOUT;
	struct mpd_song * song = NULL;
	struct art_buffer art = {0};
	unsigned int i, version = 0, help = 0, scale = 0, file_workaround = 0, duration;
	int rc = EXIT_FAILURE;

	program = argv[0];

	if ((mpd_host = getenv("MPD_HOST")) == NULL)
		mpd_host = MPD_HOST;

	if ((mpd_port_str = getenv("MPD_PORT")) == NULL)
		mpd_port = MPD_PORT;
	else
		mpd_port = atoi(mpd_port_str);

	/* parse config file */
	if (chdir(getenv("XDG_CONFIG_HOME")) == 0 && access("mpd-notification.conf", R_OK) == 0) {
		ini = iniparser_load("mpd-notification.conf");
	} else if (chdir(getenv("HOME")) == 0 && access(".config/mpd-notification.conf", R_OK) == 0) {
		ini = iniparser_load(".config/mpd-notification.conf");
	}
	if (ini != NULL) {
		file_workaround = iniparser_getboolean(ini, ":notification-file-workaround", file_workaround);
		mpd_host = iniparser_getstring(ini, ":host", mpd_host);
		mpd_port = iniparser_getint(ini, ":port", mpd_port);
		notification_timeout = iniparser_getint(ini, ":timeout", notification_timeout);
		scale = iniparser_getint(ini, ":scale", scale);
		text_topic = iniparser_getstring(ini, ":text-topic", text_topic);
		text_play  = iniparser_getstring(ini, ":text-play",  text_play);
		text_pause = iniparser_getstring(ini, ":text-pause", text_pause);
		text_stop  = iniparser_getstring(ini, ":text-stop",  text_stop);
	}

	/* get the verbose status */
	while ((i = getopt_long(argc, argv, optstring, options_long, NULL)) != -1) {
		switch (i) {
			case 'h':
				help++;
				break;
			case 'v':
				verbose++;
				break;
			case 'V':
				verbose++;
				version++;
				break;
		}
	}

	/* reinitialize getopt() by resetting optind to 0 */
	optind = 0;

	/* say hello */
	if (verbose > 0)
		printf("%s: %s v%s"
#ifdef HAVE_SYSTEMD
			" +systemd"
#endif /* HAVE_SYSTEMD */
			" (compiled: " __DATE__ ", " __TIME__ ")\n", program, PROGNAME, VERSION);

	if (help > 0)
		fprintf(stderr, "usage: %s [-h] [-H HOST] [-p PORT] [-s PIXELS] [-t TIMEOUT] [-v] [-V]\n", program);

	if (version > 0 || help > 0)
		return EXIT_SUCCESS;

	/* get command line options */
	while ((i = getopt_long(argc, argv, optstring, options_long, NULL)) != -1) {
		switch (i) {
			case 'p':
				mpd_port = atoi(optarg);
				if (verbose > 0)
					printf("%s: using port %d\n", program, mpd_port);
				break;
			case 'H':
				mpd_host = optarg;
				if (verbose > 0)
					printf("%s: using host %s\n", program, mpd_host);
				break;
			case 's':
				scale = atof(optarg);
				break;
			case 't':
				notification_timeout = atof(optarg);
				if (verbose > 0)
					printf("%s: using notification-timeout %d\n", program, notification_timeout);
				break;
			case OPT_FILE_WORKAROUND:
				file_workaround++;
				break;
		}
	}

	conn = mpd_connection_new(mpd_host, mpd_port, mpd_timeout * 1000);

	if (mpd_connection_get_error(conn) != MPD_ERROR_SUCCESS) {
		fprintf(stderr,"%s: %s\n", program, mpd_connection_get_error_message(conn));
		goto out30;
	}

	if (notify_init(PROGNAME) == FALSE) {
		fprintf(stderr, "%s: Could not initialize notify.\n", program);
		goto out20;
	}

	notification =
#		if NOTIFY_CHECK_VERSION(0, 7, 0)
		notify_notification_new(text_topic, TEXT_NONE, ICON_AUDIO_X_GENERIC);
#		else
		notify_notification_new(text_topic, TEXT_NONE, ICON_AUDIO_X_GENERIC, NULL);
#		endif
	notify_notification_set_category(notification, PROGNAME);
	notify_notification_set_urgency(notification, NOTIFY_URGENCY_NORMAL);
	notify_notification_set_timeout(notification, notification_timeout * 1000);

	struct sigaction act = { 0 };
	act.sa_handler = sig_callback;

	sigaction(SIGHUP, &act, NULL);
	sigaction(SIGINT, &act, NULL);
	sigaction(SIGTERM, &act, NULL);
	sigaction(SIGUSR1, &act, NULL);

	/* report ready to systemd */
	mpdn_sd_notify(0, "READY=1\nSTATUS=Waiting for mpd event...");

	while (doexit == 0 && mpd_run_idle_mask(conn, MPD_IDLE_PLAYER)) {
		state = mpd_status_get_state(mpd_run_status(conn));
		if (state == MPD_STATE_PLAY || state == MPD_STATE_PAUSE) {
			const char * text = state == MPD_STATE_PLAY ? text_play : text_pause;

			if (*text == 0)
				goto nonotification;

			/* There's a bug in libnotify where the server spec version is fetched
			 * too late, which results in issue with image date. Make sure to
			 * show a notification without image data (just generic icon) first. */
			if (last_state != MPD_STATE_PLAY && last_state != MPD_STATE_PAUSE) {
				notify_notification_update(notification, text_topic, "Starting playback...", ICON_AUDIO_X_GENERIC);
				notify_notification_show(notification, NULL);
			}

			song = mpd_run_current_song(conn);

			title  = mpd_song_get_tag(song, MPD_TAG_TITLE, 0);
			artist = mpd_song_get_tag(song, MPD_TAG_ARTIST, 0);
			album  = mpd_song_get_tag(song, MPD_TAG_ALBUM, 0);
			duration = mpd_song_get_duration(song);

			/* ignore if we have no title */
			if (title == NULL)
				goto nonotification;

			mpdn_sd_notify(0, "READY=1\nSTATUS=%s: %s", state == MPD_STATE_PLAY ? "Playing" : "Paused", title);

			/* get the formatted notification string */
			notifystr = format_text(text, title, artist ? artist : "unknown artist",
				album ? album : "unknown album", duration);

			uri = mpd_song_get_uri(song);

			/* get artwork from mpd */
			if (fetch_cover_with_fallback(conn, uri, &art) == 0) {
				pixbuf = pixbuf_from_buffer(&art);
				free(art.data);
			}

			/* scale if requested */
			if (pixbuf != NULL && scale > 0) {
				GdkPixbuf * copy;
				int x, y;

				x = gdk_pixbuf_get_width(pixbuf);
				y = gdk_pixbuf_get_height(pixbuf);

				if ((copy = gdk_pixbuf_scale_simple (pixbuf,
						(x > y ? scale : scale * x / y),
						(y > x ? scale : scale * y / x),
						GDK_INTERP_BILINEAR)) != NULL) {
					g_object_unref(pixbuf);
					pixbuf = copy;
				}
			}

			mpd_song_free(song);
		} else if (state == MPD_STATE_STOP) {
			if (*text_stop == 0)
				goto nonotification;

			notifystr = strdup(text_stop);
			mpdn_sd_notify(0, "READY=1\nSTATUS=%s", text_stop);
		} else
			goto nonotification;

		last_state = state;

		if (verbose > 0)
			printf("%s: %s\n", program, notifystr);

		/* Some notification daemons do not support handing pixbuf data. Write a PNG
		 * file and give the path. */
		if (file_workaround > 0 && pixbuf != NULL) {
			gdk_pixbuf_save(pixbuf, "/tmp/.mpd-notification-artwork.png", "png", NULL, NULL);

			notify_notification_update(notification, text_topic, notifystr, "/tmp/.mpd-notification-artwork.png");
		} else
			notify_notification_update(notification, text_topic, notifystr, ICON_AUDIO_X_GENERIC);

		/* Call this unconditionally! When pixbuf is NULL this clears old image. */
		notify_notification_set_image_from_pixbuf(notification, pixbuf);

		if (notify_notification_show(notification, &error) == FALSE) {
			g_printerr("%s: Error showing notification: %s\n", program, error->message);
			g_error_free(error);

			goto out10;
		}

nonotification:
		if (notifystr != NULL) {
			free(notifystr);
			notifystr = NULL;
		}
		if (pixbuf != NULL) {
			g_object_unref(pixbuf);
			pixbuf = NULL;
		}
	}

	if (verbose > 0)
		printf("%s: Exiting...\n", program);

	/* report stopping to systemd */
	mpdn_sd_notify(0, "STOPPING=1\nSTATUS=Stopping...");

	rc = EXIT_SUCCESS;

out10:
	g_object_unref(G_OBJECT(notification));
	notify_uninit();

out20:
	if (conn != NULL)
		mpd_connection_free(conn);

out30:

	if (ini != NULL)
		iniparser_freedict(ini);

	mpdn_sd_notify(0, "STATUS=Stopped. Bye!");

	return rc;
}
