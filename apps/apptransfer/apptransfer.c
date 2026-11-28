#include "hb_app_catalog.h"
#include "hb_classic.h"
#include "hb_classic_ui.h"
#include "hb_ble.h"
#include "hb_heap.h"
#include "hb_sdk.h"
#include "lvgl/lvgl.h"
#include <stddef.h>
#include <string.h>

#define APP_PSM 0x100du
#define HEADER_SIZE 96u
#define CHUNK_SIZE (16u * 1024u)
#define ICON_BYTES (112u * 112u * 4u + 32u)
#define EXEC_LIMIT (1024u * 1024u)
#define MANIFEST_LIMIT (64u * 1024u)
#define BACKUP_DIR "/Data/.AppTransfer-backup"
#define JOURNAL_PATH BACKUP_DIR "/pending"

static const char *const files[] = {"manifest.napp", "app.hbapp", "icon.bin"};
static const uint32_t limits[] = {MANIFEST_LIMIT, EXEC_LIMIT, ICON_BYTES};
static lv_obj_t *status, *find_button, *address_button, *device_list, *connect_button, *install_button;
static lv_timer_t *timer, *startup_timer, *scan_timer;
static uint8_t saved_mac[6];
static bool listening, connected, reviewing, stopping, have_saved_mac;

static void listen_to_mac(const uint8_t address[6]);
static void show_saved_mac(void);
static uint32_t last_receive;
static struct {
    uint8_t bytes[CHUNK_SIZE];
    unsigned expected, used;
    bool overflow;
} mailbox;
static struct {
    char folder[64], target[64];
    bool updating;
    uint8_t *bytes[3];
    uint32_t size[3], hash[3], total, received, part_offset;
    unsigned part;
} package;

