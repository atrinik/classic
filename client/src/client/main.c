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
 * Client main related functions.
 */

#include <book_edit.h>
#include <mouse.h>
#include <access_admin.h>
#include <animations.h>
#include <book.h>
#include <capture_privacy.h>
#include <shared_chat_pilot.h>
#include <access_resolver.h>
#include <client.h>
#include <client_celestial.h>
#include <commands.h>
#include <config.h>
#include <effects.h>
#include <event.h>
#include <image.h>
#include <access_attempt.h>
#include <inventory.h>
#include <item.h>
#include <keybind.h>
#include <lighting.h>
#include <main.h>
#include <window_pace.h>
#include <map.h>
#include <player.h>
#include <server_files.h>
#include <settings.h>
#include <sound.h>
#include <sprite.h>
#include <widget.h>
#include <texture.h>
#include <textwin.h>
#include <wrapper.h>
#include <video.h>
#include <video_recording.h>
#include <video_encoder.h>
#include <metaserver.h>
#include <misc.h>
#include <popup.h>
#include <connection_preferences.h>
#include <client_socket.h>
#include <SDL3/SDL_main.h>
#include <region_map.h>
#include <rich_presence.h>
#include <render_profiler.h>
#include <toolkit/packet.h>
#include <toolkit/memory.h>
#include <toolkit/mempool.h>
#include <toolkit/string.h>
#include <toolkit/clioptions.h>
#include <window_title.h>
#include <toolkit/path.h>
#include <resources.h>
#include <gpu_player_view.h>
#include <gpu_renderer.h>
#include <toolkit/signals.h>
#include <toolkit/colorspace.h>
#include <toolkit/binreloc.h>
#include <toolkit/datetime.h>
#include <toolkit/metaserver_url.h>
#include <keepalive.h>
#include <live_movement.h>
#include <network_graph.h>
#include <cmake.h>
#include <openssl/crypto.h>

/** Test-only CPU destination for deterministic offline renderer fixtures. */
SDL_Surface *OfflineRenderSurface;
SDL_Window *ScreenWindow;
/** Server's attributes */
struct sockaddr_in insock;
/** Client socket. */
client_socket_t csocket;

/** Our selected server that we want to connect to. */
server_struct *selected_server = NULL;

/** System time counter in ms since program start. */
uint32_t LastTick;

texture_struct *cursor_texture;
int cursor_x = -1;
int cursor_y = -1;

void screen_completed_frame_deinit(void) {
    /* Compatibility entry point for tests built against the old lifecycle.
     * The GPU renderer retains no CPU copy of a completed frame. */
}

/* update map area */
int map_redraw_flag;
int minimap_redraw_flag;

/** The stored "anim commands" we created out of anims.tmp. */
_anim_table *anim_table = NULL;
Animations *animations = NULL;
/** Number of animations. */
size_t animations_num = 0;

/** Size of the screen. */
struct screensize *Screensize;

/** Face data */
_face_struct FaceList[MAX_FACE_TILES];

/** The message animation structure. */
struct msg_anim_struct msg_anim;
/** Last monotonic timestamp at which we sent a keepalive command. */
static uint64_t last_keepalive_us;

/**
 * Command line option settings.
 */
clioption_settings_struct clioption_settings;

/** Whether connect[2] was loaded from --connect_password_file. */
static bool clioption_connect_password_file_loaded;

/** Keepalive request accounting for the current connection. */
static client_keepalive_state_t keepalive_state;

/**
 * Reset keepalive data.
 */
static void keepalive_reset(void) {
    client_keepalive_reset(&keepalive_state);
    last_keepalive_us = datetime_monotonic_us();
}

/**
 * Send a keepalive packet.
 */
static void keepalive_send(void) {
    packet_struct *packet;
    uint32_t id;

    packet = packet_new(SERVER_CMD_KEEPALIVE, 0, 0);
    uint64_t now_us = datetime_monotonic_us();
    client_keepalive_expire(&keepalive_state, now_us);
    last_keepalive_us = now_us;
    if (!client_keepalive_start(&keepalive_state, now_us, &id)) {
        packet_free(packet);
        LOG(ERROR, "Unable to record keepalive request; packet not sent");
        return;
    }

    packet_writer_write_uint32(packet, id);
    socket_send_packet(packet);
}

/**
 * Display ping statistics.
 */
void keepalive_ping_stats(void) {
    client_keepalive_statistics_t statistics;
    client_keepalive_expire(&keepalive_state, datetime_monotonic_us());
    client_keepalive_statistics(&keepalive_state, &statistics);

    draw_info(COLOR_WHITE, "\nPing statistics this session:");
    draw_info_format(COLOR_WHITE,
                     "Keepalive TX: %" PRIu64 ", on-time RX: %" PRIu64 ", timed out: %" PRIu64,
                     statistics.tx,
                     statistics.rx,
                     statistics.timed_out);
    draw_info_format(COLOR_WHITE,
                     "Responses: %" PRIu64 ", late: %" PRIu64 ", duplicate: %" PRIu64
                     ", unknown: %" PRIu64,
                     statistics.responses,
                     statistics.late,
                     statistics.duplicate,
                     statistics.unknown);
    draw_info_format(COLOR_WHITE,
                     "Application RTT average: %" PRIu64 " ms",
                     client_keepalive_average_us(&statistics) / UINT64_C(1000));
    draw_info_format(COLOR_WHITE,
                     "Last application RTT: %" PRIu64 " ms",
                     statistics.last_rtt_us / UINT64_C(1000));
    draw_info(COLOR_WHITE,
              "Application RTT includes client queueing, server scheduling/processing, "
              "transport, and client dispatch.");
}

/** @copydoc socket_command_struct::handle_func */
void socket_command_keepalive(uint8_t *data, size_t len, size_t pos) {
    packet_reader_t reader;
    packet_reader_init_cursor(&reader, data, len, &pos);
    uint32_t id = packet_reader_read_uint32(&reader);
    if (!packet_reader_finish(&reader)) {
        LOG(PACKET, "Ignoring malformed keepalive response");
        return;
    }

    uint64_t now_us = datetime_monotonic_us();
    uint64_t rtt_us;
    client_keepalive_expire(&keepalive_state, now_us);
    switch (client_keepalive_receive(&keepalive_state, id, now_us, &rtt_us)) {
        case CLIENT_KEEPALIVE_RESPONSE_MATCHED:
            network_graph_update_latency(rtt_us);
            return;
        case CLIENT_KEEPALIVE_RESPONSE_LATE:
            LOG(DEBUG, "Received late keepalive ID: %" PRIu32, id);
            return;
        case CLIENT_KEEPALIVE_RESPONSE_DUPLICATE:
            LOG(DEBUG, "Received duplicate keepalive ID: %" PRIu32, id);
            return;
        case CLIENT_KEEPALIVE_RESPONSE_CLOCK_REGRESSION:
            LOG(ERROR, "Ignoring keepalive ID after a monotonic clock regression: %" PRIu32, id);
            return;
        case CLIENT_KEEPALIVE_RESPONSE_UNKNOWN:
            LOG(DEBUG, "Received unknown keepalive ID: %" PRIu32, id);
            return;
    }
}

