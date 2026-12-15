/* Netplay (lockstep over UDP): placeholder until the transport lands. */
#include "rt.h"
void net_init(void) {}
void net_round(void) {}
void net_frame_end(uint32_t frame) { (void)frame; }
