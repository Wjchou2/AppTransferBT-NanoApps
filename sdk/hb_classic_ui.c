#include "hb_classic.h"
#include "hb_classic_ui.h"
#include "lvgl/lvgl.h"
#include <string.h>

static lv_obj_t *pair_prompt;
static unsigned pair_code;
static struct {
    lv_obj_t *dialog, *text, *listen_button;
    void (*listen)(const uint8_t address[6]);
    unsigned digits;
    char hex[12];
    uint8_t address[6];
} entry;

static unsigned hex_value(char digit)
{
    return digit <= '9' ? digit - '0' : digit - 'A' + 10;
}

bool hb_classic_address_valid(const uint8_t address[6])
{
    static const uint8_t empty[6], broadcast[6] = {255, 255, 255, 255, 255, 255};
    return memcmp(address, empty, sizeof(empty)) && memcmp(address, broadcast, sizeof(broadcast));
}

/* Nano Bluetooth Link advertises its Classic address as NM- plus 12 digits. */
bool hb_classic_mac_beacon(const char *name, uint8_t address[6])
{
    if (strlen(name) != 15 || memcmp(name, "NM-", 3))
        return false;
    for (unsigned i = 3; i < 15; i++)
        if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'A' && name[i] <= 'F')))
            return false;
    for (unsigned i = 0; i < 6; i++)
        address[i] = (uint8_t)(hex_value(name[3 + 2 * i]) << 4 | hex_value(name[4 + 2 * i]));
    return hb_classic_address_valid(address);
}

void hb_classic_close_pair_prompt(void)
{
    if (pair_prompt) {
        lv_msgbox_close(pair_prompt);
        pair_prompt = NULL;
    }
}

static void answer_pair(lv_event_t *event)
{
    hb_classic_pair_reply(pair_code, lv_event_get_user_data(event) != NULL);
    hb_classic_close_pair_prompt();
}

void hb_classic_show_pair_prompt(unsigned code)
{
    if (pair_prompt && pair_code == code)
        return;
    hb_classic_close_pair_prompt();
    pair_prompt = lv_msgbox_create(NULL);
    if (!pair_prompt)
        return;
    pair_code = code;
    lv_obj_set_width(pair_prompt, 220);
    lv_msgbox_add_title(pair_prompt, "Pair with the Mac");
    char prompt[96];
    lv_snprintf(prompt, sizeof(prompt), "Code: %06u\nDo both devices show this code?", code);
    lv_msgbox_add_text(pair_prompt, prompt);
    lv_obj_t *cancel = lv_msgbox_add_footer_button(pair_prompt, "Cancel");
    lv_obj_t *match = lv_msgbox_add_footer_button(pair_prompt, "Match");
    lv_obj_add_event_cb(cancel, answer_pair, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(match, answer_pair, LV_EVENT_CLICKED, match);
}

bool hb_classic_address_open(void) { return entry.dialog != NULL; }

void hb_classic_close_address(void)
{
    if (entry.dialog) {
        lv_msgbox_close(entry.dialog);
        entry.dialog = NULL;
    }
}

static void cancel_address(lv_event_t *event)
{
    (void)event;
    hb_classic_close_address();
}

static void accept_address(lv_event_t *event)
{
    (void)event;
    if (entry.digits != sizeof(entry.hex))
        return;
    for (unsigned i = 0; i < sizeof(entry.address); i++) {
        unsigned high = hex_value(entry.hex[i * 2]);
        unsigned low = hex_value(entry.hex[i * 2 + 1]);
        entry.address[i] = (uint8_t)(high << 4 | low);
    }
    hb_classic_close_address();
    entry.listen(entry.address);
}

static void enter_digit(lv_event_t *event)
{
    lv_obj_t *keypad = lv_event_get_target(event);
    const char *key = lv_buttonmatrix_get_button_text(keypad, lv_buttonmatrix_get_selected_button(keypad));
    if (!key)
        return;
    if (!strcmp(key, LV_SYMBOL_BACKSPACE)) {
        if (entry.digits)
            entry.hex[--entry.digits] = '_';
    } else if (entry.digits < sizeof(entry.hex)) {
        entry.hex[entry.digits++] = key[0];
    }
    char display[18];
    for (unsigned i = 0; i < sizeof(entry.address); i++) {
        display[i * 3] = entry.hex[i * 2];
        display[i * 3 + 1] = entry.hex[i * 2 + 1];
        display[i * 3 + 2] = i == 5 ? '\0' : ':';
    }
    lv_label_set_text(entry.text, display);
    if (entry.digits == sizeof(entry.hex))
        lv_obj_remove_state(entry.listen_button, LV_STATE_DISABLED);
    else
        lv_obj_add_state(entry.listen_button, LV_STATE_DISABLED);
}

void hb_classic_open_address(void (*listen)(const uint8_t address[6]))
{
    if (entry.dialog)
        return;
    static const char *const keys[] = {
        "0", "1", "2", "3", "\n", "4", "5", "6", "7", "\n",
        "8", "9", "A", "B", "\n", "C", "D", "E", "F", "\n",
        LV_SYMBOL_BACKSPACE, ""
    };
    entry.dialog = lv_msgbox_create(NULL);
    if (!entry.dialog)
        return;
    entry.listen = listen;
    lv_obj_set_width(entry.dialog, 224);
    lv_msgbox_add_title(entry.dialog, "Mac Classic address");
    entry.text = lv_msgbox_add_text(entry.dialog, "__:__:__:__:__:__");
    entry.digits = 0;
    memset(entry.hex, '_', sizeof(entry.hex));
    lv_obj_t *keypad = lv_buttonmatrix_create(lv_msgbox_get_content(entry.dialog));
    lv_obj_set_size(keypad, LV_PCT(100), 190);
    lv_buttonmatrix_set_map(keypad, keys);
    lv_obj_add_event_cb(keypad, enter_digit, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *cancel = lv_msgbox_add_footer_button(entry.dialog, "Cancel");
    entry.listen_button = lv_msgbox_add_footer_button(entry.dialog, "Listen");
    lv_obj_add_state(entry.listen_button, LV_STATE_DISABLED);
    lv_obj_add_event_cb(cancel, cancel_address, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(entry.listen_button, accept_address, LV_EVENT_CLICKED, NULL);
}