/**
 * Initialize game data.
 */
static void init_game_data(void) {
    init_map_data(0, 0, 0, 0);
    memset(FaceList, 0, sizeof(struct _face_struct) * MAX_FACE_TILES);

    init_keys();
    memset(&cpl, 0, sizeof(cpl));
    object_init();
    clear_player();

    memset(&MapData, 0, sizeof(MapData));

    msg_anim.message[0] = '\0';

    cpl.state = ST_INIT;
    map_redraw_request(MAP_REDRAW_REASON_EXTERNAL);
    minimap_redraw_flag = 1;
    csocket.sc = NULL;

    metaserver_init();
    spells_init();
    skills_init();
}

/**
 * Game status chain.
 * @return
 * 1.
 */
static int game_status_chain(void) {
    if (cpl.state == ST_INIT) {
        clear_map(true);
        cpl.state = ST_META;
    } else if (cpl.state == ST_META) {
        metaserver_clear_data();

        for (size_t i = 0; i < clioption_settings.servers_num; i++) {
            size_t pos = 0;
            char host[MAX_BUF];
            string_get_word(clioption_settings.servers[i], &pos, ' ', VS(host), 0);
            char port[MAX_BUF];
            string_get_word(clioption_settings.servers[i], &pos, ' ', VS(port), 0);
            char quic_fingerprint[65];
            string_get_word(clioption_settings.servers[i], &pos, ' ', VS(quic_fingerprint), 0);
            char extra[2];
            string_get_word(clioption_settings.servers[i], &pos, ' ', VS(extra), 0);
            uint64_t port_num = 0;
            if (*host == '\0' || !string_parse_uint64(port, 10, 1, UINT16_MAX, &port_num) ||
                *extra != '\0') {
                LOG(ERROR, "Ignoring command-line server with an invalid HOST PORT SHA256 format");
                continue;
            }
            if (!string_is_hex_fixed(quic_fingerprint, 64, false)) {
                LOG(ERROR,
                    "Ignoring command-line server %s without a valid QUIC certificate fingerprint",
                    host);
                continue;
            }
            server_struct *server = metaserver_add(host,
                                                   (uint16_t)port_num,
                                                   host,
                                                   "user server",
                                                   "Server from command line --server option.");
            string_tolower(quic_fingerprint);
            server->quic_certificate_sha256 = xstrdup(quic_fingerprint);
            server->direct = true;
        }

        metaserver_get_servers();
        cpl.state = ST_START;
    } else if (cpl.state == ST_START) {
        book_edit_disconnect();
        image_face_requests_clear();
        if (client_socket_active()) {
            client_socket_close(&csocket);
        }

        effect_stop();
        clear_map(true);
        resources_reload();
        map_redraw_request(MAP_REDRAW_REASON_EXTERNAL);
        minimap_redraw_flag = 1;
        cpl.state = ST_WAITLOOP;
    } else if (cpl.state == ST_STARTCONNECT) {
        draw_info_format(COLOR_GREEN, "Trying server %s...", selected_server->name);
        keepalive_reset();
        client_celestial_reset();
        cpl.state = ST_CONNECT;
    } else if (cpl.state == ST_CONNECT) {
        if (!string_is_hex_fixed(selected_server->quic_certificate_sha256, 64, true)) {
            draw_info_format(COLOR_RED,
                             "The server %s does not have a valid QUIC certificate "
                             "fingerprint, refusing to connect.",
                             selected_server->name);
            client_access_attempt_clear(&selected_server->access_attempt);
            cpl.state = ST_START;
            return 1;
        }

        if (!client_socket_open(&csocket,
                                selected_server->hostname,
                                selected_server->port,
                                selected_server->quic_certificate_sha256,
                                connection_preference_get(selected_server))) {
            char failure_message[160];
            if (!client_connection_failure_format(&csocket.failure, VS(failure_message))) {
                snprintf((failure_message), sizeof((failure_message)), "Connection failed; please try again.");
            }
            draw_info(COLOR_RED, failure_message);
            client_access_attempt_clear(&selected_server->access_attempt);
            cpl.state = ST_START;
            return 1;
        }

        LOG(INFO, "Connection established to selected server.");
        socket_thread_start();
        clear_player();
        cpl.state = ST_START_DATA;
    } else if (cpl.state == ST_START_DATA) {
        packet_struct *packet = packet_new(SERVER_CMD_VERSION, 16, 0);
        packet_writer_write_uint32(packet, SOCKET_VERSION);
        socket_send_packet(packet);

        keepalive_send();
        cpl.state = ST_WAITVERSION;
    } else if (cpl.state == ST_VERSION) {
        packet_struct *packet;

        packet = packet_new(SERVER_CMD_SETUP, 256, 256);
        packet_writer_write_uint8(packet, CMD_SETUP_SOUND);
        packet_writer_write_uint8(packet, 1);
        packet_writer_write_uint8(packet, CMD_SETUP_MAPSIZE);
        packet_writer_write_uint8(
            packet,
            MAP_LOOK_TO_WIRE_SIZE(setting_get_int(OPT_CAT_MAP, OPT_MAP_WIDTH)));
        packet_writer_write_uint8(
            packet,
            MAP_LOOK_TO_WIRE_SIZE(setting_get_int(OPT_CAT_MAP, OPT_MAP_HEIGHT)));
        packet_writer_write_uint8(packet, CMD_SETUP_DATA_URL);
        packet_writer_write_cstring(packet, "");
        if (cpl.server_socket_version >= ASSET_TRANSPORT_SOCKET_VERSION) {
            packet_writer_write_uint8(packet, CMD_SETUP_ASSET_TRANSPORT);
        }
        socket_connection_mode_t connection_mode;
        if (client_socket_connection_mode(&connection_mode)) {
            packet_writer_write_uint8(packet, CMD_SETUP_CONNECTION_MODE);
            packet_writer_write_uint8(packet, connection_mode);
        }
        socket_send_packet(packet);

        cpl.state = ST_WAITSETUP;
    } else if (cpl.state == ST_REQUEST_FILES_LISTING) {
        /* Retrieve the server files listing. */
        server_files_listing_retrieve();
        /* Load up the existing server files. */
        server_files_load(0);
        cpl.state = ST_WAITREQUEST_FILES_LISTING;
    } else if (cpl.state == ST_WAITREQUEST_FILES_LISTING) {
        if (server_files_listing_processed()) {
            cpl.state = ST_REQUEST_FILES;
        }
    } else if (cpl.state == ST_REQUEST_FILES) {
        if (server_files_processed()) {
            server_files_load(1);
            cpl.state = ST_LOGIN;
        }
    } else if (cpl.state == ST_WAITFORPLAY) {
        clear_map(true);
    }

    return 1;
}

/**
 * Play various action sounds.
 */
