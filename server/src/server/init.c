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
 * Server initialization.
 */

#include <global.h>
#include <admin_shutdown.h>
#include <access_server.h>
#ifndef WIN32
#include <access_bootstrap.h>
#endif
#include <weather.h>
#include <swap.h>
#include <server_main.h>
#include <region.h>
#include <plugin.h>
#include <los.h>
#include <links.h>
#include <initialization.h>
#include <hiscore.h>
#include <cache.h>
#include <book.h>
#include <animation.h>
#include <account.h>
#include <toolkit/packet.h>
#include <toolkit/string.h>
#include <faction.h>
#include <arch.h>
#include <artifact.h>
#include <ban.h>
#include <loader.h>
#include <player.h>
#include <object_methods.h>
#include <toolkit/clioptions.h>
#include <toolkit/curl.h>
#include <toolkit/metaserver_url.h>
#include <server.h>
#include <metaserver_internal.h>
#include <toolkit/path.h>
#include <resources.h>
#include <content_benchmark.h>
#include <map_geometry.h>
#include <celestial_structure.h>
#include <toolkit/signals.h>
#include <toolkit/console.h>
#include <gameplay_journal.h>
#include <toolkit/datetime.h>
#include <cmake.h>
#include <openssl/crypto.h>
#include <limits.h>

/**
 * The server's settings.
 */
struct settings_struct settings;

/** The shared constants. */
shstr_constants shstr_cons;

/** World's darkness value. */
int world_darkness;

/** Time of day tick. */
unsigned long todtick;

/** The starting map. */
char first_map_path[MAX_BUF];

/** Enter X coordinate on the starting map. */
int first_map_x;

/** Enter Y coordinate on the starting map. */
int first_map_y;

/** Name of the archetype to use for the level up effect. */
#define ARCHETYPE_LEVEL_UP "level_up"

static void init_beforeplay(void);
static void init_dynamic(void);
static void init_clocks(void);
#ifndef WIN32
static int access_state_descriptor = -1;
static int access_generation_descriptor = -1;
#endif
int initialization_data_descriptor(void) {
#ifdef WIN32
    return -1;
#else
    return access_state_descriptor;
#endif
}

static bool removed_httppath_seen;
/* Handler failures do not stop CLI parsing; reject startup even after a valid option. */
static bool oversized_assetspath_seen;

/**
 * Initialize the ::shstr_cons structure.
 */
static void init_strings(void) {
    shstr_cons.none = add_string("none");
    shstr_cons.NONE = add_string("NONE");
    shstr_cons.home = add_string("- home -");
    shstr_cons.force = add_string("force");
    shstr_cons.portal_destination_name = add_string(PORTAL_DESTINATION_NAME);
    shstr_cons.portal_active_name = add_string(PORTAL_ACTIVE_NAME);

    shstr_cons.player_info = add_string("player_info");
    shstr_cons.BANK_GENERAL = add_string("BANK_GENERAL");
    shstr_cons.of_poison = add_string("of poison");
    shstr_cons.of_hideous_poison = add_string("of hideous poison");
    shstr_cons.of_vile_poison = add_string("of vile poison");
}

/**
 * Free the string constants.
 */
void free_strings(void) {
    int nrof_strings = sizeof(shstr_cons) / sizeof(const char *);
    const char **ptr = (const char **)&shstr_cons;
    int i = 0;

    for (i = 0; i < nrof_strings; i++) {
        FREE_ONLY_HASH(ptr[i]);
    }
}

static void console_command_shutdown(const char *params) {
    server_shutdown();
}

static void console_command_config(const char *params) {
    if (params == NULL) {
        LOG(INFO,
            "Usage: 'config <name> = <value>' to write config, "
            "'config <name>' to read config");
        return;
    }

    if (strchr(params, '=') == NULL) {
        const char *value = clioptions_get(params);
        if (value == NULL) {
            LOG(INFO, "No such option: %s", params);
        } else {
            LOG(INFO, "Configuration: %s = %s", params, value);
        }
    } else {
        char *errmsg;
        if (clioptions_load_str(params, &errmsg)) {
            LOG(INFO, "Configuration successful.");
        } else {
            LOG(INFO, "Configuration failed: %s", errmsg != NULL ? errmsg : "<no error message>");
            free(errmsg);
        }
    }
}

/**
 * Dump the active objects list, or just the number of objects on the list.
 *
 * @param params
 * Parameters from the console.
 */
static void console_command_active_objects(const char *params) {
    bool show_list = params != NULL && strcmp(params, "list") == 0;
    if (show_list) {
        LOG(INFO, "=== Active objects list ===");
    }

    uint64_t num = 0;
    for (object *tmp = active_objects; tmp != NULL; tmp = tmp->active_next) {
        num++;
        if (show_list) {
            LOG(INFO, "%s", object_get_str(tmp));
        }
    }

    LOG(INFO, "Total number of active objects: %" PRIu64, num);
}

/**
 * Free all data before exiting.
 */
void cleanup(void) {
    /* Emit each boundary before entering it so an interrupted shutdown still
     * identifies the outstanding owner. No logs may follow toolkit_deinit(),
     * which releases the logger itself. */
#define CLEANUP_STAGE(function)                           \
    do {                                                  \
        LOG(INFO, "Server cleanup stage: %s", #function); \
        function();                                       \
    } while (0)
    CLEANUP_STAGE(admin_shutdown_deinit);
    CLEANUP_STAGE(access_server_deinit);
    CLEANUP_STAGE(cache_remove_all);
    CLEANUP_STAGE(remove_plugins);
    CLEANUP_STAGE(gameplay_journal_deinit);
    CLEANUP_STAGE(player_deinit);
    CLEANUP_STAGE(account_deinit);
    CLEANUP_STAGE(socket_assets_deinit);
    CLEANUP_STAGE(resources_deinit);
    CLEANUP_STAGE(map_geometry_deinit);
    CLEANUP_STAGE(free_all_maps);
    CLEANUP_STAGE(free_style_maps);
    CLEANUP_STAGE(arch_deinit);
    CLEANUP_STAGE(free_all_treasures);
    CLEANUP_STAGE(artifact_deinit);
    CLEANUP_STAGE(free_all_images);
    CLEANUP_STAGE(free_socket_images);
    CLEANUP_STAGE(free_all_readable);
    CLEANUP_STAGE(free_all_anim);
    CLEANUP_STAGE(free_strings);
    CLEANUP_STAGE(race_free);
    CLEANUP_STAGE(regions_free);
    CLEANUP_STAGE(objectlink_deinit);
    CLEANUP_STAGE(object_deinit);
    CLEANUP_STAGE(metaserver_deinit);
    CLEANUP_STAGE(party_deinit);
    LOG(INFO, "Server resources released; deinitializing toolkit.");
#undef CLEANUP_STAGE
    toolkit_deinit();
    free_object_loader();
    free_random_map_loader();
    free_map_header_loader();
    celestial_structure_release_writer_lease();
#ifndef WIN32
    access_state_unlock(access_state_descriptor);
    access_state_descriptor = -1;
    if (access_generation_descriptor >= 0) {
        close(access_generation_descriptor);
        access_generation_descriptor = -1;
    }
#endif
}

/**
 * Description of the --unit command.
 */
static const char *clioptions_option_unit_desc =
    "Runs the unit tests. Resulting logs will be stored in 'tests/**/*.out', with "
    "XML results in 'tests/**/*.xml'.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_unit(const char *arg, char **errmsg) {
    settings.unit_tests = 1;
    return true;
}

/**
 * Description of the --plugin_unit command.
 */
static const char *clioptions_option_plugin_unit_desc =
    "Runs the plugin unit tests. Resulting XMLs will be stored in "
    "'tests/unit/plugins/**/*.xml'.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_plugin_unit(const char *arg, char **errmsg) {
    settings.plugin_unit_tests = 1;

    if (arg != NULL) {
        snprintf((settings.plugin_unit_test), sizeof((settings.plugin_unit_test)), "%s", arg);
    }

    return true;
}

