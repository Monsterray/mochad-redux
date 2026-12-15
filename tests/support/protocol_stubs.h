#ifndef MOCHAD_TEST_PROTOCOL_STUBS_H
#define MOCHAD_TEST_PROTOCOL_STUBS_H

#include <stddef.h>

#define STUB_OUT_MAX 16384

extern char stub_out[STUB_OUT_MAX];
extern size_t stub_out_len;
extern int stub_usb_write_calls;
extern int stub_del_client_calls;

void stub_reset(void);
void stub_reset_protocol(void);

#endif