static void play_action_sounds(void) {
    if (cpl.warn_statdown) {
        sound_play_effect("warning_statdown.ogg", 100);
        cpl.warn_statdown = 0;
    }

    if (cpl.warn_statup) {
        sound_play_effect("warning_statup.ogg", 100);
        cpl.warn_statup = 0;
    }

    if (cpl.warn_hp) {
        if (cpl.warn_hp == 2) {
            sound_play_effect("warning_hp2.ogg", 100);
        } else {
            sound_play_effect("warning_hp.ogg", 100);
        }

        cpl.warn_hp = 0;
    }
}

/**
 * List video modes available.
 */
void list_vid_modes(void) {
    if (SDL_GetPrimaryDisplay() == 0) {
        LOG(ERROR, "No video modes available!");
        exit(1);
    }
}

/**
 * Hook for detecting background music changes.
 */
static void sound_background_hook(void) {
    WIDGET_REDRAW_ALL(MPLAYER_ID);
}

/** How the main loop paces the window right now. */
static window_pace_t window_pace(void) {
    return window_pace_from_flags(SDL_GetWindowFlags(ScreenWindow), live_movement_enabled());
}

/** Whether the window is visible, so the game animates and presents. A
 * window behind another application keeps running at its background cap. */
static bool window_presents(void) {
    return window_pace_presents(window_pace());
}

typedef struct presentation_clock {
    uint32_t tick;
    uint32_t wall_tick;
    bool active;
} presentation_clock_t;

static presentation_clock_t presentation_clock_start(uint32_t wall_tick, bool active) {
    return (presentation_clock_t){.tick = wall_tick, .wall_tick = wall_tick, .active = active};
}

/** Advance only the interval that began while presentation was active. */
static void presentation_clock_step(presentation_clock_t *clock, uint32_t wall_tick, bool active) {
    if (clock->active) {
        clock->tick += wall_tick - clock->wall_tick;
    }
    clock->wall_tick = wall_tick;
    clock->active = active;
}

#ifdef ATRINIK_WIDGET_TESTS
static bool presentation_clock_suspend_test(void) {
    presentation_clock_t clock = presentation_clock_start(500, true);
    presentation_clock_step(&clock, 600, false);
    bool success = clock.tick == 600;
    presentation_clock_step(&clock, 5000, true);
    success = success && clock.tick == 600;
    presentation_clock_step(&clock, 5050, true);
    success = success && clock.tick == 650;
    /* Losing input focus keeps a visible window presenting, in normal play
     * and under a live movement diagnostic; only minimizing suspends it. */
    for (int diagnostic = 0; diagnostic <= 1; diagnostic++) {
        clock = presentation_clock_start(
            500,
            window_pace_presents(window_pace_from_flags(SDL_WINDOW_INPUT_FOCUS, diagnostic)));
        presentation_clock_step(&clock,
                                600,
                                window_pace_presents(window_pace_from_flags(0, diagnostic)));
        presentation_clock_step(&clock,
                                900,
                                window_pace_presents(window_pace_from_flags(0, diagnostic)));
        success = success && clock.tick == 900;
        presentation_clock_step(
            &clock,
            1000,
            window_pace_presents(window_pace_from_flags(SDL_WINDOW_MINIMIZED, diagnostic)));
        presentation_clock_step(&clock,
                                5000,
                                window_pace_presents(window_pace_from_flags(0, diagnostic)));
        success = success && clock.tick == 1000;
    }
    return success;
}
#endif

/** Release one connect field, cleansing the password slot. */
static void clioption_connect_value_clear(size_t index) {
    HARD_ASSERT(index < arraysize(clioption_settings.connect));

    if (clioption_settings.connect[index] == NULL) {
        return;
    }
    if (index == 2) {
        OPENSSL_cleanse(clioption_settings.connect[index],
                        strlen(clioption_settings.connect[index]) + 1U);
    }
    free(clioption_settings.connect[index]);
    clioption_settings.connect[index] = NULL;
}

void clioption_settings_deinit(void) {
    size_t i;

    for (i = 0; i < clioption_settings.servers_num; i++) {
        free(clioption_settings.servers[i]);
    }

    free(clioption_settings.servers);

    client_metaserver_options_deinit(&clioption_settings.metaservers);

    for (i = 0; i < arraysize(clioption_settings.connect); i++) {
        clioption_connect_value_clear(i);
    }
    clioption_connect_password_file_loaded = false;

    free(clioption_settings.game_news_url);

    client_stun_config_deinit(&clioption_settings.stun);
}

/**
 * Description of the --server command.
 */
static const char *const clioptions_option_server_desc =
    "Adds a server to the list of servers.\n\n"
    "Usage:\n"
    " --server=\"HOST PORT QUIC_SHA256\"\n\n"
    "Use the server's UDP port and 64-character certificate SHA-256 fingerprint.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_server(const char *arg, char **errmsg) {
    clioption_settings.servers = xreallocarray(clioption_settings.servers,
                                               clioption_settings.servers_num + 1,
                                               sizeof(*clioption_settings.servers));
    clioption_settings.servers[clioption_settings.servers_num] = xstrdup(arg);
    clioption_settings.servers_num++;
    return true;
}

/**
 * Description of the --metaserver command.
 */
static const char *const clioptions_option_metaserver_desc =
    "Adds a static directory, rendezvous service, and access service to the list tried.\n\n"
    "Usage:\n"
    " --metaserver=\"https://classic.meta.example/index.xml "
    "https://rendezvous.meta.example/v1/classic https://access.meta.example\"";

/** @copydoc clioptions_handler_func */
static bool clioptions_option_metaserver(const char *arg, char **errmsg) {
    return client_metaserver_options_parse(&clioption_settings.metaservers, arg, errmsg);
}

/**
 * Description of the --connect command.
 */
static const char *const clioptions_option_connect_desc =
    "Automatically connects to a server.\n\n"
    "Usage:\n"
    " --connect=<server>:<account>:<password>:<character>\n\n"
    "Everything past the server is optional; you could for example only specify "
    "the account, or specify everything but leave the password field empty to "
    "still get a prompt for the password but still select the character "
    "automatically.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_connect(const char *arg, char **errmsg) {
    char *cp = xstrdup(arg);
    char *cps[4];
    size_t num = string_split(cp, cps, arraysize(cps), ':');

    bool preserve_file_password =
        clioption_connect_password_file_loaded && (num <= 2 || *cps[2] == '\0');

    for (size_t i = 0; i < arraysize(clioption_settings.connect); i++) {
        if (i == 2 && preserve_file_password) {
            continue;
        }
        clioption_connect_value_clear(i);
    }

    if (!preserve_file_password) {
        clioption_connect_password_file_loaded = false;
    }

    for (size_t i = 0; i < num; i++) {
        if (*cps[i] == '\0') {
            continue;
        }

        clioption_settings.connect[i] = xstrdup(cps[i]);
    }

    free(cp);
    return true;
}

/**
 * Description of the --connect_password_file command.
 */
static const char *const clioptions_option_connect_password_file_desc =
    "Read the account password for --connect from a protected file.";