/**
 * Description of the --worldmaker command.
 */
static const char *clioptions_option_worldmaker_desc =
    "Generates the region maps using the world maker module.\n\n"
    "This should be done before starting up production servers.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_worldmaker(const char *arg, char **errmsg) {
    settings.world_maker = 1;
    return true;
}

static const char *clioptions_option_provision_scenario_desc =
    "Provisions one local test account and character, then exits.";
static bool clioptions_option_provision_scenario(const char *arg, char **errmsg) {
    settings.provision_scenario = true;
    return true;
}

static const char *clioptions_option_provision_account_desc =
    "Account name for --provision_scenario.";
static bool clioptions_option_provision_account(const char *arg, char **errmsg) {
    snprintf((settings.provision_account), sizeof((settings.provision_account)), "%s", arg);
    return true;
}

static const char *clioptions_option_provision_character_desc =
    "Character name for --provision_scenario.";
static bool clioptions_option_provision_character(const char *arg, char **errmsg) {
    snprintf((settings.provision_character), sizeof((settings.provision_character)), "%s", arg);
    return true;
}

static const char *clioptions_option_provision_archetype_desc =
    "Player archetype for --provision_scenario.";
static bool clioptions_option_provision_archetype(const char *arg, char **errmsg) {
    snprintf((settings.provision_archetype), sizeof((settings.provision_archetype)), "%s", arg);
    return true;
}

static const char *clioptions_option_provision_preset_desc =
    "Server-owned deterministic preset for --provision_scenario.";
static bool clioptions_option_provision_preset(const char *arg, char **errmsg) {
    snprintf((settings.provision_preset), sizeof((settings.provision_preset)), "%s", arg);
    return true;
}

static const char *clioptions_option_provision_password_file_desc =
    "Protected password file for --provision_scenario.";
static bool clioptions_option_provision_password_file(const char *arg, char **errmsg) {
    snprintf((settings.provision_password_file), sizeof((settings.provision_password_file)), "%s", arg);
    return true;
}

static const char *clioptions_option_content_benchmark_desc =
    "Runs the offline authored-content benchmark for comma-separated logical map IDs, then exits.";
static bool clioptions_option_content_benchmark(const char *arg, char **errmsg) {
    if (settings.celestial_inventory ||
        strcmp(settings.content_benchmark_maps, "brynknot-v1") == 0 ||
        strcmp(settings.content_benchmark_maps, CONTENT_BENCHMARK_MAP_GEOMETRY) == 0) {
        string_fmt(*errmsg, "%s", "Offline content modes are exclusive");
        return false;
    }
    if (!content_benchmark_maps_valid(arg)) {
        string_fmt(*errmsg,
                   "%s",
                   "Expected 1-16 unique, canonical logical map IDs separated by commas");
        return false;
    }

    settings.content_benchmark = true;
    snprintf((settings.content_benchmark_maps), sizeof((settings.content_benchmark_maps)), "%s", arg);
    return true;
}

/* Route stdout is a strict framed XML artifact; retain diagnostics separately. */
static void content_route_log_stderr(const char *message) {
    fputs(message, stderr);
    fflush(stderr);
}

static const char *clioptions_option_content_benchmark_route_desc =
    "Exports the fixed offline authoritative brynknot-v1 walking route, then exits.";
static bool clioptions_option_content_benchmark_route(const char *arg, char **errmsg) {
    if (strcmp(arg, "brynknot-v1") != 0 || settings.content_benchmark ||
        settings.celestial_inventory) {
        string_fmt(*errmsg, "%s", "Expected exclusive offline route mode brynknot-v1");
        return false;
    }
    settings.content_benchmark = true;
    snprintf((settings.content_benchmark_maps), sizeof((settings.content_benchmark_maps)), "%s", arg);
    logger_set_print_func(content_route_log_stderr);
    return true;
}

static const char *clioptions_option_map_geometry_check_desc =
    "Compares the geometry of every map file with the loaded map, prints sizes and times, then "
    "exits.";
static bool clioptions_option_map_geometry_check(const char *arg, char **errmsg) {
    if (settings.content_benchmark || settings.celestial_inventory) {
        string_fmt(*errmsg, "%s", "--map_geometry_check is exclusive with other offline modes");
        return false;
    }
    settings.content_benchmark = true;
    snprintf(VS(settings.content_benchmark_maps), "%s", CONTENT_BENCHMARK_MAP_GEOMETRY);
    return true;
}

static const char *clioptions_option_content_benchmark_iterations_desc =
    "Number of samples per map for --content_benchmark (1-100).";
static bool clioptions_option_content_benchmark_iterations(const char *arg, char **errmsg) {
    uint64_t value;
    if (!string_parse_uint64(arg, 10, 1, 100, &value)) {
        string_fmt(*errmsg, "%s is an invalid benchmark iteration count, must be 1-100", arg);
        return false;
    }

    settings.content_benchmark_iterations = (uint16_t)value;
    return true;
}

static const char *clioptions_option_celestial_inventory_desc =
    "Prints a bounded read-only celestial-v1 inventory for comma-separated logical map IDs.";
static bool clioptions_option_celestial_inventory(const char *arg, char **errmsg) {
    if (settings.content_benchmark) {
        string_fmt(*errmsg, "%s", "--celestial_inventory and --content_benchmark are exclusive");
        return false;
    }
    if (!celestial_structure_inventory_maps_valid(arg)) {
        string_fmt(*errmsg,
                   "%s",
                   "Expected 1-16 unique canonical logical map IDs separated by commas");
        return false;
    }
    settings.celestial_inventory = true;
    snprintf((settings.celestial_inventory_maps), sizeof((settings.celestial_inventory_maps)), "%s", arg);
    return true;
}

static const char *clioptions_option_celestial_inventory_limit_desc =
    "Maximum records per map for --celestial_inventory (1-65535).";
static bool clioptions_option_celestial_inventory_limit(const char *arg, char **errmsg) {
    uint64_t value;
    if (!string_parse_uint64(arg, 10, 1, UINT16_MAX, &value)) {
        string_fmt(*errmsg, "%s is an invalid celestial inventory limit, must be 1-65535", arg);
        return false;
    }
    settings.celestial_inventory_limit = (uint16_t)value;
    return true;
}

/**
 * Description of the --no_console command.
 */
static const char *clioptions_option_admin_shutdown_socket_desc =
    "Opt-in Linux root-only local shutdown socket (absolute path in a private directory).";
static bool clioptions_option_admin_shutdown_socket(const char *arg, char **errmsg) {
    if (arg[0] != '/' || strlen(arg) >= sizeof(settings.admin_shutdown_socket)) {
        string_fmt(*errmsg, "%s", "Expected an absolute local socket path shorter than 108 bytes");
        return false;
    }
#ifndef __linux__
    string_fmt(*errmsg, "%s", "Local administrative shutdown is supported only on Linux");
    return false;
#else
    snprintf((settings.admin_shutdown_socket), sizeof((settings.admin_shutdown_socket)), "%s", arg);
    return true;
#endif
}

static const char *clioptions_option_no_console_desc =
    "Disables the interactive console. Useful when debugging or "
    "running the server non-interactively.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_no_console(const char *arg, char **errmsg) {
    settings.no_console = true;
    return true;
}

/**
 * Description of the --version command.
 */
static const char *clioptions_option_version_desc = "Displays the server version and exits.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_version(const char *arg, char **errmsg) {
    version(NULL);
    exit(0);

    /* Not reached */
    return true;
}

/**
 * Description of the --port_quic command.
 */
