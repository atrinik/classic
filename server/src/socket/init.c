/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright (C) 2009-2026 Zoey Rose and Atrinik Development Team      *
 *                                                                       *
 * Fork from Crossfire (Multiplayer game for X-windows).                 *
 *                                                                       *
 * This program is free software; you can redistribute it and/or modify  *
 * it under the terms of the GNU General Public License as published by  *
 * the Free Software Foundation; either version 2 of the License, or     *
 * (at your option) any later version.                                   *
 *                                                                       *
 * This program is distributed in the hope that it will be useful,       *
 * but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 * GNU General Public License for more details.                          *
 *                                                                       *
 * You should have received a copy of the GNU General Public License     *
 * along with this program; if not, write to the Free Software           *
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.             *
 *                                                                       *
 * The author can be reached at admin@atrinik.org                        *
 ************************************************************************/

/**
 * @file
 * Socket initialization related code.
 */

#include "zlib.h"

#include <global.h>
#include <account.h>
#include <access_server.h>
#include <server_main.h>
#include <server.h>
#include <exploration.h>
#include <map_area.h>
#include <initialization.h>
#include <animation.h>
#include <toolkit/packet.h>
#include <toolkit/string.h>
#include <exp.h>
#include <toolkit/path.h>

/** Socket information. */
Socket_Info socket_info;
/** Established connections for clients not yet playing. */
socket_struct *init_sockets;

/**
 * Initializes a connection - really, it just sets up the data structure,
 * socket setup is handled elsewhere.
 *
 * Sends server version to the client.
 * @param ns
 * Client's socket.
 */
bool init_connection(socket_struct *ns) {
    if (!socket_opt_non_blocking(ns->sc, true)) {
        return false;
    }

    if (!socket_opt_send_buffer(ns->sc, 65535)) {
        return false;
    }

    account_auth_connection_clear(ns);
    ns->login_count = 0;
    ns->keepalive = 0;
    ns->addme = 0;
    ns->faceset = 0;
    ns->sound = 0;
    ns->ext_title_flag = 1;
    ns->state = ST_LOGIN;
    ns->mapx = MAP_CLIENT_X;
    ns->mapy = MAP_CLIENT_Y;
    ns->mapx_2 = MAP_CLIENT_X / 2;
    ns->mapy_2 = MAP_CLIENT_Y / 2;
    ns->password_fails = 0;
    ns->connection_mode = socket_connection_mode_get(ns->sc);
    ns->account = NULL;
    ns->socket_version = 0;
    access_server_cancel(ns->access_auth_job);
    access_server_cancel(ns->access_admin_job);
    ns->access_auth_job = ns->access_admin_job = 0;
    ns->access_admin_actor_tag = 0;
    ns->access_authenticated = false;
    ns->access_attempted = false;
    ns->access_policy_sent = false;
    ns->access_transport_authenticated = false;
    memset(&ns->access_token, 0, sizeof(ns->access_token));
    ns->setup_completed = false;
    socket_login_deadline_refresh(ns);
    socket_assets_connection_register(ns);

    ns->packet_recv = packet_new(0, 1024 * 3, 0);
    packet_mark_sensitive(ns->packet_recv);
    ns->packet_recv_cmd = packet_new(0, 1024 * 64, 0);
    packet_mark_sensitive(ns->packet_recv_cmd);
    packet_writer_set_limit(ns->packet_recv_cmd, SOCKET_COMMAND_QUEUE_STORAGE_MAX);

    memset(&ns->lastmap, 0, sizeof(struct Map));
    ns->target_map_published_map = NULL;
    ns->target_map_published_count = 0;
    ns->target_map_published_depths = 0;
    ns->target_map_publication_pending = false;
    ns->target_select_tick = 0;
    ns->target_select_admitted = false;
    ns->talk_target_tick = 0;
    ns->talk_target_admitted = false;
    ns->packets = NULL;

    return true;
}

void socket_login_deadline_refresh(socket_struct *ns) {
    HARD_ASSERT(ns != NULL);
    uint64_t timeout = ns->setup_completed ? SOCKET_LOGIN_IDLE_TIMEOUT : SOCKET_SETUP_TIMEOUT;
    ns->login_deadline = server_monotonic_deadline_after(server_duration_from_seconds(timeout));
}

bool socket_login_expired(const socket_struct *ns) {
    HARD_ASSERT(ns != NULL);
    return server_monotonic_is_set(ns->login_deadline) &&
           server_monotonic_expired(ns->login_deadline);
}

/**
 * Frees all the memory that ericserver allocates.
 */
void free_all_newserver(void) {
    int i;

    free_socket_images();

    for (i = 1; i < socket_info.allocated_sockets; i++) {
        if (init_sockets[i].state != ST_AVAILABLE) {
            free_newsocket(&init_sockets[i]);
        }
    }

    socket_destroy(init_sockets[0].sc);
    free(init_sockets);
    init_sockets = NULL;
    socket_info.allocated_sockets = 0;
}