static uint32_t word(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t hash_bytes(uint32_t hash, const uint8_t *p, uint32_t count)
{
    while (count--)
        hash = (hash ^ *p++) * 16777619u;
    return hash;
}

static void clear_package(void)
{
    __atomic_store_n(&mailbox.expected, 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 3; i++)
        hb_os_free(package.bytes[i]);
    memset(&package, 0, sizeof(package));
    reviewing = false;
}

static void expect(unsigned count)
{
    __atomic_store_n(&mailbox.used, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&mailbox.overflow, false, __ATOMIC_RELAXED);
    __atomic_store_n(&mailbox.expected, count, __ATOMIC_RELEASE);
}

static void receive(const uint8_t *bytes, unsigned count, void *context)
{
    (void)context;
    unsigned expected = __atomic_load_n(&mailbox.expected, __ATOMIC_ACQUIRE);
    unsigned used = __atomic_load_n(&mailbox.used, __ATOMIC_RELAXED);
    if (!expected || used > expected || count > expected - used) {
        __atomic_store_n(&mailbox.overflow, true, __ATOMIC_RELEASE);
        return;
    }
    memcpy(mailbox.bytes + used, bytes, count);
    __atomic_store_n(&mailbox.used, used + count, __ATOMIC_RELEASE);
}

static void set_mode(bool installing, const char *message)
{
    lv_label_set_text(status, message);
    lv_obj_set_flag(find_button, LV_OBJ_FLAG_HIDDEN, listening);
    lv_obj_set_flag(address_button, LV_OBJ_FLAG_HIDDEN, listening);
    lv_obj_set_flag(device_list, LV_OBJ_FLAG_HIDDEN, listening || !lv_obj_get_child_count(device_list));
    lv_obj_set_flag(install_button, LV_OBJ_FLAG_HIDDEN, !installing);
    lv_label_set_text(lv_obj_get_child(install_button, 0), package.updating ? "Update" : "Install");
    lv_label_set_text(lv_obj_get_child(connect_button, 0),
                      listening ? "Stop" : have_saved_mac ? "Listen" : "Connect");
    if (listening || have_saved_mac)
        lv_obj_remove_state(connect_button, LV_STATE_DISABLED);
    else
        lv_obj_add_state(connect_button, LV_STATE_DISABLED);
}

static void stop_receiver(const char *message)
{
    clear_package();
    hb_classic_close_pair_prompt();
    hb_classic_disconnect();
    listening = connected = false;
    stopping = true;
    lv_obj_clean(device_list);
    show_saved_mac();
    set_mode(false, message);
}

static void reject(const char *message)
{
    if (hb_classic_connected()) {
        uint8_t packet[60] = {'N', 'A', 'E', '1'};
        size_t length = strlen(message);
        unsigned mtu = hb_classic_outgoing_mtu();
        if (mtu >= 4) {
            if (length > sizeof(packet) - 4) length = sizeof(packet) - 4;
            if (length > mtu - 4) length = mtu - 4;
            memcpy(packet + 4, message, length);
            hb_classic_send(packet, length + 4);
        }
    }
    stop_receiver(message);
}

static bool acknowledge(const char *type, uint32_t count)
{
    uint8_t packet[8];
    memcpy(packet, type, 4);
    for (unsigned i = 0; i < 4; i++)
        packet[4 + i] = count >> (8u * i);
    for (unsigned i = 0; i < 3; i++)
        if (!hb_classic_send(packet, sizeof(packet))) return true;
    return false;
}

static bool valid_folder(const char *name, size_t length)
{
    if (length <= 8 || length >= sizeof(package.folder) || name[0] == '.')
        return false;
    for (unsigned i = 0; i < length; i++) {
        uint8_t c = name[i];
        if (c < 32 || c == 127 || strchr("/\\:\"<>|?*", c)) return false;
    }
    const char *suffix = name + length - 8;
    const char *expected = ".nanoapp";
    for (unsigned i = 0; i < 8; i++) {
        char c = suffix[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != expected[i]) return false;
    }
    return true;
}

static bool parse_header(const uint8_t *p)
{
    unsigned length = p[28];
    if (memcmp(p, "NAP1", 4) || !valid_folder((const char *)p + 32, length))
        return false;
    memcpy(package.folder, p + 32, length);
    package.folder[length] = 0;
    for (unsigned i = 0; i < 3; i++) {
        package.size[i] = word(p + 4 + 4 * i);
        package.hash[i] = word(p + 16 + 4 * i);
        if (!package.size[i] || package.size[i] > limits[i]) return false;
        package.total += package.size[i];
    }
    return package.size[0] >= 36u + sizeof(hb_app_bundle_t) &&
           package.size[1] >= 24u && package.size[2] == ICON_BYTES;
}

static bool validate_package(void)
{
    const uint8_t *manifest = package.bytes[0];
    for (unsigned i = 0; i < 3; i++)
        if (hash_bytes(2166136261u, package.bytes[i], package.size[i]) != package.hash[i]) return false;
    return word(manifest) == HB_APP_MANIFEST_MAGIC &&
           word(manifest + 4) == HB_APP_MANIFEST_VERSION &&
           word(manifest + 8) == HB_APP_MANIFEST_ABI &&
           word(manifest + 12) == HB_APP_MANIFEST_FIRMWARE &&
           word(manifest + 20) == package.size[0] - 36u &&
           word(manifest + 24) == package.size[1] &&
           word(manifest + 28) == package.hash[1] &&
           word(manifest + 32) == package.hash[2] &&
           word(manifest + 36) == HB_APP_BUNDLE_MAGIC &&
           word(package.bytes[1]) == 0x314c5248u;
}

static bool app_identity(const uint8_t *manifest, uint32_t size, char id[24])
{
    if (size < 36u + sizeof(hb_app_bundle_t) ||
        word(manifest) != HB_APP_MANIFEST_MAGIC ||
        word(manifest + 36) != HB_APP_BUNDLE_MAGIC)
        return false;
    uint32_t offset = word(manifest + 36 + offsetof(hb_app_bundle_t, sbid_off));
    if (offset < sizeof(hb_app_bundle_t) || offset >= size - 36 || size - 36 - offset < 4)
        return false;
    const uint8_t *name = manifest + 36 + offset;
    unsigned limit = size - 36 - offset;
    if (limit > 24) limit = 24;
    if (memcmp(name, "hb.", 3))
        return false;
    for (unsigned i = 3; i < limit; i++) {
        uint8_t c = name[i];
        if (!c && i > 3) {
            memcpy(id, name, i + 1);
            return true;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return false;
}

static const char *choose_destination(void)
{
    char incoming[24];
    if (!app_identity(package.bytes[0], package.size[0], incoming))
        return "Invalid app identity.";
    uint32_t app_id = word(package.bytes[0] + 44);
    package.updating = false;
    strcpy(package.target, package.folder);
    hb_dir_t dir;
    if (hb_fs_is_dir("/Apps") && hb_fs_dir_open(&dir, "/Apps", false)) {
        char name[256], path[92];
        const char *error = NULL;
        bool directory;
        while (hb_fs_dir_next(&dir, name, sizeof(name), &directory)) {
            if (!directory || !valid_folder(name, strlen(name))) continue;
            lv_snprintf(path, sizeof(path), "/Apps/%s/manifest.napp", name);
            uint32_t size = hb_fs_size(path);
            if (size < 36u + sizeof(hb_app_bundle_t) || size > MANIFEST_LIMIT) continue;
            uint8_t *data = hb_os_alloc(size);
            if (!data) {
                error = "Not enough memory to inspect installed apps.";
                break;
            }
            if (hb_fs_read(path, data, size) != size) {
                hb_os_free(data);
                error = "Could not read an installed app manifest.";
                break;
            }
            char installed[24];
            bool matches = app_identity(data, size, installed) && !strcmp(incoming, installed);
            bool same_id = word(data) == HB_APP_MANIFEST_MAGIC &&
                           word(data + 36) == HB_APP_BUNDLE_MAGIC && word(data + 44) == app_id;
            hb_os_free(data);
            if (matches && same_id && !package.updating) {
                package.updating = true;
                strcpy(package.target, name);
            } else if (matches || same_id) {
                error = "Conflicting app identities in Apps.";
                break;
            }
        }
        hb_fs_dir_close(&dir);
        if (error) return error;
    }
    char target[72];
    lv_snprintf(target, sizeof(target), "/Apps/%s", package.target);
    if (!package.updating && hb_fs_exists(target))
        return "Another app already uses this folder.";
    return NULL;
}

struct update_journal {
    char folder[64];
    uint32_t old_size[3], old_hash[3], new_size[3], new_hash[3], checksum;
};

static void app_path(char path[92], const char *folder, unsigned i)
{
    lv_snprintf(path, 92, "/Apps/%s/%s", folder, files[i]);
}

static void backup_path(char path[92], unsigned i)
{
    lv_snprintf(path, 92, "%s/%s", BACKUP_DIR, files[i]);
}

/* The receive buffer is idle while reviewing an app or recovering a backup. */
static bool read_or_copy(const char *source, const char *dest, uint32_t size, uint32_t *hash)
{
    if (hb_fs_size(source) != size || !hb_fs_reader_open(source))
        return false;
    if (dest && !hb_fs_stream_open(dest)) {
        hb_fs_reader_close();
        return false;
    }
    bool ok = true;
    *hash = 2166136261u;
    while (size) {
        uint32_t count = size > sizeof(mailbox.bytes) ? sizeof(mailbox.bytes) : size;
        if (hb_fs_reader_read(mailbox.bytes, count) != count ||
            (dest && !hb_fs_stream_write(mailbox.bytes, count))) {
            ok = false;
            break;
        }
        *hash = hash_bytes(*hash, mailbox.bytes, count);
        size -= count;
    }
    hb_fs_reader_close();
    if (dest && !hb_fs_stream_close())
        ok = false;
    return ok;
}

static bool matches_file(const char *path, uint32_t size, uint32_t expected)
{
    uint32_t hash;
    return read_or_copy(path, NULL, size, &hash) && hash == expected;
}

static bool clear_backup(void)
{
    /* The marker is removed first: without it no update is in progress. */
    if (!hb_fs_remove(JOURNAL_PATH))
        return false;
    char path[92];
    for (unsigned i = 0; i < 3; i++) {
        backup_path(path, i);
        hb_fs_remove(path);
    }
    hb_fs_rmdir(BACKUP_DIR);
    return true;
}

static bool recover_update(bool keep_completed)
{
    if (!hb_fs_exists(JOURNAL_PATH))
        return true;
    struct update_journal journal;
    if (hb_fs_read(JOURNAL_PATH, &journal, sizeof(journal)) != sizeof(journal))
        return false;
    size_t length = 0;
    while (length < sizeof(journal.folder) && journal.folder[length])
        length++;
    if (!valid_folder(journal.folder, length) || journal.checksum !=
        hash_bytes(2166136261u, (const uint8_t *)&journal, offsetof(struct update_journal, checksum)))
        return false;

    bool installed = keep_completed;
    char path[92], backup[92];
    for (unsigned i = 0; i < 3; i++) {
        if (!journal.old_size[i] || journal.old_size[i] > limits[i] ||
            !journal.new_size[i] || journal.new_size[i] > limits[i])
            return false;
        app_path(path, journal.folder, i);
        if (installed && !matches_file(path, journal.new_size[i], journal.new_hash[i]))
            installed = false;
    }
    if (!installed) {
        for (unsigned i = 0; i < 3; i++) {
            backup_path(backup, i);
            if (!matches_file(backup, journal.old_size[i], journal.old_hash[i]))
                return false;
        }
        for (unsigned file = 1; file <= 3; file++) {
            unsigned i = file % 3;
            uint32_t hash;
            backup_path(backup, i);
            app_path(path, journal.folder, i);
            if (!read_or_copy(backup, path, journal.old_size[i], &hash) ||
                !matches_file(path, journal.old_size[i], journal.old_hash[i]))
                return false;
        }
    }
    return clear_backup();
}

static bool backup_installed_app(void)
{
    struct update_journal journal = {0};
    strcpy(journal.folder, package.target);
    if (hb_fs_exists(JOURNAL_PATH) || !hb_fs_mkdir(BACKUP_DIR))
        return false;
    char path[92], backup[92];
    for (unsigned i = 0; i < 3; i++) {
        app_path(path, package.target, i);
        backup_path(backup, i);
        journal.old_size[i] = hb_fs_size(path);
        journal.new_size[i] = package.size[i];
        journal.new_hash[i] = package.hash[i];
        if (!journal.old_size[i] || journal.old_size[i] > limits[i] ||
            !read_or_copy(path, backup, journal.old_size[i], &journal.old_hash[i]) ||
            !matches_file(backup, journal.old_size[i], journal.old_hash[i])) {
            clear_backup();
            return false;
        }
    }
    journal.checksum = hash_bytes(2166136261u, (const uint8_t *)&journal,
                                  offsetof(struct update_journal, checksum));
    if (hb_fs_write(JOURNAL_PATH, &journal, sizeof(journal)))
        return true;
    clear_backup();
    return false;
}

static void install_package(void)
{
    char directory[72], path[92], target[64];
    strcpy(target, package.target);
    bool updating = package.updating;
    const char *error = choose_destination();
    if (error || updating != package.updating || strcmp(target, package.target)) {
        reject(error ? error : "Installed apps changed. Send the package again.");
        return;
    }
    lv_snprintf(directory, sizeof(directory), "/Apps/%s", target);
    if (updating) {
        if (!backup_installed_app()) {
            reject("Could not back up the existing app.");
            return;
        }
    } else if ((!hb_fs_is_dir("/Apps") && !hb_fs_mkdir("/Apps")) || !hb_fs_mkdir(directory)) {
        reject("Could not create the app folder.");
        return;
    }

    /* Publish the manifest last so Home only sees complete packages. */
    for (unsigned file = 1; file <= 3; file++) {
        unsigned i = file % 3;
        app_path(path, target, i);
        if (!hb_fs_write(path, package.bytes[i], package.size[i]) ||
            !matches_file(path, package.size[i], package.hash[i])) {
            if (updating) {
                reject(recover_update(false) ? "Update failed. The old app is back." :
                       "Update interrupted. Reopen App Transfer to recover.");
            } else {
                for (unsigned j = 0; j < 3; j++) {
                    app_path(path, target, j);
                    hb_fs_remove(path);
                }
                hb_fs_rmdir(directory);
                reject("Could not save the app on the nano.");
            }
            return;
        }
    }
    if (updating && !clear_backup()) {
        reject("App updated. Reopen App Transfer to finish cleanup.");
        return;
    }
    acknowledge("NAD1", package.total);
    clear_package();
    expect(HEADER_SIZE);
    set_mode(false, updating ? "Updated. Press Home to open the app." :
             "Installed. Press Home to open the app, or send another package.");
}

static void process_chunk(unsigned count)
{
    if (!package.total) {
        if (!parse_header(mailbox.bytes)) {
            reject("Invalid app package header.");
            return;
        }
        for (unsigned i = 0; i < 3; i++) {
            package.bytes[i] = hb_os_alloc(package.size[i]);
            if (!package.bytes[i]) {
                reject("Not enough free memory for this app package.");
                return;
            }
        }
    } else {
        unsigned offset = 0;
        while (offset < count) {
            unsigned part = package.part;
            uint32_t take = package.size[part] - package.part_offset;
            if (take > count - offset) take = count - offset;
            memcpy(package.bytes[part] + package.part_offset, mailbox.bytes + offset, take);
            package.part_offset += take;
            offset += take;
            if (package.part_offset == package.size[part]) {
                package.part++;
                package.part_offset = 0;
            }
        }
        package.received += count;
    }
    uint32_t remaining = package.total - package.received;
    expect(remaining > CHUNK_SIZE ? CHUNK_SIZE : remaining);
    if (!remaining) {
        const char *error = validate_package() ? choose_destination() : "The app package failed its integrity check.";
        if (error) {
            reject(error);
            return;
        }
    }
    if (!acknowledge("NAA1", HEADER_SIZE + package.received)) {
        stop_receiver("Could not acknowledge the transfer.");
        return;
    }
    if (!remaining) {
        reviewing = true;
        char label[118];
        lv_snprintf(label, sizeof(label), "%s %s?", package.updating ? "Update" : "Install", package.folder);
        set_mode(true, label);
    } else {
        char progress[44];
        lv_snprintf(progress, sizeof(progress), "Receiving app... %u%%",
                    (unsigned)(package.received * 100u / package.total));
        lv_label_set_text(status, progress);
    }
}

static void poll(lv_timer_t *unused)
{
    (void)unused;
    if (stopping) {
        stopping = !hb_classic_prepare_unload();
        return;
    }
    if (!listening)
        return;
    if (hb_classic_connected()) {
        if (!connected) {
            connected = true;
            hb_classic_close_pair_prompt();
            uint8_t peer[6];
            if (hb_classic_confirmed_peer(peer) && hb_classic_address_valid(peer) &&
                (!have_saved_mac || memcmp(peer, saved_mac, sizeof(peer)))) {
                memcpy(saved_mac, peer, sizeof(peer));
                have_saved_mac = hb_fs_write(HB_CLASSIC_PEER_PATH, peer, sizeof(peer));
            }
            set_mode(false, "Connected. Choose an app on the Mac.");
        }
        unsigned expected = __atomic_load_n(&mailbox.expected, __ATOMIC_ACQUIRE);
        unsigned used = __atomic_load_n(&mailbox.used, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&mailbox.overflow, __ATOMIC_ACQUIRE)) {
            reject("Unexpected data. Reconnect and try again.");
        } else if (expected && used == expected) {
            last_receive = hb_time_uptime_ms();
            process_chunk(expected);
        } else if (package.total && !reviewing &&
                   hb_time_uptime_ms() - last_receive > 15000u) {
            reject("App transfer timed out.");
        }
        return;
    }
    if (connected || !hb_classic_busy()) {
        stop_receiver("Disconnected. Choose a Mac to listen again.");
        return;
    }
    unsigned code;
    if (hb_classic_pair_code(&code))
        hb_classic_show_pair_prompt(code);
    else
        hb_classic_close_pair_prompt();
    const char *message = hb_classic_poll();
    if (strcmp(lv_label_get_text(status), message))
        lv_label_set_text(status, message);
}

static void listen_to_mac(const uint8_t address[6])
{
    if (listening || stopping || scan_timer || !timer)
        return;
    if (!hb_classic_address_valid(address)) {
        lv_label_set_text(status, "Enter a valid Mac Bluetooth address.");
        return;
    }

    expect(HEADER_SIZE);
    unsigned error = hb_classic_listen(APP_PSM, address, receive, NULL);
    if (error) {
        lv_label_set_text_fmt(status, "Classic listen error 0x%04X (%u)", error, error);
        return;
    }
    listening = true;
    hb_classic_enable_pairing();
    set_mode(false, hb_classic_poll());
}

static void install(lv_event_t *event)
{
    (void)event;
    if (!reviewing)
        return;
    if (hb_classic_connected())
        install_package();
    else
        stop_receiver("The Mac disconnected before installation.");
}

static void listen_or_stop(lv_event_t *event)
{
    (void)event;
    if (listening)
        stop_receiver("Stopped. Choose a Mac to listen again.");
    else if (have_saved_mac)
        listen_to_mac(saved_mac);
}

static void open_address(lv_event_t *event)
{
    (void)event;
    if (!listening && !stopping && !scan_timer)
        hb_classic_open_address(listen_to_mac);
}

static void select_mac(lv_event_t *event)
{
    const hb_ble_device_t *device = lv_event_get_user_data(event);
    uint8_t address[6];
    if (hb_classic_mac_beacon(device->name, address))
        listen_to_mac(address);
}

static void add_mac_row(const char *name, const uint8_t address[6], lv_event_cb_t callback, void *data)
{
    char label[65];
    lv_snprintf(label, sizeof(label), "%s\n%02X:%02X:%02X:%02X:%02X:%02X",
                name, address[0], address[1], address[2], address[3], address[4], address[5]);
    lv_obj_t *row = lv_list_add_button(device_list, NULL, label);
    lv_label_set_long_mode(lv_obj_get_child(row, 0), LV_LABEL_LONG_MODE_WRAP);
    lv_obj_add_event_cb(row, callback, LV_EVENT_CLICKED, data);
    lv_obj_remove_flag(device_list, LV_OBJ_FLAG_HIDDEN);
}

static void show_saved_mac(void)
{
    if (have_saved_mac)
        add_mac_row("Saved Mac", saved_mac, listen_or_stop, NULL);
}

static bool sender_beacon(const hb_ble_device_t *device)
{
    uint8_t address[6];
    return hb_classic_mac_beacon(device->name, address);
}

static void finish_scan(lv_timer_t *unused)
{
    (void)unused;
    static hb_ble_device_t found[HB_BLE_SCAN_LIMIT];
    unsigned count = 0;
    const char *error = hb_ble_scan(found, &count, sender_beacon);
    scan_timer = NULL;
    lv_obj_remove_state(find_button, LV_STATE_DISABLED);
    lv_obj_remove_state(address_button, LV_STATE_DISABLED);
    for (unsigned i = 0; i < count; i++) {
        uint8_t address[6];
        if (hb_classic_mac_beacon(found[i].name, address))
            add_mac_row("Nano App Transfer", address, select_mac, &found[i]);
    }
    set_mode(false, error ? error : count ? "Tap the Mac to start listening." :
             "No Mac found. Open Nano App Transfer on the Mac.");
}

static void find_mac(lv_event_t *event)
{
    (void)event;
    if (listening || stopping || scan_timer)
        return;
    scan_timer = lv_timer_create(finish_scan, 100, NULL);
    if (!scan_timer) {
        lv_label_set_text(status, "Could not start Bluetooth scan.");
        return;
    }
    lv_timer_set_repeat_count(scan_timer, 1);
    lv_obj_clean(device_list);
    lv_obj_add_flag(device_list, LV_OBJ_FLAG_HIDDEN);
    show_saved_mac();
    lv_obj_add_state(find_button, LV_STATE_DISABLED);
    lv_obj_add_state(address_button, LV_STATE_DISABLED);
    lv_obj_add_state(connect_button, LV_STATE_DISABLED);
    lv_label_set_text(status, "Looking for Nano App Transfer…");
}

static void listen_to_saved_mac(lv_timer_t *unused)
{
    (void)unused;
    startup_timer = NULL;
    if (!hb_classic_address_open())
        listen_to_mac(saved_mac);
}

static lv_obj_t *button(lv_obj_t *parent, const char *name, int width, int x, int y,
                        lv_event_cb_t callback)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, width, 40);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, x, y);
    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, name);
    lv_obj_center(label);
    lv_obj_add_event_cb(btn, callback, LV_EVENT_CLICKED, NULL);
    return btn;
}