static const char *clioptions_option_port_quic_desc =
    "Sets the UDP port used for direct QUIC connections. Set to zero to disable.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_port_quic(const char *arg, char **errmsg) {
    uint64_t val;
    if (!string_parse_uint64(arg, 10, 0, UINT16_MAX, &val)) {
        string_fmt(*errmsg, "%s is an invalid port number, must be 0-%d", arg, UINT16_MAX);
        return false;
    }

    settings.port_quic = (uint16_t)val;
    return true;
}

/**
 * Description of the --libpath command.
 */
static const char *clioptions_option_libpath_desc =
    "Where the read-only files such as the collected treasures, artifacts,"
    "archetypes etc reside.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_libpath(const char *arg, char **errmsg) {
    snprintf((settings.libpath), sizeof((settings.libpath)), "%s", arg);
    return true;
}

/**
 * Description of the --datapath command.
 */
static const char *clioptions_option_datapath_desc =
    "Where to read and write player data, unique maps, etc.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_datapath(const char *arg, char **errmsg) {
    snprintf((settings.datapath), sizeof((settings.datapath)), "%s", arg);
    return true;
}

static const char *clioptions_option_datapath_fd_desc =
    "Borrow an inherited private data-directory descriptor. Requires an exact "
    "--datapath=./data whose generation symlink targets /proc/self/fd/N, and a literal "
    "numeric command-line argument. "
    "Unsupported for offline tools and Windows.";
static bool clioptions_option_datapath_fd(const char *arg, char **errmsg) {
    unsigned value = 0;
    if (!arg || arg[0] < '1' || arg[0] > '9' || settings.datapath_fd >= 0) {
        *errmsg = xstrdup("Expected one literal inherited directory descriptor greater than 2");
        return false;
    }
    for (const char *p = arg; *p; p++) {
        if (*p < '0' || *p > '9' || value > ((unsigned)INT_MAX - (unsigned)(*p - '0')) / 10U) {
            *errmsg = xstrdup("Invalid inherited directory descriptor");
            return false;
        }
        value = value * 10U + (unsigned)(*p - '0');
    }
    if (value <= 2U) {
        *errmsg = xstrdup("Inherited directory descriptor must be greater than 2");
        return false;
    }
    settings.datapath_fd = (int)value;
    return true;
}

/**
 * Description of the --mapspath command.
 */
static const char *clioptions_option_mapspath_desc = "Where the maps, Python scripts, etc reside.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_mapspath(const char *arg, char **errmsg) {
    snprintf((settings.mapspath), sizeof((settings.mapspath)), "%s", arg);
    return true;
}

/**
 * Description of the --assetspath command.
 */
static const char *clioptions_option_assetspath_desc =
    "Where generated and staged game asset files reside.\n\n"
    "The server must have read/write access to this directory, as it will create "
    "files inside it.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_assetspath(const char *arg, char **errmsg) {
    if (strlen(arg) >= sizeof(settings.assetspath)) {
        oversized_assetspath_seen = true;
        *errmsg = xstrdup("Asset staging path is too long; --assetspath must be at most 255 bytes");
        return false;
    }

    snprintf((settings.assetspath), sizeof((settings.assetspath)), "%s", arg);
    return true;
}

/** Reject the removed transport-specific asset staging option. */
static const char *clioptions_option_httppath_desc =
    "Removed; use --assetspath for transport-neutral asset staging.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_httppath(const char *arg, char **errmsg) {
    removed_httppath_seen = true;
    *errmsg = xstrdup("httppath was removed; use assetspath");
    return false;
}

/**
 * Description of the --resourcespath command.
 */
static const char *clioptions_option_resourcespath_desc =
    "Where the resource data files reside.\n\n"
    "The server must have read access to this directory.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_resourcespath(const char *arg, char **errmsg) {
    snprintf((settings.resourcespath), sizeof((settings.resourcespath)), "%s", arg);
    return true;
}

/** Description of the --metaserver_publish_origin command. */
static const char *clioptions_option_metaserver_publish_origin_desc =
    "Canonical HTTP(S) origin for signed metaserver publication. Paths, credentials, query "
    "parameters, and fragments are forbidden.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_metaserver_publish_origin(const char *arg, char **errmsg) {
    char url[MAX_BUF];
    char authority[MAX_BUF];
    if (!metaserver_url_publish(arg, "/", VS(url), VS(authority))) {
        string_fmt(*errmsg, "%s", "metaserver publisher origin is not canonical");
        return false;
    }
    snprintf((settings.metaserver_publish_origin), sizeof((settings.metaserver_publish_origin)), "%s", arg);
    return true;
}

/** Description of the --metaserver_hostname command. */
static const char *clioptions_option_metaserver_hostname_desc =
    "Optional canonical lowercase DNS hostname for the direct friend-join fallback.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_metaserver_hostname(const char *arg, char **errmsg) {
    if (*arg != '\0' && !metaserver_hostname_valid(arg)) {
        *errmsg = xstrdup("Expected a canonical lowercase DNS hostname");
        return false;
    }
    snprintf((settings.metaserver_hostname), sizeof((settings.metaserver_hostname)), "%s", arg);
    return true;
}

/** Description of the --metaserver_rendezvous_origin command. */
static const char *clioptions_option_metaserver_rendezvous_origin_desc =
    "Canonical HTTP(S) origin and profile prefix for ticket-scoped rendezvous signaling.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_metaserver_rendezvous_origin(const char *arg, char **errmsg) {
    char url[MAX_BUF];
    static const char identity[] =
        "0000000000000000000000000000000000000000000000000000000000000000";
    if (!metaserver_url_rendezvous(arg, identity, "server", VS(url))) {
        string_fmt(*errmsg, "%s", "metaserver rendezvous origin is not canonical");
        return false;
    }
    snprintf((settings.metaserver_rendezvous_origin), sizeof((settings.metaserver_rendezvous_origin)), "%s", arg);
    return true;
}

/**
 * Description of the --metaserver_heartbeat command.
 */
static const char *clioptions_option_metaserver_heartbeat_desc =
    "Base metaserver liveness heartbeat in seconds. The server adds bounded jitter and applies "
    "a separate hard publication-rate budget.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_metaserver_heartbeat(const char *arg, char **errmsg) {
    uint64_t value;
    if (!string_parse_uint64(arg,
                             10,
                             METASERVER_PUBLISH_HEARTBEAT_MIN_SECONDS,
                             METASERVER_PUBLISH_HEARTBEAT_MAX_SECONDS,
                             &value)) {
        string_fmt(*errmsg,
                   "%s is an invalid heartbeat, must be %u-%u seconds",
                   arg,
                   METASERVER_PUBLISH_HEARTBEAT_MIN_SECONDS,
                   METASERVER_PUBLISH_HEARTBEAT_MAX_SECONDS);
        return false;
    }
    settings.metaserver_heartbeat = (uint32_t)value;
    return true;
}

/**
 * Description of the --stun_server command.
 */
static const char *clioptions_option_stun_server_desc =
    "STUN server as hostname:port for public UDP candidate discovery, or off.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_stun_server(const char *arg, char **errmsg) {
    snprintf((settings.stun_server), sizeof((settings.stun_server)), "%s", arg);
    return true;
}

/**
 * Description of the --port_mapping command.
 */
static const char *clioptions_option_port_mapping_desc =
    "Automatic router mapping policy: auto or off.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_port_mapping(const char *arg, char **errmsg) {
    if (strcmp(arg, "auto") != 0 && strcmp(arg, "off") != 0) {
        *errmsg = xstrdup("Expected auto or off");
        return false;
    }
    snprintf((settings.port_mapping), sizeof((settings.port_mapping)), "%s", arg);
    return true;
}

/* Admission policy and store configuration are immutable after startup,
 * including through /config invoked by an OP character. */