/**
 * Basically, all we need to do here is free all data structures that
 * might be associated with the socket.
 *
 * It is up to the caller to update the list.
 * @param ns
 * The socket.
 */
static void free_newsocket_internal(socket_struct *ns, bool connected) {
    account_auth_connection_clear(ns);
    exploration_end(ns);
    access_server_cancel(ns->access_auth_job);
    access_server_cancel(ns->access_admin_job);
    socket_assets_connection_clear(ns);
    if (connected) {
        socket_destroy(ns->sc);
    } else {
        HARD_ASSERT(ns->sc == NULL);
    }

    map_area_off(ns);
    map_client_cache_free(&ns->lastmap);
    ns->target_map_published_map = NULL;
    ns->target_map_published_count = 0;
    ns->target_map_published_depths = 0;
    ns->target_map_publication_pending = false;
    ns->target_select_tick = 0;
    ns->target_select_admitted = false;
    ns->talk_target_tick = 0;
    ns->talk_target_admitted = false;

    free(ns->account);

    if (ns->packet_recv != NULL) {
        packet_free(ns->packet_recv);
    }

    if (ns->packet_recv_cmd != NULL) {
        packet_free(ns->packet_recv_cmd);
    }
    free(ns->movement_stream_move.entries);
    free(ns->movement_stream_fire.entries);

    socket_buffer_clear(ns);
    free(ns);
}

void free_newsocket(socket_struct *ns) {
    free_newsocket_internal(ns, true);
}

void free_newsocket_unconnected(socket_struct *ns) {
    free_newsocket_internal(ns, false);
}

/**
 * Load server file.
 * @param fname
 * Filename of the server file.
 * @param listing
 * Open file pointer to the listings file.
 * @param cmd
 * The data command.
 */
static void load_srv_file(char *fname, FILE *listing) {
    FILE *fp;
    char *contents, *compressed, *cp;
    StringBuffer *sb;
    size_t fsize, numread;
    struct stat statbuf;
    unsigned long crc;

    if ((fp = fopen(fname, "rb")) == NULL) {
        LOG(ERROR, "Can't open file %s", fname);
        exit(1);
    }

    fstat(fileno(fp), &statbuf);
    fsize = statbuf.st_size;
    /* Allocate a buffer to hold the whole file. */
    contents = xmalloc(fsize);
    numread = fread(contents, 1, fsize, fp);
    fclose(fp);

    /* Get a crc from the uncompressed file. */
    crc = crc32(1L, (const unsigned char FAR *)contents, numread);

    /* Calculate the upper bound of the compressed size. */
    numread = compressBound(fsize);
    /* Allocate a buffer to hold the compressed file. */
    compressed = xmalloc(numread);
    compress2((Bytef *)compressed,
              (uLong *)&numread,
              (const unsigned char FAR *)contents,
              fsize,
              Z_BEST_COMPRESSION);

    sb = stringbuffer_new();
    cp = path_basename(fname);
    stringbuffer_append_printf(sb, "%s/data/%s.zz", settings.assetspath, cp);
    fprintf(listing, "%s:%" PRIx64 ":%" PRIx64 "\n", cp, (uint64_t)crc, (uint64_t)fsize);

    free(cp);
    cp = stringbuffer_finish(sb);
    path_ensure_directories(cp);
    fp = fopen(cp, "wb");

    if (fp == NULL) {
        LOG(ERROR, "Could not open %s for writing.", cp);
        exit(1);
    }

    fwrite(compressed, 1, numread, fp);
    fclose(fp);

    /* Free temporary buffers. */
    free(cp);
    free(contents);
    free(compressed);
}

/**
 * Validate an inherited Linux directory descriptor used as the staging root.
 *
 * @param path
 * Exact descriptor path supplied by the wrapper.
 * @param recognized
 * Set when the path uses the reserved descriptor prefix, including when the
 * descriptor itself is malformed or invalid.
 * @return
 * Whether the path names an open directory descriptor.
 */
static bool asset_staging_inherited_directory(const char *path, bool *recognized) {
#ifdef __linux__
    static const char prefix[] = "/proc/self/fd/";
    const char *value;
    char *end;
    unsigned long descriptor;
    char canonical[32];
    struct stat metadata;

    *recognized = strncmp(path, prefix, sizeof(prefix) - 1U) == 0;
    if (!*recognized) {
        return false;
    }

    value = path + sizeof(prefix) - 1U;
    if (!isdigit((unsigned char)*value)) {
        return false;
    }
    errno = 0;
    descriptor = strtoul(value, &end, 10);
    if (errno != 0 || *end != '\0' || descriptor > INT_MAX ||
        snprintf((canonical), sizeof((canonical)), "%lu", descriptor) < 0 || strcmp(value, canonical) != 0) {
        return false;
    }

    return fstat((int)descriptor, &metadata) == 0 && S_ISDIR(metadata.st_mode);
#else
    (void)path;
    *recognized = false;
    return false;
#endif
}