/** @copydoc clioptions_handler_func */
static bool clioptions_option_connect_password_file(const char *arg, char **errmsg) {
    char password[MAX_BUF];
    bool permissive_mode;
    path_secret_error_t error = path_read_secret(arg, VS(password), &permissive_mode);
    if (error != PATH_SECRET_OK) {
        string_fmt(*errmsg,
                   "Cannot use connect password file %s: %s",
                   arg,
                   path_secret_error_string(error));
        OPENSSL_cleanse(password, sizeof(password));
        return false;
    }
    if (permissive_mode) {
        *errmsg = xstrdup("Connect password file must be readable only by the owner (mode 0600)");
        OPENSSL_cleanse(password, sizeof(password));
        return false;
    }

    clioption_connect_value_clear(2);
    clioption_settings.connect[2] = xstrdup(password);
    clioption_connect_password_file_loaded = true;
    OPENSSL_cleanse(password, sizeof(password));
    return true;
}

static const char *const clioptions_option_stun_server_desc =
    "STUN endpoint used for direct rendezvous, or 'off' (default: " CLIENT_STUN_DEFAULT_ENDPOINT
    ").";

static bool clioptions_option_stun_server(const char *arg, char **errmsg) {
    return client_stun_config_set(&clioption_settings.stun, arg, errmsg);
}

/**
 * Description of the --nometa command.
 */
static const char *clioptions_option_nometa_desc =
    "Disable metaserver access and discard previously configured endpoints.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_nometa(const char *arg, char **errmsg) {
    client_metaserver_options_disable(&clioption_settings.metaservers);
    return true;
}

/**
 * Description of the --text_debug command.
 */
static const char *clioptions_option_text_debug_desc =
    "Enable text API debugging (shows bounding boxes for text that uses them).";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_text_debug(const char *arg, char **errmsg) {
    text_enable_debug();
    return true;
}

/**
 * Description of the --widget_render_debug command.
 */
static const char *clioptions_option_widget_render_debug_desc =
    "Enable widget rendering debugging (highlights widgets whenever they get "
    "re-rendered).";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_widget_render_debug(const char *arg, char **errmsg) {
    widget_render_enable_debug();
    return true;
}

/**
 * Description of the --game_news_url command.
 */
static const char *clioptions_option_game_news_url_desc =
    "Sets the game news URL. Typically this doesn't need to be changed.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_game_news_url(const char *arg, char **errmsg) {
    free(clioption_settings.game_news_url);
    clioption_settings.game_news_url = strcasecmp(arg, "off") == 0 ? NULL : xstrdup(arg);
    return true;
}

/**
 * Description of the --reconnect command.
 */
static const char *clioptions_option_reconnect_desc =
    "On disconnect, will automatically attempt to reconnect to the "
    "server/account/etc as specified with --connect.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_reconnect(const char *arg, char **errmsg) {
    clioption_settings.reconnect = 1;
    return true;
}

static char *live_route_path;
static char *live_report_path;
static char *live_initial_capture_path;
static char *live_final_capture_path;
static char *live_lighting_phase;

static bool clioption_recording_invalid;

static bool clioptions_option_record_video(const char *arg, char **errmsg) {
    if (!video_recording_start(arg)) {
        clioption_recording_invalid = true;
        *errmsg = xstrdup(SDL_GetError());
        return false;
    }
    return true;
}

static bool clioptions_option_live_route(const char *arg, char **errmsg) {
    if (live_route_path != NULL || arg[0] != '/') {
        *errmsg = xstrdup("Live route requires one absolute path");
        return false;
    }
    live_route_path = xstrdup(arg);
    return true;
}

static bool clioptions_option_live_report(const char *arg, char **errmsg) {
    if (live_report_path != NULL || arg[0] != '/') {
        *errmsg = xstrdup("Live report requires one absolute path");
        return false;
    }
    live_report_path = xstrdup(arg);
    return true;
}

static bool clioptions_option_live_initial_capture(const char *arg, char **errmsg) {
    if (live_initial_capture_path != NULL || arg[0] != '/') {
        *errmsg = xstrdup("Initial capture requires one absolute path");
        return false;
    }
    live_initial_capture_path = xstrdup(arg);
    return true;
}

static bool clioptions_option_live_final_capture(const char *arg, char **errmsg) {
    if (live_final_capture_path != NULL || arg[0] != '/') {
        *errmsg = xstrdup("Final capture requires one absolute path");
        return false;
    }
    live_final_capture_path = xstrdup(arg);
    return true;
}

static bool clioptions_option_live_lighting_phase(const char *arg, char **errmsg) {
    if (live_lighting_phase != NULL || (strcmp(arg, "day") != 0 && strcmp(arg, "new-moon") != 0 &&
                                        strcmp(arg, "full-moon") != 0)) {
        *errmsg = xstrdup("Lighting phase must be day, new-moon, or full-moon");
        return false;
    }
    live_lighting_phase = xstrdup(arg);
    return true;
}

static bool gpu_renderer_recovery_apply_window(void *userdata) {
    (void)userdata;
    return resize_window_recovery_apply();
}

static bool gpu_renderer_recovery_republish(void *userdata) {
    (void)userdata;
    if (client_socket_shutdown_pending()) {
        SDL_SetError("connection closed before GPU recovery republish");
        return false;
    }
    if (map_state_transaction_active() || MapData.continuation.pending) {
        socket_command_map_abort_pending();
    }
    if (!client_command_retry_deferred() || !connection_preference_recover()) {
        return false;
    }
    map_redraw_request(MAP_REDRAW_REASON_EXTERNAL);
    minimap_redraw_force();
    widget_redraw_everything();
    popup_redraw_all();

    /* Recovery composes a new frame and may consume the last pending redraw.
     * Track privacy throughout composition, including private UI loaded by it. */
    capture_privacy_frame_begin(book_sensitive_active());
    if (!gpu_renderer_begin_frame()) {
        capture_privacy_frame_end(false);
        return false;
    }
    uint64_t gpu_ui_started = gpu_renderer_timing_begin();
    if (cpl.state <= ST_WAITFORPLAY) {
        intro_show();
    } else if (cpl.state == ST_PLAY) {
        process_widgets(1);
    }
    popup_render_all();
    tooltip_show();
    if (event_dragging_check()) {
        int mx, my;
        mouse_get_state(&mx, &my);
        object_show_centered(OfflineRenderSurface,
                             object_find(cpl.dragging_tag),
                             mx,
                             my,
                             INVENTORY_ICON_SIZE,
                             INVENTORY_ICON_SIZE,
                             false);
    }
    if (cpl.state == ST_PLAY) {
        map_draw_pointer_overlay();
    }
    if (!setting_get_int(OPT_CAT_CLIENT, OPT_SYSTEM_CURSOR) && cursor_x != -1 && cursor_y != -1 &&
        SDL_GetWindowFlags(ScreenWindow) & SDL_WINDOW_MOUSE_FOCUS) {
        surface_show(OfflineRenderSurface,
                     cursor_x - texture_surface(cursor_texture)->w / 2,
                     cursor_y - texture_surface(cursor_texture)->h / 2,
                     NULL,
                     texture_surface(cursor_texture));
    }
    gpu_renderer_timing_end(GPU_RENDERER_TIMING_UI, gpu_ui_started);
    if (!gpu_renderer_frame_valid()) {
        capture_privacy_frame_end(false);
        return false;
    }
    if (client_socket_shutdown_pending()) {
        SDL_SetError("connection closed during GPU recovery republish");
        capture_privacy_frame_end(false);
        return false;
    }
    bool presented = gpu_renderer_present();
    capture_privacy_frame_end(presented);
    map_benchmark_statistics_present(presented);
    return presented;
}