static bool access_configuration_locked;
static bool invalid_access_configuration;
static bool removed_access_configuration;
static bool access_setting_mutable(char **errmsg) {
    if (access_configuration_locked) {
        *errmsg = xstrdup("Access configuration is startup-only");
        return false;
    }
    return true;
}
static const char *clioptions_option_map_area_desc =
    "Whether clients may ask for the floors, walls and fixed things of the maps around the "
    "player.";
static bool clioptions_option_map_area(const char *arg, char **errmsg) {
    if (KEYWORD_IS_TRUE(arg)) {
        settings.map_area = true;
    } else if (KEYWORD_IS_FALSE(arg)) {
        settings.map_area = false;
    } else {
        *errmsg = xstrdup("Expected a boolean");
        return false;
    }
    return true;
}

static const char *clioptions_option_access_required_desc =
    "Require an operator-issued access code before account authentication.";
static bool clioptions_option_access_required(const char *arg, char **errmsg) {
    if (!access_setting_mutable(errmsg))
        return false;
    if (KEYWORD_IS_TRUE(arg))
        settings.access_required = true;
    else if (KEYWORD_IS_FALSE(arg))
        settings.access_required = false;
    else {
        invalid_access_configuration = true;
        *errmsg = xstrdup("Expected a boolean");
        return false;
    }
    return true;
}
static const char *clioptions_option_access_initialize_desc =
    "Explicitly initialize a new empty access store; refuses existing state.";
static bool clioptions_option_access_initialize(const char *arg, char **errmsg) {
    if (!access_setting_mutable(errmsg))
        return false;
    if (KEYWORD_IS_TRUE(arg))
        settings.access_initialize = true;
    else if (KEYWORD_IS_FALSE(arg))
        settings.access_initialize = false;
    else {
        invalid_access_configuration = true;
        *errmsg = xstrdup("Expected a boolean");
        return false;
    }
    return true;
}
static const char *clioptions_option_access_store_desc =
    "Private existing directory containing durable admission state.";
static bool clioptions_option_access_store(const char *arg, char **errmsg) {
    if (!access_setting_mutable(errmsg))
        return false;
    if (arg[0] != '/' || strlen(arg) >= sizeof(settings.access_store)) {
        invalid_access_configuration = true;
        *errmsg = xstrdup("Expected a bounded absolute directory");
        return false;
    }
    snprintf((settings.access_store), sizeof((settings.access_store)), "%s", arg);
    return true;
}
/* Recognize removed settings solely to fail startup, never fall back to open. */
static const char *clioptions_option_join_password_desc = "Removed admission option.";
static const char *clioptions_option_join_password_file_desc = "Removed admission option.";
static const char *clioptions_option_rendezvous_invite_file_desc = "Removed admission option.";
static bool clioptions_option_join_password(const char *arg, char **errmsg) {
    (void)arg;
    removed_access_configuration = true;
    *errmsg = xstrdup("Legacy admission configuration requires offline migration");
    return false;
}
static bool clioptions_option_join_password_file(const char *arg, char **errmsg) {
    return clioptions_option_join_password(arg, errmsg);
}
static bool clioptions_option_rendezvous_invite_file(const char *arg, char **errmsg) {
    return clioptions_option_join_password(arg, errmsg);
}

/**
 * Description of the --server_public command.
 */
static const char *clioptions_option_server_public_desc =
    "Whether this server is listed publicly by the metaserver.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_server_public(const char *arg, char **errmsg) {
    if (KEYWORD_IS_TRUE(arg)) {
        settings.server_public = true;
    } else if (KEYWORD_IS_FALSE(arg)) {
        settings.server_public = false;
    } else {
        *errmsg = xstrdup("Expected true/false");
        return false;
    }

    return true;
}

/**
 * Description of the --server_host command.
 */
static const char *clioptions_option_server_host_desc =
    "Legacy public QUIC IP address (accepted but no longer published).";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_server_host(const char *arg, char **errmsg) {
    struct in_addr address4;
    bool valid = *arg == '\0' || inet_pton(AF_INET, arg, &address4) == 1;
#ifdef HAVE_IPV6
    struct in6_addr address6;
    valid = valid || inet_pton(AF_INET6, arg, &address6) == 1;
#endif
    if (!valid || (*arg != '\0' && !socket_host_is_global(arg))) {
        *errmsg = xstrdup("Expected an empty value or a public IPv4/IPv6 address");
        return false;
    }

    snprintf((settings.server_host), sizeof((settings.server_host)), "%s", arg);
    return true;
}

/**
 * Description of the --server_name command.
 */
static const char *clioptions_option_server_name_desc =
    "Name of the server. This is how the server will be named in the list of "
    "servers (the metaserver)";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_server_name(const char *arg, char **errmsg) {
    snprintf((settings.server_name), sizeof((settings.server_name)), "%s", arg);
    return true;
}

/**
 * Description of the --server_desc command.
 */
static const char *clioptions_option_server_desc_desc =
    "Description of the server. This should describe the server to players.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_server_desc(const char *arg, char **errmsg) {
    snprintf((settings.server_desc), sizeof((settings.server_desc)), "%s", arg);
    return true;
}

/**
 * Description of the --magic_devices_level command.
 */
static const char *clioptions_option_magic_devices_level_desc =
    "Adjustment to maximum magical device level the player may use.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_magic_devices_level(const char *arg, char **errmsg) {
    int val = atoi(arg);
    if (val < INT8_MIN || val > INT8_MAX) {
        string_fmt(*errmsg, "Invalid value: %d; must be %d-%d", val, INT8_MIN, INT8_MAX);
        return false;
    }

    settings.magic_devices_level = val;
    return true;
}

/**
 * Description of the --item_power_factor command.
 */
static const char *clioptions_option_item_power_factor_desc =
    "Item power factor is the relation of how the player's equipped item_power "
    "total relates to their overall level. If 1.0, then sum of the character's "
    "equipped item's item_power can not be greater than their overall level. "
    "If 2.0, then that sum can not exceed twice the character's overall level. "
    "By setting this to a high enough value, you can effectively disable "
    "the item_power code.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_item_power_factor(const char *arg, char **errmsg) {
    settings.item_power_factor = atof(arg);
    return true;
}

/**
 * Description of the --python_reload_modules command.
 */
static const char *clioptions_option_python_reload_modules_desc =
    "Whether to reload Python user modules (eg Interface.py and the like) "
    "each time a Python script executes. If enabled, executing scripts will "
    "be slower, but allows for easy development of modules. This should not "
    "be enabled on production servers.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_python_reload_modules(const char *arg, char **errmsg) {
    if (KEYWORD_IS_TRUE(arg)) {
        settings.python_reload_modules = 1;
    } else if (KEYWORD_IS_FALSE(arg)) {
        settings.python_reload_modules = 0;
    } else {
        string_fmt(*errmsg, "Invalid value: %s", arg);
        return false;
    }

    return true;
}

/**
 * Description of the --default_permission_groups command.
 */
static const char *clioptions_option_default_permission_groups_desc =
    "Comma-delimited list of permission groups that every player will be "
    "able to access, eg, '[MOD],[DEV]'. 'None' is the same as not using "
    "the option in the first place, ie, no default permission groups.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_default_permission_groups(const char *arg, char **errmsg) {
    if (strcmp(arg, "None") == 0) {
        settings.default_permission_groups[0] = '\0';
    } else {
        strncpy(settings.default_permission_groups,
                arg,
                sizeof(settings.default_permission_groups) - 1);
        settings.default_permission_groups[sizeof(settings.default_permission_groups) - 1] = '\0';
    }

    return true;
}

/**
 * Description of the --allowed_chars command.
 */