/** Ensure one final asset-staging path component is a direct directory. */
static void asset_staging_directory_prepare(const char *path) {
    path_directory_result_t result = path_ensure_real_directory(path, SAVE_MODE_DIR);
    if (result == PATH_DIRECTORY_OK) {
        return;
    }
    if (result == PATH_DIRECTORY_UNSAFE) {
        LOG(ERROR, "Asset staging path is not a real directory: %s", path);
    } else {
        LOG(ERROR, "Could not inspect or create asset staging directory: %s", path);
    }
    exit(EXIT_FAILURE);
}

/**
 * Get the lib/server_settings default file and create the
 * data/server_settings file from it.
 */
static void create_server_settings(void) {
    char buf[HUGE_BUF];
    size_t i;
    FILE *fp;

    snprintf(buf, sizeof(buf), "%s/settings", settings.datapath);

    fp = fopen(buf, "wb");

    if (!fp) {
        LOG(ERROR, "Couldn't create %s.", buf);
        exit(1);
    }

    /* Copy the default. */
    snprintf(buf, sizeof(buf), "%s/server_settings", settings.libpath);

    if (!path_copy_file(buf, fp, "r")) {
        LOG(ERROR, "Couldn't copy %s.", buf);
        exit(1);
    }

    for (i = 0; i < ALLOWED_CHARS_NUM; i++) {
        fprintf(fp, "text %s\n", settings.allowed_chars[i]);
        fprintf(fp,
                "text %" PRIu64 "-%" PRIu64 "\n",
                (uint64_t)settings.limits[i][0],
                (uint64_t)settings.limits[i][1]);
    }

    /* Add the level information. */
    fprintf(fp, "level %d\n", MAXLEVEL);

    for (i = 0; i <= MAXLEVEL; i++) {
        fprintf(fp, "%" PRIx64 "\n", new_levels[i]);
    }

    fclose(fp);
}

/**
 * Initialize animations file for the client.
 */
static void create_server_animations(void) {
    char buf[HUGE_BUF];
    snprintf((buf), sizeof((buf)), "%s/anims", settings.datapath);

    FILE *fp = fopen(buf, "wb");
    if (fp == NULL) {
        LOG(ERROR, "Couldn't create %s.", buf);
        exit(1);
    }

    snprintf((buf), sizeof((buf)), "%s/animations", settings.libpath);
    FILE *fp2 = fopen(buf, "rb");
    if (fp2 == NULL) {
        LOG(ERROR, "Couldn't open %s.", buf);
        exit(1);
    }

    while (fgets(VS(buf), fp2)) {
        /* Copy anything but face names. */
        if (strncmp(buf, "anim ", 5) == 0 || strcmp(buf, "mina\n") == 0 ||
            strncmp(buf, "facings ", 8) == 0) {
            fputs(buf, fp);
        } else {
            char *end = strchr(buf, '\n');
            if (end != NULL) {
                *end = '\0';
            }

            /* Transform face names into IDs. */
            fprintf(fp, "%d\n", find_face(buf, 0));
        }
    }

    fclose(fp2);
    fclose(fp);
}

/**
 * Load all the server files we can send to client.
 *
 * client_bmaps is generated from the server at startup out of the
 * Atrinik png file.
 */
void init_srv_files(void) {
    char buf[HUGE_BUF];
    FILE *fp;
    bool inherited_descriptor;

    if (!asset_staging_inherited_directory(settings.assetspath, &inherited_descriptor)) {
        if (inherited_descriptor) {
            LOG(ERROR,
                "Asset staging descriptor is invalid or not a directory: %s",
                settings.assetspath);
            exit(EXIT_FAILURE);
        }
        asset_staging_directory_prepare(settings.assetspath);
    }
    snprintf(buf, sizeof(buf), "%s/data", settings.assetspath);
    asset_staging_directory_prepare(buf);
    snprintf(buf, sizeof(buf), "%s/client-maps", settings.assetspath);
    asset_staging_directory_prepare(buf);

    snprintf(buf, sizeof(buf), "%s/data/listing.txt", settings.assetspath);
    fp = fopen(buf, "w");

    if (fp == NULL) {
        LOG(ERROR, "Could not open %s for writing.", buf);
        exit(1);
    }

    snprintf(buf, sizeof(buf), "%s/bmaps", settings.datapath);
    load_srv_file(buf, fp);

    snprintf(buf, sizeof(buf), "%s/" UPDATES_FILE_NAME, settings.datapath);
    load_srv_file(buf, fp);

    create_server_settings();
    snprintf(buf, sizeof(buf), "%s/settings", settings.datapath);
    load_srv_file(buf, fp);

    create_server_animations();
    snprintf(buf, sizeof(buf), "%s/anims", settings.datapath);
    load_srv_file(buf, fp);

    snprintf(buf, sizeof(buf), "%s/effects", settings.libpath);
    load_srv_file(buf, fp);

    snprintf(buf, sizeof(buf), "%s/hfiles", settings.libpath);
    load_srv_file(buf, fp);

    fclose(fp);
}