static int prepare_unload(void)
{
    if (startup_timer) {
        lv_timer_delete(startup_timer);
        startup_timer = NULL;
    }
    if (scan_timer) {
        lv_timer_delete(scan_timer);
        scan_timer = NULL;
    }
    hb_classic_close_address();
    hb_classic_close_pair_prompt();
    clear_package();
    if (!hb_classic_prepare_unload()) return 0;
    if (timer) {
        lv_timer_delete(timer);
        timer = NULL;
    }
    return 1;
}

HB_APP_ENTRY(payload_entry)
{
    listening = connected = reviewing = stopping = false;
    hb_shared->prepare_unload = prepare_unload;
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *title = lv_label_create(screen);
    lv_label_set_text(title, "App Transfer");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);
    status = lv_label_create(screen);
    lv_obj_set_width(status, 208);
    lv_obj_set_style_text_align(status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(status, LV_ALIGN_TOP_MID, 0, 93);

    find_button = button(screen, "Find Mac", 100, -54, 175, find_mac);
    address_button = button(screen, "Mac Address", 100, 54, 175, open_address);
    device_list = lv_list_create(screen);
    lv_obj_set_size(device_list, 208, 130);
    lv_obj_align(device_list, LV_ALIGN_TOP_MID, 0, 229);
    connect_button = button(screen, "Connect", 208, 0, 372, listen_or_stop);
    install_button = button(screen, "Install", 208, 0, 317, install);

    uint8_t saved[7];
    have_saved_mac = hb_fs_read(HB_CLASSIC_PEER_PATH, saved, sizeof(saved)) == sizeof(saved_mac) &&
                     hb_classic_address_valid(saved);
    if (have_saved_mac) {
        memcpy(saved_mac, saved, sizeof(saved_mac));
        show_saved_mac();
    }
    set_mode(false, "Open Nano App Transfer on the Mac.");
    if (!recover_update(true)) {
        set_mode(false, "An app update needs recovery. Reconnect the nano over USB.");
        lv_obj_add_state(find_button, LV_STATE_DISABLED);
        lv_obj_add_state(address_button, LV_STATE_DISABLED);
        lv_obj_add_state(connect_button, LV_STATE_DISABLED);
        return;
    }
    timer = lv_timer_create(poll, 25, NULL);
    if (!timer) {
        lv_label_set_text(status, "Could not start Bluetooth polling.");
        return;
    }
    if (have_saved_mac) {
        startup_timer = lv_timer_create(listen_to_saved_mac, 120, NULL);
        if (startup_timer)
            lv_timer_set_repeat_count(startup_timer, 1);
        else
            listen_to_saved_mac(NULL);
    }
}