static const char *clioptions_option_allowed_chars_desc =
    "Sets limits for allowed characters in account names/passwords, character "
    "names, and their maximum length.\n\n"
    "!!! DO NOT CHANGE FROM THE DEFAULTS UNLESS YOU ARE ABSOLUTELY SURE OF THE "
    "CONSEQUENCES !!!\n\n"
    "Removing characters from the sets will make players using the characters "
    "unable to log in.\n\n"
    "Adding special characters to account/character name limitations could pose "
    "a security risk depending on the file-system you're using (eg, dots and "
    "slashes or colons on Windows)."
    "The syntax is:\n"
    "<limit name>:<min>-<max> [characters] [characters2] ...\n\n"
    "For example:\n"
    "charname:4-20 [:alphaupper:] [:alphalower:] [:numeric:] [:space:] ['-]\n\n"
    "The above sets the following rules for character names:\n"
    " - Length must be at least four"
    " - Length must be no more than twenty"
    " - Characters may contain upper/lower-case letters, digits, spaces, "
    "single-quotes and dashes.\n\n"
    "The recognized values for the 'limit name' are: account, charname and "
    "password\n"
    "The special syntax allowed in the characters list expands to:\n"
    " - :alphalower: All lower-case letters in ASCII\n"
    " - :alphaupper: All upper-case letters in ASCII\n"
    " - :numeric: All digits\n"
    " - :print: All printable characters (does not include whitespace)\n"
    " - :space: Space (you can't use a regular space in the list since spaces are "
    "used to separate the entries)";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_allowed_chars(const char *arg, char **errmsg) {
    static const char *allowed_chars_names[] = {
        "account",
        "charname",
        "password",
    };
    CASSERT_ARRAY(allowed_chars_names, ALLOWED_CHARS_NUM);

    char word[MAX_BUF];
    size_t pos = 0;
    if (!string_get_word(arg, &pos, ' ', word, sizeof(word), 0)) {
        string_fmt(*errmsg, "Invalid argument for allowed_chars option: %s", arg);
        return false;
    }

    char *cps[2];
    if (string_split(word, cps, arraysize(cps), ':') != arraysize(cps)) {
        string_fmt(*errmsg, "Invalid word in allowed_chars option: %s", word);
        return false;
    }

    size_t type;
    for (type = 0; type < ALLOWED_CHARS_NUM; type++) {
        if (strcmp(cps[0], allowed_chars_names[type]) == 0) {
            break;
        }
    }

    if (type == ALLOWED_CHARS_NUM) {
        string_fmt(*errmsg, "Invalid allowed_chars option type: %s", cps[0]);
        return false;
    }

    int lower, upper;
    if (sscanf(cps[1], "%d-%d", &lower, &upper) != 2) {
        string_fmt(*errmsg,
                   "Lower/upper bounds for allowed_chars option in invalid "
                   "format: %s",
                   cps[1]);
        return false;
    }

    settings.limits[type][0] = lower;
    settings.limits[type][1] = upper;
    settings.allowed_chars[type][0] = '\0';

    while (string_get_word(arg, &pos, ' ', word, sizeof(word), 0)) {
        if (!string_startswith(word, "[") || !string_endswith(word, "]")) {
            continue;
        }

        char *cmd = string_sub(word, 1, -1);

        if (string_startswith(cmd, ":") && string_endswith(cmd, ":")) {
            char start, end;
            if (strcmp(cmd, ":alphalower:") == 0) {
                start = 'a';
                end = 'z';
            } else if (strcmp(cmd, ":alphaupper:") == 0) {
                start = 'A';
                end = 'Z';
            } else if (strcmp(cmd, ":numeric:") == 0) {
                start = '0';
                end = '9';
            } else if (strcmp(cmd, ":print:") == 0) {
                start = '!';
                end = '}';
            } else if (strcmp(cmd, ":space:") == 0) {
                start = end = ' ';
            } else {
                start = end = '\0';
            }

            if (start != '\0' && end != '\0') {
                char *chars = string_create_char_range(start, end);
                snprintfcat(VS(settings.allowed_chars[type]), "%s", chars);
                free(chars);
            }
        } else {
            snprintfcat(VS(settings.allowed_chars[type]), "%s", cmd);
        }

        free(cmd);
    }

    return true;
}

/**
 * Description of the --control_allowed_ips command.
 */
static const char *clioptions_option_control_allowed_ips_desc =
    "Removed: use the root-authenticated local admin socket.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_control_allowed_ips(const char *arg, char **errmsg) {
    (void)arg;
    invalid_access_configuration = true;
    *errmsg = xstrdup(
        "Remote CONTROL is unavailable; remove control_allowed_ips and use the local admin socket");
    return false;
}

/**
 * Description of the --control_player command.
 */
static const char *clioptions_option_control_player_desc =
    "Player name that will be used to perform specific control-related operations "
    "if none is supplied in the control commands sent to the server.\n\n"
    "The first player is used if this option is not specified.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_control_player(const char *arg, char **errmsg) {
    snprintf((settings.control_player), sizeof((settings.control_player)), "%s", arg);
    return true;
}

/**
 * Description of the --recycle_tmp_maps command.
 */
static const char *clioptions_option_recycle_tmp_maps_desc =
    "If set, will preserve temporary maps across restarts.\n\n"
    "This effectively means the state of maps (eg, items dropped on the ground) is "
    "preserved across server restarts.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_recycle_tmp_maps(const char *arg, char **errmsg) {
    settings.recycle_tmp_maps = true;
    return true;
}

/**
 * Description of the --http_url command.
 */
static const char *clioptions_option_http_url_desc =
    "Specifies the operator-managed HTTP asset origin, or 'off' to use in-band "
    "QUIC asset delivery. The files under the directory specified by --assetspath "
    "must be published at this URL by a separately deployed service.\n\n"
    "If this URL is incorrect or inaccessible from the public network, clients "
    "will fall back to QUIC when available.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_http_url(const char *arg, char **errmsg) {
    snprintf((settings.http_url), sizeof((settings.http_url)), "%s", strcmp(arg, "off") == 0 ? "" : arg);
    return true;
}

/**
 * Description of the --speed command.
 */
static const char *clioptions_option_speed_desc =
    "Specifies the number of microseconds each tick lasts for, eg, a value of "
    "125000 results in an effective server tick rate of 8 ticks per second.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_speed(const char *arg, char **errmsg) {
    set_max_time(atol(arg));
    return true;
}

/**
 * Description of the --speed_multiplier command.
 */
static const char *clioptions_option_speed_multiplier_desc =
    "This command is used to increase the server processing speed, without "
    "affecting the effective game tick-rate. This means the server will be able "
    "to send out priority packets with slightly less delay, possibly improving "
    "network latency.\n\n"
    "For example, a value of two doubles the amount of processing, three triples "
    "it and so on.";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_speed_multiplier(const char *arg, char **errmsg) {
    set_max_time_multiplier(atoi(arg));
    return true;
}

/**
 * Description of the --network_stack command.
 */
static const char *clioptions_option_network_stack_desc =
    "Selects the network stack to use. This is a comma-separated list of address "
    "families to listen on, for example: ipv4, ipv6\n\n"
    "It is also possible to specify IP addresses to bind to, for example: "
    "ipv4=127.0.0.1, ipv6=::1\n\n"
    "A value of 'dual' can be used to enable dual-stack IPv6 system with IPv4 "
    "tunneling (this may not be supported on all systems).";
/** @copydoc clioptions_handler_func */
static bool clioptions_option_network_stack(const char *arg, char **errmsg) {
    snprintf((settings.network_stack), sizeof((settings.network_stack)), "%s", arg);
    return true;
}

/**
 * It is vital that init_library() is called by any functions using this
 * library.
 *
 * If you want to lessen the size of the program using the library, you
 * can replace the call to init_library() with init_globals() and
 * init_function_pointers(). Good idea to also call init_vars() and
 * init_hash_table() if you are doing any object loading.
 */