#ifdef ATRINIK_WIDGET_TESTS
bool gpu_renderer_recovery_republish_test(void) {
    return gpu_renderer_recovery_republish(NULL);
}
#endif

static bool gpu_renderer_recover_frame(unsigned int *attempts,
                                       const char *context,
                                       const gpu_renderer_recreation_diagnostic_t *consumed) {
    shared_chat_pilot_invalidate();
    capture_privacy_block();
    HARD_ASSERT(attempts != NULL);
    HARD_ASSERT(context != NULL);
    char error_snapshot[256];
    snprintf(error_snapshot, sizeof(error_snapshot), "%s", SDL_GetError());
    gpu_renderer_recreation_diagnostic_t diagnostic = {0};
    if (consumed != NULL) {
        diagnostic = *consumed;
    } else {
        (void)gpu_renderer_recreation_take_diagnostic(&diagnostic);
    }
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(ScreenWindow, &width, &height);
    if (!live_movement_renderer_recovery(context,
                                         &diagnostic,
                                         error_snapshot,
                                         SDL_GetWindowFlags(ScreenWindow),
                                         width,
                                         height)) {
        return false;
    }

    char backend_name[32];
    char gpu_name[256];
    char driver[256];
    snprintf(backend_name, sizeof(backend_name), "%s", gpu_renderer_backend());
    snprintf(gpu_name, sizeof(gpu_name), "%s", gpu_renderer_device_name());
    snprintf(driver,
             sizeof(driver),
             "%s %s",
             gpu_renderer_driver_name(),
             gpu_renderer_driver_version());

    if (gpu_renderer_recover_and_republish(ScreenWindow,
                                           attempts,
                                           false,
                                           gpu_renderer_recovery_apply_window,
                                           gpu_renderer_recovery_republish,
                                           NULL)) {
        /* The complete republished frame ended this failure incident. A later
         * independent device/window failure receives its own bounded attempt. */
        *attempts = 0;
        return true;
    }

    if (client_socket_shutdown_pending()) {
        *attempts = 0;
        return true;
    }

    char message[HUGE_BUF];
    snprintf(message,
             sizeof(message),
             "The GPU renderer could not recover after %s.\n\n"
             "Backend: %s\nDevice: %s\nDriver: %s\nError: %s",
             context,
             backend_name[0] != '\0' ? backend_name : "unavailable",
             gpu_name[0] != '\0' ? gpu_name : "unavailable",
             driver[0] != '\0' ? driver : "unavailable",
             SDL_GetError());
    LOG(ERROR, "%s", message);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                             "Atrinik GPU renderer failure",
                             message,
                             ScreenWindow);
    return false;
}

#ifdef ATRINIK_WIDGET_TESTS
static bool client_book_edit_lifecycle_test(void) {
    /* These cases call the actual production transport lifecycle, including
     * the no-socket and mutex-backed paths that Logout can encounter. */
    for (unsigned int route = 0; route < 7; route++) {
        if (!book_edit_test_seed_draft()) {
            return false;
        }
        cpl.state = ST_STARTCONNECT; /* Logout bypasses the ST_START fallback. */
        capture_privacy_block();
        switch (route) {
            case 0:
                client_socket_close(&csocket);
                break;
            case 1:
                client_socket_shutdown_test_set(false);
                client_socket_close(&csocket);
                break;
            case 2:
                client_socket_request_shutdown();
                break;
            case 3:
                client_socket_shutdown_test_set(false);
                client_socket_request_shutdown();
                break;
            case 4:
                if (!client_command_queue_initialize()) {
                    return false;
                }
                client_socket_shutdown_test_set(true);
                if (!handle_socket_shutdown()) {
                    return false;
                }
                break;
            case 5:
                client_socket_deinitialize();
                break;
            case 6: {
                server_struct server = {0};
                server_struct *saved_server = selected_server;
                selected_server = &server;
                /* Non-NULL malformed fingerprint is rejected by the transport
                 * before discovery, DNS or socket creation in every build. */
                bool opened = client_socket_open(&csocket, "unused.invalid", 1, "invalid",
                                                 SOCKET_CONNECTION_PREFERENCE_AUTO);
                selected_server = saved_server;
                if (opened) {
                    return false;
                }
                break;
            }
        }
        const book_edit_model_t empty = {0};
        if (memcmp(book_edit_test_model(), &empty, sizeof(empty)) != 0 ||
            cpl.state != ST_STARTCONNECT || capture_privacy_allowed(false)) {
            return false;
        }
        capture_privacy_frame_begin(false);
        capture_privacy_frame_end(false);
        if (capture_privacy_allowed(false)) {
            return false;
        }
        capture_privacy_frame_begin(false);
        capture_privacy_frame_end(true);
        if (!capture_privacy_allowed(false)) {
            return false;
        }
        client_socket_deinitialize();
    }
    return true;
}

static bool client_access_lifecycle_test(void) {
    static const char ordinary[] = "ordinary retained book";
    static const char private_result[] =
        "{\"operation\":\"issue\",\"code\":\"0123456789ABCDEF\"}";

    capture_privacy_frame_begin(false);
    capture_privacy_frame_end(true);
    if (!book_test_state_seed(ordinary, false)) {
        return false;
    }
    client_access_admin_reset();
    bool ordinary_preserved =
        book_test_content_retained() && !book_test_clear_was_observed() &&
        capture_privacy_allowed(book_sensitive_active());
    book_test_state_discard();

    if (!book_test_state_seed(private_result, true)) {
        return false;
    }
    bool retained_denied = book_sensitive_active() &&
                           !capture_privacy_allowed(book_sensitive_active());
    capture_privacy_frame_begin(book_sensitive_active());
    client_access_admin_reset();
    capture_privacy_frame_end(true);
    bool reset_cleared =
        !book_test_content_retained() && book_test_clear_was_observed() &&
        !capture_privacy_allowed(book_sensitive_active());

    if (!book_test_state_seed(private_result, true)) {
        return false;
    }
    uint8_t empty_characters = 0;
    cpl.state = ST_PLAY;
    socket_command_characters(&empty_characters, 0, 0);
    bool characters_cleared = !book_test_content_retained() &&
                              book_test_clear_was_observed() && cpl.state == ST_LOGIN;
    book_test_state_discard();

    bool closed_denied = !capture_privacy_allowed(book_sensitive_active());
    capture_privacy_frame_begin(false);
    capture_privacy_frame_end(false);
    bool failed_denied = !capture_privacy_allowed(book_sensitive_active());
    capture_privacy_frame_begin(false);
    capture_privacy_frame_end(true);
    return ordinary_preserved && retained_denied && reset_cleared && characters_cleared &&
           closed_denied && failed_denied && capture_privacy_allowed(book_sensitive_active());
}
#endif

