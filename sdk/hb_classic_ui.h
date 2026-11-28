#ifndef HB_CLASSIC_UI_H
#define HB_CLASSIC_UI_H

#include <stdbool.h>
#include <stdint.h>

#define HB_CLASSIC_PEER_PATH "/Data/ClassicSenderPeer.bin"

bool hb_classic_address_valid(const uint8_t address[6]);
bool hb_classic_mac_beacon(const char *name, uint8_t address[6]);

bool hb_classic_address_open(void);
void hb_classic_open_address(void (*listen)(const uint8_t address[6]));
void hb_classic_close_address(void);

void hb_classic_show_pair_prompt(unsigned code);
void hb_classic_close_pair_prompt(void);

#endif