static void init_library(int argc, char *argv[]) {
    toolkit_import(signals);
    signals_set_traceback_prefix(EXECUTABLE);

    toolkit_import(clioptions);
    toolkit_import(console);
    toolkit_import(curl);
    toolkit_import(datetime);
    content_benchmark_startup_begin();
    toolkit_import(logger);
    /* Configuration loading logs before option callbacks run. Select only
     * the fixed route invocation here so its stdout stays a framed artifact;
     * the ordinary CLI parser still validates and activates the mode. */
    for (int i = 1; argv != NULL && i < argc; i++) {
        if (strcmp(argv[i], "--content_benchmark_route=brynknot-v1") == 0) {
            logger_set_print_func(content_route_log_stderr);
            break;
        }
    }
    toolkit_import(math);
    toolkit_import(mempool);
    toolkit_import(packet);
    toolkit_import(path);
    toolkit_import(shstr);
    toolkit_import(socket);
    toolkit_import(string);
    toolkit_import(stringbuffer);

    /* Store user agent for cURL, including if this is a GNU/Linux build of
     * the server or a Windows one. */
    char user_agent[MAX_BUF];
#if defined(WIN32)
    snprintf((user_agent), sizeof((user_agent)), "Atrinik Server (Win32)/%s (%d)", PACKAGE_VERSION, SOCKET_VERSION);
#elif defined(__GNUC__)
    snprintf((user_agent), sizeof((user_agent)), "Atrinik Server (GNU/Linux)/%s (%d)", PACKAGE_VERSION, SOCKET_VERSION);
#else
    snprintf((user_agent), sizeof((user_agent)), "Atrinik Server (Unknown)/%s (%d)", PACKAGE_VERSION, SOCKET_VERSION);
#endif

    curl_set_user_agent(user_agent);

    /* Add console commands. */
    console_command_add("shutdown",
                        console_command_shutdown,
                        "Shuts down the server.",
                        "Shuts down the server, saving all the data and "
                        "disconnecting all players.\n\n"
                        "All of the used memory is freed, if possible.");

    console_command_add("config",
                        console_command_config,
                        "Changes server configuration.",
                        "Configuration that is marked as changeable can be "
                        "modified with this command, and any applied "
                        "configuration can be read.");

    console_command_add("active_objects",
                        console_command_active_objects,
                        "Show the number of active objects.",
                        "Show the number of active objects in the game world. "
                        "Use 'list' to show a string representation of each "
                        "object (and where it is).");

    clioption_t *cli;

    /* Non-argument options */
    CLIOPTIONS_CREATE(cli, unit, "Runs the unit tests");
    CLIOPTIONS_CREATE(cli, plugin_unit, "Runs the plugin unit tests");
    CLIOPTIONS_CREATE(cli, worldmaker, "Generates the region maps");
    CLIOPTIONS_CREATE(cli, provision_scenario, "Provisions a local test scenario");
    CLIOPTIONS_CREATE(cli, map_geometry_check, "Checks the geometry of every map");
    CLIOPTIONS_CREATE(cli, no_console, "Disables the interactive console");
    CLIOPTIONS_CREATE(cli, version, "Displays the server version");

    /* Argument options */
    CLIOPTIONS_CREATE_ARGUMENT(cli, admin_shutdown_socket, "Local administrative shutdown socket");
    CLIOPTIONS_CREATE_ARGUMENT(cli, port_quic, "Sets the QUIC UDP port");
    CLIOPTIONS_CREATE_ARGUMENT(cli, libpath, "Read-only data files location");
    CLIOPTIONS_CREATE_ARGUMENT(cli, datapath, "Read/write data files location");
    CLIOPTIONS_CREATE_ARGUMENT(cli, datapath_fd, "Inherited private data directory descriptor");
    clioptions_enable_command_line_only(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, mapspath, "Map files location");
    CLIOPTIONS_CREATE_ARGUMENT(cli, assetspath, "Game asset staging location");
    CLIOPTIONS_CREATE_ARGUMENT(cli, httppath, "Removed asset staging option");
    CLIOPTIONS_CREATE_ARGUMENT(cli, resourcespath, "Resource files location");
    CLIOPTIONS_CREATE_ARGUMENT(cli,
                               metaserver_publish_origin,
                               "Signed metaserver publisher origin");
    CLIOPTIONS_CREATE_ARGUMENT(cli, metaserver_hostname, "Direct metaserver fallback hostname");
    CLIOPTIONS_CREATE_ARGUMENT(cli, metaserver_rendezvous_origin, "Rendezvous signaling origin");
    CLIOPTIONS_CREATE_ARGUMENT(cli, metaserver_heartbeat, "Metaserver heartbeat interval");
    CLIOPTIONS_CREATE_ARGUMENT(cli, http_url, "Operator-managed HTTP asset origin");
    CLIOPTIONS_CREATE_ARGUMENT(cli, stun_server, "STUN discovery endpoint");
    CLIOPTIONS_CREATE_ARGUMENT(cli, port_mapping, "Router port mapping policy");
    CLIOPTIONS_CREATE_ARGUMENT(cli, map_area, "Map geometry for the area around the player");
    CLIOPTIONS_CREATE_ARGUMENT(cli, access_required, "Access code admission policy");
    CLIOPTIONS_CREATE_ARGUMENT(cli, access_initialize, "Initialize empty access store");
    CLIOPTIONS_CREATE_ARGUMENT(cli, access_store, "Private access store directory");
    CLIOPTIONS_CREATE_ARGUMENT(cli, join_password, "Removed admission option");
    clioptions_enable_sensitive(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, join_password_file, "Removed admission option");
    clioptions_enable_sensitive(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, rendezvous_invite_file, "Removed admission option");
    clioptions_enable_sensitive(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, server_public, "Public server listing");
    CLIOPTIONS_CREATE_ARGUMENT(cli, server_host, "Legacy public IP address (not published)");
    CLIOPTIONS_CREATE_ARGUMENT(cli, server_name, "Name of the server");
    CLIOPTIONS_CREATE_ARGUMENT(cli, server_desc, "Description of the server");
    CLIOPTIONS_CREATE_ARGUMENT(cli, allowed_chars, "Limits for accounts/names");
    CLIOPTIONS_CREATE_ARGUMENT(cli, provision_account, "Scenario account name");
    CLIOPTIONS_CREATE_ARGUMENT(cli, provision_character, "Scenario character name");
    CLIOPTIONS_CREATE_ARGUMENT(cli, provision_archetype, "Scenario player archetype");
    CLIOPTIONS_CREATE_ARGUMENT(cli, provision_preset, "Scenario server-owned preset");
    CLIOPTIONS_CREATE_ARGUMENT(cli, provision_password_file, "Scenario password file");
    CLIOPTIONS_CREATE_ARGUMENT(cli, content_benchmark, "Authored-content benchmark map IDs");
    CLIOPTIONS_CREATE_ARGUMENT(cli, content_benchmark_route, "Authoritative offline walking route");
    CLIOPTIONS_CREATE_ARGUMENT(cli,
                               content_benchmark_iterations,
                               "Authored-content benchmark samples");
    CLIOPTIONS_CREATE_ARGUMENT(cli, celestial_inventory, "Celestial-v1 map inventory");
    CLIOPTIONS_CREATE_ARGUMENT(cli,
                               celestial_inventory_limit,
                               "Celestial-v1 inventory record limit");

    /* Changeable options */
    CLIOPTIONS_CREATE_ARGUMENT(cli, magic_devices_level, "Magic devices level");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, item_power_factor, "Item power factor");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, python_reload_modules, "Whether to reload Python modules");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli,
                               default_permission_groups,
                               "Permission groups applied to all players");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, control_allowed_ips, "Removed remote control option");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, control_player, "Default player for control commands");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE(cli, recycle_tmp_maps, "Preserve loaded map state across restarts");
    clioptions_enable_changeable(cli);
    /* Startup-only: connected sockets cache the lighting mode per cell. */
    CLIOPTIONS_CREATE_ARGUMENT(cli, speed, "Server speed");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, speed_multiplier, "Speed multiplier");
    clioptions_enable_changeable(cli);
    CLIOPTIONS_CREATE_ARGUMENT(cli, network_stack, "Configure network stack");

    /* Import game APIs that don't need settings */
    toolkit_import(commands);
    toolkit_import(pathfinder);

    memset(&settings, 0, sizeof(settings));
    settings.datapath_fd = -1;
    settings.content_benchmark_iterations = 9;
    settings.celestial_inventory_limit = 8192;

    access_configuration_locked = false;
    invalid_access_configuration = false;
    removed_access_configuration = false;
    if (!clioptions_load("server.cfg", NULL)) {
        LOG(ERROR, "Cannot read required server configuration; refusing game startup");
        exit(EXIT_FAILURE);
    }
    errno = 0;
    if (!clioptions_load("server-custom.cfg", NULL) && errno != ENOENT) {
        LOG(ERROR, "Cannot read custom server configuration; refusing game startup");
        exit(EXIT_FAILURE);
    }

    if (argv != NULL) {
        clioptions_parse(argc, argv);
    }
    access_configuration_locked = true;
    if (invalid_access_configuration || clioptions_had_startup_errors()) {
        LOG(ERROR, "Invalid access configuration; refusing game startup");
        exit(EXIT_FAILURE);
    }
    if (removed_access_configuration) {
        LOG(ERROR, "Legacy admission configuration requires offline migration");
        exit(EXIT_FAILURE);
    }
    if (strcmp(settings.content_benchmark_maps, "brynknot-v1") == 0 &&
        (settings.provision_scenario || settings.unit_tests || settings.plugin_unit_tests ||
         settings.world_maker || settings.celestial_inventory)) {
        LOG(ERROR, "Walking route export is exclusive with other offline modes.");
        exit(EXIT_FAILURE);
    }
    if (removed_httppath_seen) {
        LOG(ERROR, "httppath was removed; use assetspath");
        exit(EXIT_FAILURE);
    }

    if (oversized_assetspath_seen) {
        LOG(ERROR, "Asset staging path is too long; --assetspath must be at most 255 bytes");
        exit(EXIT_FAILURE);
    }