/**
 * The main function.
 * @param argc
 * Number of arguments.
 * @param argv[]
 * Arguments.
 * @return
 * 0
 */
int main(int argc, char *argv[]) {
    /* Encoder children never initialize config, credentials, networking or GPU. */
    if (argc == 3 && strcmp(argv[1], "--video-encoder") == 0) {
        return video_encoder_main(argv[2]);
    }
    char *path;
    int done = 0, update, frames;
    int old_cursor_x = -1, old_cursor_y = -1;
    unsigned int gpu_recovery_attempts = 0;
    bool gameplay_frame_presented_logged = false;
    uint32_t anim_tick, frame_start_time, elapsed_time, fps_limit, last_frame_ticks;
    presentation_clock_t presentation_clock;
    int fps_limits[] = {30, 60, 120, 0};

    toolkit_import(signals);
    signals_enable_graceful_termination();
    signals_set_traceback_prefix(EXECUTABLE);

    toolkit_import(binreloc);
    toolkit_import(clioptions);
    toolkit_import(colorspace);
    toolkit_import(curl);
    toolkit_import(datetime);
    toolkit_import(logger);
    toolkit_import(math);
    toolkit_import(packet);
    toolkit_import(socket);
    toolkit_import(string);
    toolkit_import(stringbuffer);

    path_fopen = client_fopen_wrapper;

#ifdef ATRINIK_WIDGET_TESTS
    if (argc == 3 && strcmp(argv[1], "--gpu-player-view") == 0) {
        return gpu_player_view_main(argc - 1, &argv[1]);
    }
    if (argc == 4 && strcmp(argv[1], "--gpu-player-view-benchmark") == 0) {
        return gpu_player_view_main(argc - 1, &argv[1]);
    }
    if (argc == 3 && strcmp(argv[1], "--gpu-player-view-lifecycle") == 0) {
        return gpu_player_view_main(argc - 1, &argv[1]);
    }

    if (argc == 2 && strcmp(argv[1], "--region-exploration-test") == 0) {
        return region_map_exploration_test() ? 0 : 1;
    }
    if (argc == 2 && strcmp(argv[1], "--access-lifecycle-test") == 0) {
        return client_access_lifecycle_test() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 2 && strcmp(argv[1], "--book-edit-lifecycle-test") == 0) {
        return client_book_edit_lifecycle_test() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 3 && strcmp(argv[1], "--command-log-test") == 0) {
        return client_command_log_test(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 2 && strcmp(argv[1], "--map-state-test") == 0) {
        bool sparse = widget_map_sparse_state_test();
        bool transaction = widget_map_transaction_abort_test();
        bool capacity = widget_map_light_keyframe_capacity_test();
        bool temporal = widget_map_temporal_lighting_test();
        bool diagnostic = widget_map_lighting_diagnostic_test();
        bool client_lighting = widget_map_client_lighting_state_test();
        bool projection = widget_map_projection_contract_test();
        bool descriptor = socket_command_map_timed_light_same_test();
        bool continuation = socket_command_map_continuation_transaction_test();
        bool clock_suspend = presentation_clock_suspend_test();
        if (!(sparse && transaction && capacity && temporal && diagnostic && client_lighting &&
              projection && descriptor && continuation && clock_suspend)) {
            fprintf(
                stderr,
                "map state test failed: sparse=%d transaction=%d capacity=%d temporal=%d "
                "diagnostic=%d client-lighting=%d projection=%d descriptor=%d continuation=%d "
                "presentation-clock=%d\n",
                sparse,
                transaction,
                capacity,
                temporal,
                diagnostic,
                client_lighting,
                projection,
                descriptor,
                continuation,
                clock_suspend);
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }

    if (argc == 2 && strcmp(argv[1], "--help-parser-test") == 0) {
        return hfiles_parser_test() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 3 && strcmp(argv[1], "--text-glyph-cache-test") == 0) {
        if (!TTF_Init()) {
            fprintf(stderr, "glyph cache test: %s\n", SDL_GetError());
            return EXIT_FAILURE;
        }
        bool bounded = text_test_glyph_cache_bounded(argv[2]);
        TTF_Quit();
        return bounded ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 4 && strcmp(argv[1], "--widget-priority-test") == 0) {
        return widget_priority_integration_test(argv[2], argv[3]);
    }
#endif

#ifdef ATRINIK_SOUND_TESTS
    if (argc == 3 && strcmp(argv[1], "--sound-test") == 0) {
        return sound_test_main(argv[2]);
    }
#endif

    char version[MAX_BUF];
    package_get_version_full(VS(version));

    /* Store user agent for cURL, including if this is a GNU/Linux build of
     * the client or a Windows one. */
#if defined(WIN32)
    const char *platform = "Win32";
#elif defined(__GNUC__)
    const char *platform = "GNU/Linux";
#else
    const char *platform = "Unknown";
#endif
    StringBuffer *user_agent_builder = stringbuffer_new();
    stringbuffer_append_printf(user_agent_builder,
                               "Atrinik Client (%s)/%s (%d)",
                               platform,
                               version,
                               SOCKET_VERSION);
    char *user_agent = stringbuffer_finish(user_agent_builder);
    curl_set_user_agent(user_agent);
    free(user_agent);

    clioption_t *cli;

    /* Non-argument options */
    CLIOPTIONS_CREATE_ARGUMENT(cli, server, "Add a server to the list");
    CLIOPTIONS_CREATE_ARGUMENT(cli, metaserver, "Add a metaserver to the list");
    CLIOPTIONS_CREATE_ARGUMENT(cli, connect, "Connect to the specified server");
    clioptions_enable_sensitive(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, connect_password_file, "Protected account password file");
    CLIOPTIONS_CREATE_ARGUMENT(cli, game_news_url, "Set game news URL");
    CLIOPTIONS_CREATE_ARGUMENT(cli, stun_server, "Direct rendezvous STUN endpoint");

    /* Argument options*/
    video_recording_initialize(argv[0]);
    cli = clioptions_create("record-video", clioptions_option_record_video);
    clioptions_enable_argument(cli);
    clioptions_set_description(
        cli,
        "PATH",
        "Record gameplay to a new absolute Motion JPEG AVI path; /record stop finishes it.");
    CLIOPTIONS_CREATE(cli, nometa, "Disable querying the metaserver");
    CLIOPTIONS_CREATE(cli, text_debug, "Enable text API debugging");
    CLIOPTIONS_CREATE(cli, widget_render_debug, "Enable widget debugging");
    CLIOPTIONS_CREATE(cli, reconnect, "Reconnect automatically");
    cli = clioptions_create("live-movement-route", clioptions_option_live_route);
    clioptions_enable_argument(cli);
    clioptions_set_description(cli,
                               "Run a bounded live movement route",
                               "Execute an isolated route through normal movement commands.");
    cli = clioptions_create("live-movement-report", clioptions_option_live_report);
    clioptions_enable_argument(cli);
    clioptions_set_description(cli,
                               "Exclusive JSONL report for the live route",
                               "Create a new report of observed arrivals and frame timings.");
    cli =
        clioptions_create("live-movement-initial-capture", clioptions_option_live_initial_capture);
    clioptions_enable_argument(cli);
    clioptions_set_description(cli,
                               "Initial live route diagnostic PNG",
                               "Pair with a final capture in the exclusive report directory.");
    cli = clioptions_create("live-movement-final-capture", clioptions_option_live_final_capture);
    clioptions_enable_argument(cli);
    clioptions_set_description(cli,
                               "Final live route diagnostic PNG",
                               "Pair with an initial capture in the exclusive report directory.");
    cli = clioptions_create("live-movement-lighting-phase", clioptions_option_live_lighting_phase);
    clioptions_enable_argument(cli);
    clioptions_set_description(
        cli,
        "Fixed day, new-moon, or full-moon diagnostic",
        "Requires captures and normal server permission for clock commands.");

    memset(&clioption_settings, 0, sizeof(clioption_settings));
    client_stun_config_init(&clioption_settings.stun);

    path = file_path("client.cfg", "r");
    clioptions_load(path, NULL);
    free(path);
    path = file_path("client-custom.cfg", "r");
    clioptions_load(path, NULL);
    free(path);

    clioptions_parse(argc, argv);
    if (clioption_recording_invalid) {
        return 10;
    }
    bool live_initialized = live_movement_initialize(live_route_path, live_report_path);
    if (live_initialized) {
        live_initialized = live_movement_configure_review(live_report_path,
                                                          live_initial_capture_path,
                                                          live_final_capture_path,
                                                          live_lighting_phase);
    }
    free(live_route_path);
    free(live_report_path);
    free(live_initial_capture_path);
    free(live_final_capture_path);
    free(live_lighting_phase);
    if (!live_initialized) {
        live_movement_abort("invalid or unavailable live review outputs");
        live_movement_close();
        return 8;
    }
    if (live_movement_enabled()) {
        atexit(live_movement_close);
    }

    client_window_title_init(getenv(CLIENT_LAUNCH_LABEL_ENV));

    logger_open_log(LOG_FILE);
    LOG(INFO,
        "Build identity: revision=%s dirty=%s",
        ATRINIK_BENCHMARK_REVISION,
        ATRINIK_BENCHMARK_DIRTY);
    LOG(INFO,
        "Direct rendezvous STUN discovery: %s",
        client_stun_source_name(clioption_settings.stun.source));

    settings_init();
    connection_preferences_init();
    init_game_data();

    if (!SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO)) {
        LOG(ERROR, "Couldn't initialize SDL: %s", SDL_GetError());
        live_movement_abort("SDL initialization failed");
        exit(1);
    }

    /* Start the system after starting SDL */
    video_init();
    system_start();
    rich_presence_init();
    sprite_init_system();
    if (!SDL_StartTextInput(ScreenWindow)) {
        LOG(ERROR, "Could not start text input: %s", SDL_GetError());
    }
    text_init();
    texture_init();
    sound_init();
    cmd_aliases_init();
    keybind_load();
    load_mapdef_dat();
    image_init();
    server_files_init();
    toolkit_widget_init();
    resources_init();

    char buf[HUGE_BUF];
    snprintf((buf), sizeof((buf)), "Welcome to Atrinik version %s", version);
    draw_info(COLOR_HGOLD, buf);

    settings_apply();
    live_movement_ready();
    scrollbar_init();
    button_init();

    atexit(system_end);
    atexit(video_recording_shutdown);

    cursor_texture = texture_get(TEXTURE_TYPE_CLIENT, "cursor_default");

    sound_background_hook_register(sound_background_hook);

    presentation_clock = presentation_clock_start(SDL_GetTicks(), window_presents());
    LastTick = anim_tick = last_frame_ticks = presentation_clock.tick;
    frames = 0;

    while (!done && !signals_termination_requested()) {
        uint64_t profile_frame_started = render_profiler_begin();
        frame_start_time = SDL_GetTicks();

        uint64_t profile_events_started = render_profiler_begin();
        done = Event_PollInputDevice();
        if (done) {
            LOG(INFO, "Client quit event polling completed.");
        }
        render_profiler_end(RENDER_PROFILE_EVENTS, profile_events_started);
        if (done && live_movement_enabled()) {
            live_movement_abort("window close requested");
            break;
        }

        presentation_clock_step(&presentation_clock, SDL_GetTicks(), window_presents());
        LastTick = presentation_clock.tick;

        /* Directory results are published only by the main thread. */
        metaserver_poll();

        /* Screenshot copies complete independently of the render loop. */
        gpu_renderer_readback_poll();

        uint64_t profile_game_started = render_profiler_begin();

        access_resolver_service();
        client_access_admin_update();

        /* Have we been shutdown? */
        if (handle_socket_shutdown()) {
            if (live_movement_enabled()) {
                live_movement_abort("transport disconnected");
                break;
            }
            image_face_requests_clear();
            if (selected_server != NULL) {
                client_access_attempt_clear(&selected_server->access_attempt);
            }
            client_access_admin_reset();
            if (cpl.state != ST_STARTCONNECT) {
                cpl.state = ST_START;
                /* Make sure no popup is visible. */
                popup_destroy_all();
            }

            rich_presence_tick();

            render_profiler_end(RENDER_PROFILE_GAME, profile_game_started);
            render_profiler_end(RENDER_PROFILE_FRAME, profile_frame_started);
            render_profiler_frame_finished(false);
            continue;
        }

        gpu_renderer_recreation_diagnostic_t recreation_diagnostic;
        if (gpu_renderer_recreation_take_diagnostic(&recreation_diagnostic) &&
            !gpu_renderer_recover_frame(&gpu_recovery_attempts,
                                        "a renderer recreation request",
                                        &recreation_diagnostic)) {
            break;
        }

        if (cpl.state > ST_CONNECT) {
            /* Keep the negotiated five-second QUIC idle timeout alive while
             * retaining a short bound on silent peer failure. */
            uint64_t now_us = datetime_monotonic_us();
            client_keepalive_expire(&keepalive_state, now_us);
            if (now_us - last_keepalive_us >
                (uint64_t)SOCKET_QUIC_KEEPALIVE_INTERVAL_MS * UINT64_C(1000)) {
                keepalive_send();
            }

            DoClient();
            image_face_requests_service();
            region_map_exploration_service();
        }

        /* If not connected, walk through connection chain and/or wait for
         * action */
        if (cpl.state != ST_PLAY) {
            if (!game_status_chain()) {
                LOG(ERROR,
                    "Error connecting: cpl.state: %d SocketError: %s "
                    "(%d)",
                    cpl.state,
                    strerror(s_errno),
                    s_errno);
            }
        } else if (window_presents()) {
            if (LastTick - anim_tick > 125) {
                anim_tick = LastTick;
                animate_objects();
                map_animate();
            }

            play_action_sounds();
        }
        if (cpl.state == ST_PLAY && !map_state_transaction_active()) {
            /* Solve the published celestial closure a few milliseconds a
             * frame; a fragment is the smallest unit. Stores are not
             * journaled, so none lands in a cache a MAP2 update may still
             * move or roll back. */
            client_celestial_process(3000);
        }
        rich_presence_tick();
        live_movement_tick();
        if (live_movement_finished()) {
            break;
        }
        render_profiler_end(RENDER_PROFILE_GAME, profile_game_started);

        shared_chat_pilot_sync();
        update = 0;

        if (window_presents()) {
            if (cpl.state == ST_PLAY) {
                if (widgets_need_redraw()) {
                    update = 1;
                } else if (cursor_x != old_cursor_x || cursor_y != old_cursor_y) {
                    update = 1;
                    old_cursor_x = cursor_x;
                    old_cursor_y = cursor_y;
                } else if (event_dragging_need_redraw()) {
                    update = 1;
                } else if (popup_need_redraw()) {
                    update = 1;
                } else if (tooltip_need_redraw()) {
                    update = 1;
                } else if (map_redraw_due() || map_animation_redraw_due() || minimap_redraw_due()) {
                    update = 1;
                } else if (map_anims_need_redraw()) {
                    update = 1;
                }
            } else {
                update = 1;
            }
        }

        if (update) {
            capture_privacy_frame_begin(book_sensitive_active());
        }
        if (update && !gpu_renderer_begin_frame()) {
            capture_privacy_frame_end(false);
            LOG(ERROR, "Could not begin GPU frame: %s", SDL_GetError());
            if (!gpu_renderer_recover_frame(&gpu_recovery_attempts, "beginning a frame", NULL)) {
                break;
            }
            continue;
        }

        uint64_t gpu_ui_started = update ? gpu_renderer_timing_begin() : 0;

        uint64_t profile_widgets_started = render_profiler_begin();
        if (update) {
            if (cpl.state <= ST_WAITFORPLAY) {
                intro_show();
            } else if (cpl.state == ST_PLAY) {
                process_widgets(update);
            }
        }
        render_profiler_end(RENDER_PROFILE_WIDGETS, profile_widgets_started);

        uint64_t profile_overlays_started = render_profiler_begin();
        if (update) {
            popup_render_all();
            tooltip_show();

            /* Show the currently dragged item. */
            if (event_dragging_check()) {
                int mx, my;

                mouse_get_state(&mx, &my);
                object_show_centered(OfflineRenderSurface,
                                     object_find(cpl.dragging_tag),
                                     mx,
                                     my,
                                     INVENTORY_ICON_SIZE,
                                     INVENTORY_ICON_SIZE,
                                     false);
            }
        }
        render_profiler_end(RENDER_PROFILE_OVERLAYS, profile_overlays_started);

        uint64_t profile_pointer_started = render_profiler_begin();
        if (cpl.state == ST_PLAY && update) {
            map_draw_pointer_overlay();
        }
        if (update && !setting_get_int(OPT_CAT_CLIENT, OPT_SYSTEM_CURSOR) && cursor_x != -1 &&
            cursor_y != -1 && SDL_GetWindowFlags(ScreenWindow) & SDL_WINDOW_MOUSE_FOCUS) {
            surface_show(OfflineRenderSurface,
                         cursor_x - texture_surface(cursor_texture)->w / 2,
                         cursor_y - texture_surface(cursor_texture)->h / 2,
                         NULL,
                         texture_surface(cursor_texture));
        }
        if (cpl.state == ST_PLAY && update) {
            old_cursor_x = cursor_x;
            old_cursor_y = cursor_y;
        }
        render_profiler_end(RENDER_PROFILE_POINTER, profile_pointer_started);
        gpu_renderer_timing_end(GPU_RENDERER_TIMING_UI, gpu_ui_started);

        uint64_t profile_maintenance_started = render_profiler_begin();
        texture_gc();
        font_gc();
        sprite_cache_gc();
        render_profiler_end(RENDER_PROFILE_MAINTENANCE, profile_maintenance_started);

        uint64_t profile_present_started = render_profiler_begin();
        bool frame_presented = false;
        if (update) {
            bool presented = gpu_renderer_present();
            shared_chat_pilot_presented(presented);
            frame_presented = presented;
            capture_privacy_frame_end(presented);
            map_benchmark_statistics_present(presented);
            if (!presented) {
                LOG(ERROR, "Could not present the GPU frame: %s", SDL_GetError());
                if (!gpu_renderer_recover_frame(&gpu_recovery_attempts,
                                                "presenting a frame",
                                                NULL)) {
                    done = 1;
                }
            } else {
                gpu_recovery_attempts = 0;
                if (cpl.state == ST_PLAY && !gameplay_frame_presented_logged) {
                    LOG(INFO, "First gameplay frame presented.");
                    gameplay_frame_presented_logged = true;
                }
            }
        }
        render_profiler_end(RENDER_PROFILE_PRESENT, profile_present_started);
        video_recording_frame(cpl.state == ST_PLAY,
                              frame_presented,
                              capture_privacy_allowed(book_sensitive_active()),
                              SDL_GetTicks());
        char recording_notice[4352];
        bool recording_failed;
        if (video_recording_message(recording_notice,
                                    sizeof(recording_notice),
                                    &recording_failed)) {
            if (recording_failed) {
                LOG(ERROR, "%s", recording_notice);
            } else {
                LOG(INFO, "%s", recording_notice);
            }
            draw_info(recording_failed ? COLOR_RED : COLOR_GREEN, recording_notice);
        }

        if (window_presents()) {
            frames++;

            if (LastTick - last_frame_ticks >= 1000) {
                last_frame_ticks = LastTick;
                effect_frames(frames);
                frames = 0;
            }
        }

        elapsed_time = SDL_GetTicks() - frame_start_time;
        fps_limit = fps_limits[setting_get_int(OPT_CAT_CLIENT, OPT_FPS_LIMIT)];

        uint64_t profile_wait_started = render_profiler_begin();
        /* A window behind another application keeps running at a modest
         * cap. A hidden or minimized one still runs ten passes a second,
         * each draining the usual bounded share of queued server commands. */
        uint32_t frame_wait = window_pace_wait_ms(window_pace(), (int)fps_limit, elapsed_time);
        if (frame_wait != 0 && !signals_termination_requested()) {
            SDL_Delay(frame_wait);
        }
        render_profiler_end(RENDER_PROFILE_WAIT, profile_wait_started);
        render_profiler_end(RENDER_PROFILE_FRAME, profile_frame_started);
        render_profiler_frame_finished(update != 0);
        if (live_movement_enabled()) {
            client_keepalive_statistics_t keepalive_statistics;
            client_keepalive_statistics(&keepalive_state, &keepalive_statistics);
            live_movement_frame_finished(frame_presented,
                                         capture_privacy_allowed(book_sensitive_active()),
                                         &keepalive_statistics);
        }
    }

    LOG(INFO, "Client main loop exited.");
    video_recording_shutdown();
    char recording_notice[4352];
    bool recording_failed;
    if (video_recording_message(recording_notice, sizeof(recording_notice), &recording_failed)) {
        if (recording_failed) {
            LOG(ERROR, "%s", recording_notice);
        } else {
            LOG(INFO, "%s", recording_notice);
        }
    }
    live_movement_close();
    int live_status = live_movement_exit_status();
    return live_status != 0 ? live_status : (video_recording_failed() ? 10 : 0);
}