#ifdef WIN32
    if (settings.datapath_fd >= 0 || settings.access_required || settings.access_initialize ||
        *settings.access_store != '\0') {
        LOG(ERROR, "Access token administration is unsupported on Windows servers");
        exit(EXIT_FAILURE);
    }
#else
    bool offline_state_mode = settings.world_maker || settings.unit_tests ||
                              settings.plugin_unit_tests || settings.provision_scenario ||
                              settings.content_benchmark || settings.celestial_inventory;
    if (settings.datapath_fd >= 0) {
        /* Validate the original before opening anything that could reuse a
         * closed descriptor number supplied on the command line. */
        int flags = fcntl(settings.datapath_fd, F_GETFD);
        if (flags < 0 || fcntl(settings.datapath_fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
            LOG(ERROR, "Cannot retain inherited private server state");
            exit(EXIT_FAILURE);
        }
        char expected[MAX_BUF];
        snprintf((expected), sizeof((expected)), "/proc/self/fd/%d", settings.datapath_fd);
        struct stat generation;
        access_generation_descriptor = open(".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (access_generation_descriptor < 0 ||
            fstat(access_generation_descriptor, &generation) != 0 || !S_ISDIR(generation.st_mode) ||
            (generation.st_uid != geteuid() && generation.st_uid != 0) ||
            (generation.st_mode & 0022) != 0) {
            LOG(ERROR, "Invalid inherited data descriptor generation directory");
            exit(EXIT_FAILURE);
        }
        struct stat link_before, link_after, target, inherited;
        char actual[MAX_BUF];
        ssize_t length;
        if (offline_state_mode || settings.access_initialize ||
            strcmp(settings.datapath, "./data") != 0 ||
            fstatat(access_generation_descriptor, "data", &link_before, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISLNK(link_before.st_mode) ||
            (length = readlinkat(access_generation_descriptor, "data", actual, sizeof(actual))) !=
                (ssize_t)strlen(expected) ||
            memcmp(actual, expected, (size_t)length) != 0 ||
            fstatat(access_generation_descriptor, "data", &target, 0) != 0 ||
            fstat(settings.datapath_fd, &inherited) != 0 || !S_ISDIR(target.st_mode) ||
            target.st_uid != geteuid() || (target.st_mode & 07777) != 0700 ||
            target.st_dev != inherited.st_dev || target.st_ino != inherited.st_ino ||
            target.st_mode != inherited.st_mode || target.st_uid != inherited.st_uid ||
            fstatat(access_generation_descriptor, "data", &link_after, AT_SYMLINK_NOFOLLOW) != 0 ||
            link_before.st_dev != link_after.st_dev || link_before.st_ino != link_after.st_ino) {
            LOG(ERROR, "Invalid inherited data descriptor mode or datapath binding");
            exit(EXIT_FAILURE);
        }
        if ((access_state_descriptor = access_state_lock_fd(settings.datapath_fd)) < 0) {
            LOG(ERROR, "Cannot retain inherited private server state");
            exit(EXIT_FAILURE);
        }
        /* The wrapper pins the generation's ./data symlink. Preserve this
         * logical spelling for existing private-map/savebed identities while
         * token-store operations use the descriptor directly. Never close/reuse
         * N; its CLOEXEC flag prevents child capability leaks.
         * Cleanup closes only our lock duplicate, never explicitly unlocks it. */
    }
    if (settings.access_initialize) {
        bool initialized = access_bootstrap_initialize(settings.datapath,
                                                       settings.access_store,
                                                       settings.access_required);
        if (!initialized)
            LOG(ERROR, "Offline access store initialization failed");
        exit(initialized ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    if (!offline_state_mode && settings.datapath_fd < 0 &&
        (access_state_descriptor = access_state_lock(settings.datapath)) < 0) {
        LOG(ERROR, "Cannot exclusively lock private server state");
        exit(EXIT_FAILURE);
    }

#endif

    /* Verify the data directory is valid. */
    DIR *dir = opendir(settings.datapath);
    if (dir == NULL) {
        if (errno == ENOENT) {
#ifdef WIN32
#define STARTUP_SCRIPT "server.bat"
#else
#define STARTUP_SCRIPT "./server.sh"
#endif

            LOG(ERROR, "The data directory %s does not exist.", settings.datapath);
            LOG(ERROR,
                "Please refer to the README file on the proper way of "
                "launching the Atrinik server, or use " STARTUP_SCRIPT " to "
                "launch the server.");
            exit(EXIT_FAILURE);
        } else {
            LOG(ERROR,
                "Failed to open the data directory %s: %s (%d)",
                settings.datapath,
                strerror(errno),
                errno);
            exit(EXIT_FAILURE);
        }

#undef STARTUP_SCRIPT
    }

    /* Check if the data directory has the correct permissions and fix them if
     * it doesn't. */
#ifndef WIN32
    struct stat statbuf;
    if (stat(settings.datapath, &statbuf) != 0) {
        LOG(ERROR,
            "Failed to stat the data directory %s: %s (%d)",
            settings.datapath,
            strerror(errno),
            errno);
        exit(EXIT_FAILURE);
    }

    if ((statbuf.st_mode & 0777) != SAVE_MODE_DIR && settings.celestial_inventory) {
        LOG(INFO,
            "Read-only celestial inventory is leaving data directory %s permissions unchanged "
            "at %o.",
            settings.datapath,
            statbuf.st_mode & 0777);
    } else if ((statbuf.st_mode & 0777) != SAVE_MODE_DIR) {
        LOG(INFO,
            "Data directory %s has insecure permissions (%o), setting to %o...",
            settings.datapath,
            statbuf.st_mode & 0777,
            SAVE_MODE_DIR);
        if (chmod(settings.datapath, SAVE_MODE_DIR) != 0) {
            LOG(ERROR,
                "Failed to chmod %s, please adjust permissions "
                "manually: %s (%d)",
                settings.datapath,
                strerror(errno),
                errno);
            exit(EXIT_FAILURE);
        }
    }

#endif

    closedir(dir);

    curl_set_data_dir(settings.datapath);

    /* Import game APIs that need settings. The world maker and test modes do
     * not serve clients; starting listeners for them adds an unnecessary
     * network dependency and can collide with a running server. */
    if (!settings.celestial_inventory) {
        toolkit_import(ban);
        toolkit_import(faction);
    }

    if (!settings.world_maker && !settings.unit_tests && !settings.plugin_unit_tests &&
        !settings.provision_scenario && !settings.content_benchmark &&
        !settings.celestial_inventory) {
        toolkit_import(socket_server);
    }

    map_init();
    init_globals();
    objectlink_init();
    object_init();
    player_init();
    party_init();
    init_block();
    read_bmap_names();
    material_init();
    /* Must be after we read in the bitmaps */
    init_anim();
    /* Reads all archetypes from file */
    content_benchmark_arch_begin();
    arch_init();
    content_benchmark_arch_end();
    init_dynamic();
    if (!settings.celestial_inventory) {
        init_clocks();
    }
    account_init();
    resources_init();
}

/**
 * Initializes all global variables.
 * Might use environment variables as default for some of them.
 */
void init_globals(void) {
    /* Global round ticker */
    global_round_tag = 1;

    first_player = NULL;
    last_player = NULL;
    first_map = NULL;
    first_treasurelist = NULL;
    first_artifactlist = NULL;
    first_region = NULL;
    init_strings();
    num_animations = 0;
    animations = NULL;
    animations_allocated = 0;
    object_methods_init();
}

/**
 * Initializes first_map_path from the archetype collection.
 */
static void init_dynamic(void) {
    archetype_t *at, *tmp;
    HASH_ITER(hh, arch_table, at, tmp) {
        if (at->clone.type == MAP && EXIT_PATH(&at->clone) != NULL) {
            snprintf((first_map_path), sizeof((first_map_path)), "%s", EXIT_PATH(&at->clone));
            first_map_x = at->clone.stats.hp;
            first_map_y = at->clone.stats.sp;
            return;
        }
    }

    LOG(ERROR,
        "You need an archetype called 'map' and it has to contain "
        "start map.");
    exit(1);
}

/**
 * Write out the current time to a file so time does not reset every
 * time the server reboots.
 */
static bool write_todclock_atomic(void) {
    char filename[HUGE_BUF];
    char contents[64];

    if (snprintf((filename), sizeof((filename)), "%s/clockdata", settings.datapath) >= (int)sizeof(filename)) {
        return false;
    }

    int length = snprintf(contents, sizeof(contents), "%lu", todtick);
    if (length < 0 || (size_t)length >= sizeof(contents) ||
        !path_write_atomic(filename, contents, (size_t)length, SAVE_MODE)) {
        return false;
    }

    return true;
}

bool write_todclock_checked(void) {
    if (!write_todclock_atomic()) {
        LOG(BUG, "Cannot atomically write persisted world clock.");
        return false;
    }
    return true;
}

void write_todclock(void) {
    (void)write_todclock_checked();
}

bool todclock_set(unsigned long value) {
    if (value > TODCLOCK_MAX) {
        return false;
    }
    unsigned long previous = todtick;
    todtick = value;
    if (write_todclock_atomic()) {
        return true;
    }

    todtick = previous;
    return false;
}

/**
 * Parse a persisted world-clock value.
 *
 * Surrounding whitespace is accepted, but a sign, overflow, a value above
 * TODCLOCK_MAX, embedded junk, or an empty value is rejected.
 *
 * @param input
 * NUL-terminated persisted value.
 * @param value
 * Where to store the parsed value on success. Unchanged on failure.
 * @return
 * Whether the complete input contains one valid decimal value.
 */
bool todclock_parse(const char *input, unsigned long *value) {
    HARD_ASSERT(input != NULL);
    HARD_ASSERT(value != NULL);

    const unsigned char *cursor = (const unsigned char *)input;
    while (isspace(*cursor)) {
        cursor++;
    }
    if (!isdigit(*cursor)) {
        return false;
    }

    errno = 0;
    char *end;
    unsigned long parsed = strtoul((const char *)cursor, &end, 10);
    if (errno == ERANGE || parsed > TODCLOCK_MAX) {
        return false;
    }
    while (isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0') {
        return false;
    }

    *value = parsed;
    return true;
}

/**
 * Initializes the gametime and TOD counters.
 *
 * Called by init_library().
 */
static void init_clocks(void) {
    char filename[HUGE_BUF];
    char contents[128];
    FILE *fp;
    static int has_been_done = 0;

    if (has_been_done) {
        return;
    } else {
        has_been_done = 1;
    }

    snprintf(filename, sizeof(filename), "%s/clockdata", settings.datapath);

    if ((fp = fopen(filename, "rb")) == NULL) {
        if (errno != ENOENT) {
            LOG(ERROR,
                "Cannot read persisted world clock %s: %s (%d)",
                filename,
                strerror(errno),
                errno);
            exit(EXIT_FAILURE);
        }

        LOG(DEBUG, "No persisted world clock at %s; initializing it.", filename);
        todtick = 0;
        if (!write_todclock_atomic()) {
            LOG(ERROR, "Cannot initialize persisted world clock %s.", filename);
            exit(EXIT_FAILURE);
        }
        return;
    }

    size_t length = fread(contents, 1, sizeof(contents) - 1, fp);
    bool valid_io = !ferror(fp);
    if (valid_io && length == sizeof(contents) - 1) {
        valid_io = fgetc(fp) == EOF && feof(fp);
    }
    if (fclose(fp) != 0) {
        valid_io = false;
    }
    contents[length] = '\0';

    unsigned long parsed;
    if (!valid_io || memchr(contents, '\0', length) != NULL || !todclock_parse(contents, &parsed)) {
        LOG(ERROR,
            "Malformed persisted world clock %s; refusing to start so the file remains "
            "recoverable.",
            filename);
        exit(EXIT_FAILURE);
    }

    todtick = parsed;
}

/**
 * This is the main server initialization function.
 *
 * Called only once, when starting the program.
 * @param argc
 * Length of argv.
 * @param argv
 * Arguments.
 */
void init(int argc, char **argv) {
    /* We don't want to be affected by players' umask */
    (void)umask(0);

    /* Must be called early */
    init_library(argc, argv);
    init_world_darkness();

    if (settings.celestial_inventory) {
        regions_init();
        init_beforeplay();
        return;
    }

    regions_init();
    /* Load temporary maps through the normal I/O and parse fallback paths;
     * celestial-v1 provenance is diagnostic rather than a startup gate. */
    read_map_log();
    hiscore_init();

    init_beforeplay();
    read_client_images();
    updates_init();
    init_srv_files();
    /* init_srv_files() creates the listing and compressed data files served
     * over QUIC. Cache the complete immutable asset snapshot only after those
     * generated files exist. */
    if (!settings.world_maker && !settings.unit_tests && !settings.plugin_unit_tests &&
        !settings.provision_scenario && !settings.content_benchmark &&
        !settings.celestial_inventory) {
        socket_assets_init();
    }
    if (!settings.provision_scenario && !settings.content_benchmark &&
        !settings.celestial_inventory) {
        metaserver_init();
    }
    reset_sleep();
    if (!settings.unit_tests && !settings.provision_scenario && !settings.content_benchmark &&
        !settings.celestial_inventory) {
        init_plugins();
    }
}

/**
 * Initialize before playing.
 */
static void init_beforeplay(void) {
    init_spells();
    race_init();
    init_readable();
    init_new_exp_system();
}
