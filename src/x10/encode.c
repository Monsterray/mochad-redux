/*
 * Copyright 2010-2011 Brian Uechi <buasst@gmail.com>
 *
 * This file is part of mochad.
 *
 * mochad is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * mochad is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with mochad.  If not, see <http://www.gnu.org/licenses/>.
 */

// bridge: Rx RF -> Tx PL
//  if equivalent command exists such as A1 ON, relay RF commands to PL.
//  RF remote keys such as ARM have no equivalent PL command. See RF
//  key map.
// bridge: Rx PL -> Tx RF
//  if equivalent command exists such as A1 ON, relay PL command to RF.
// relay : Rx RF -> Tx RF
//   for all RF commands
// relay : Rx PL -> Tx PL
//   for all PL commands
// echo  : Tx RF -> Rx RF (done)
//   Sending an RF command generetes a fake RF receive message. Consider 2
//   clients connected to cm15ad. Client 1 send RF A1 ON. If this option is
//   off, client 2 will not receive any indication this happened. The CM15A
//   does not receive its own transmissions. When this option is on, cm15ad
//   generates a fake Rx RF A1 ON for all clients except the client that sent
//   the command.
// echo  : Tx PL -> Rx PL (done)
//   See above.
// RF remote key translation
//   For backwards compatibility with systems that can only work with house/unit
//   commands, translation RF keys into HouseUnit ON/OFF. For example,
//   RF ARM MIN DELAY -> PL P1 ON
//   RF DISARM -> RF P1 OFF
//   RF ARM MAX DELAY -> RF P2 ON
//   RF DISARM -> PL P2 OFF
//
//   In the other direction,
//
//   PL P1 ON -> RF ARM MIN DELAY
//
//------------------------
//  Sent by CM15a for B3 Dim 49%, Dim 0%, Dim 100%
//  07 e7 02 1f  31     pl b3 extdim 49
//     H? ?U DA  TF
//     H = house code 'B"
//     U = unit code - 1
//     T  = Type 0..15
//          0 = shutters and sunshades
//          1 = sensors
//          2 = reserved for security
//          3 = control modules (dimmers and appliances)
//              F  = Function
//                  0 =
//                  1 = Preset receiver output
//                  DA[5..0] = dim amount = 0..63a
//                      NZ=ON,Z=OFF,
//                  DA[7..6] = T1 T0
//                      T 0=3.7s,1=30s,2=60s,3=300s
//          4 = extended secure addressing
//          5 = extended secure addressing for groups
//
//
//  07 e7 02 01  31     pl b3 extdim 0
//  07 e7 02 3e  31     pl b3 extdim 100

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <errno.h>
#include "platform.h"
#include "global.h"
#include "socket_io.h"
#include "transport_evidence.h"
#include "encode.h"
#include "decode.h"
#include "x10state.h"
#include "x10_write.h"

#define MAX_COMMAND_TOKENS 16

typedef struct command_tokens {
    int argc;
    int pos;
    char *argv[MAX_COMMAND_TOKENS];
} command_tokens_t;

static void strupper(char *buf) {
    while (*buf) {
        if (islower(*buf))
            *buf = toupper(*buf);
        buf++;
    }
}

static char *next_token(command_tokens_t *tokens) {
    if (tokens->pos >= tokens->argc)
        return NULL;
    return tokens->argv[tokens->pos++];
}

static int tokenize_command(char *line, command_tokens_t *tokens) {
    char *p = line;

    tokens->argc = 0;
    tokens->pos = 0;
    while (*p) {
        while (*p && isspace((unsigned char)*p))
            *p++ = '\0';
        if (!*p)
            break;
        if (tokens->argc >= MAX_COMMAND_TOKENS)
            return -1;
        tokens->argv[tokens->argc++] = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
    }
    return 0;
}

static int no_more_tokens(const command_tokens_t *tokens) { return tokens->pos == tokens->argc; }

static int parse_decimal_int(const char *text, int min, int max, int *value) {
    char *endptr;
    long parsed;

    if (text == NULL || *text == '\0')
        return -1;
    errno = 0;
    parsed = strtol(text, &endptr, 10);
    if (errno || *endptr != '\0' || parsed < min || parsed > max)
        return -1;
    *value = (int)parsed;
    return 0;
}

static int parse_hex_ulong(const char *text, int digits, unsigned long *value) {
    char *endptr;
    unsigned long parsed;
    const char *p = text;
    int count = 0;

    if (text == NULL || *text == '\0')
        return -1;
    if (p[0] == '0' && p[1] == 'X')
        p += 2;
    for (; p[count]; count++) {
        if (!isxdigit((unsigned char)p[count]))
            return -1;
    }
    if (digits >= 0 && count != digits)
        return -1;

    errno = 0;
    parsed = strtoul(text, &endptr, 16);
    if (errno || *endptr != '\0')
        return -1;
    *value = parsed;
    return 0;
}

static int gethexdata(command_tokens_t *tokens, unsigned char buf8[]) {
    char *parm;
    unsigned char *ptr = buf8;
    unsigned char *endbuf = buf8 + 8;
    unsigned long parsed;

    while ((parm = next_token(tokens)) && (ptr < endbuf)) {
        dbprintf("parm %s\n", parm);
        if (parse_hex_ulong(parm, -1, &parsed) < 0 || parsed > 0xff) {
            dbprintf("Hex digit conversion problem %d\n", errno);
            return -1;
        }
        *ptr++ = (unsigned char)parsed;
    }
    if (parm != NULL)
        return -1;
    return (ptr - buf8);
}

#define FUNC_ALL_UNITS_OFF (0)
#define FUNC_ALL_LIGHTS_ON (1)
#define FUNC_ON (2)
#define FUNC_OFF (3)
#define FUNC_DIM (4)
#define FUNC_BRIGHT (5)
#define FUNC_ALL_LIGHTS_OFF (6)
#define FUNC_EXTENDED_CODE_1 (7)
#define FUNC_HAIL_REQUEST (8)
#define FUNC_HAIL_ACK (9)
#define FUNC_EXTENDED_CODE_3 (10)
#define FUNC_UNUSED (11)
#define FUNC_EXTENDED_CODE_2 (12)
#define FUNC_STATUS_ON (13)
#define FUNC_STATUS_OFF (14)
#define FUNC_STATUS_REQUEST (15)
#define FUNC_EXTENDED_DIM (16)

static const char *funccommands[] = {"ALL_UNITS_OFF",
                                     "ALL_LIGHTS_ON",
                                     "ON",
                                     "OFF",
                                     "DIM",
                                     "BRIGHT",
                                     "ALL_LIGHTS_OFF",
                                     "EXTENDED_CODE_1",
                                     "HAIL_REQUEST",
                                     "HAIL_ACK",
                                     "EXTENDED_CODE_3",
                                     "UNUSED",
                                     "EXTENDED_CODE_2",
                                     "STATUS_ON",
                                     "STATUS_OFF",
                                     "STATUS_REQUEST",
                                     "XDIM"};

static const unsigned char x10housecode[] = {
    0x06, /* House code A */
    0x0e, /* House code B */
    0x02, /* House code C */
    0x0a, /* House code D */
    0x01, /* House code E */
    0x09, /* House code F */
    0x05, /* House code G */
    0x0d, /* House code H */
    0x07, /* House code I */
    0x0f, /* House code J */
    0x03, /* House code K */
    0x0b, /* House code L */
    0x00, /* House code M */
    0x08, /* House code N */
    0x04, /* House code O */
    0x0c, /* House code P */
};

static const unsigned char x10housecoderf[] = {
    0x06, /* House code A */
    0x07, /* House code B */
    0x04, /* House code C */
    0x05, /* House code D */
    0x08, /* House code E */
    0x09, /* House code F */
    0x0a, /* House code G */
    0x0b, /* House code H */
    0x0e, /* House code I */
    0x0f, /* House code J */
    0x0c, /* House code K */
    0x0d, /* House code L */
    0x00, /* House code M */
    0x01, /* House code N */
    0x02, /* House code O */
    0x03, /* House code P */
};

static int getfunc(command_tokens_t *tokens) {
    char *command;
    size_t i;

    command = next_token(tokens);
    if (!command)
        return -1;
    for (i = 0; i < (sizeof(funccommands) / sizeof(funccommands[0])); i++) {
        if (strcmp(command, funccommands[i]) == 0) {
            return i;
        }
    }
    return -1;
}

static const struct SecEventRec SecEventNameslongaddr[] = {
    {0x0C, "MOTION_ALERT"},
    {0x8C, "MOTION_NORMAL"},
    {0x0D, "MOTION_ALERT_LOW"},  /* MS10 does not emit this */
    {0x8D, "MOTION_NORMAL_LOW"}, /* MS10 does not emit this */
    {0x04, "CONTACT_ALERT_MIN"},
    {0x84, "CONTACT_NORMAL_MIN"},
    {0x00, "CONTACT_ALERT_MAX"},
    {0x80, "CONTACT_NORMAL_MAX"},
    {0x01, "CONTACT_ALERT_MIN_LOW"}, /* _LOW = LOW battery */
    {0x81, "CONTACT_NORMAL_MIN_LOW"},
    {0x05, "CONTACT_ALERT_MAX_LOW"},
    {0x85, "CONTACT_NORMAL_MAX_LOW"},
    {0x06, "ARM"},
    {0x86, "DISARM"},
    {0x46, "LIGHTS_ON"},
    {0xC6, "LIGHTS_OFF"},
    {0x26, "PANIC"},
    {0x00, NULL},
};

static const struct SecEventRec SecRemoteKeyNames8bitaddr[] = {
    {0x06, "ARM"},          {0x0E, "ARM_HOME_MIN"}, {0x06, "ARM_AWAY_MIN"}, {0x0A, "ARM_HOME_MAX"},
    {0x02, "ARM_AWAY_MAX"}, {0x82, "DISARM"},       {0x22, "PANIC"},        {0x42, "LIGHTS_ON"},
    {0xC2, "LIGHTS_OFF"},   {0x00, NULL},
};

static int getrffunc(command_tokens_t *tokens, int rf8bitaddr) {
    char *command;
    int i;

    command = next_token(tokens);
    if (!command)
        return -1;

    if (rf8bitaddr == 1) {
        for (i = 0; SecRemoteKeyNames8bitaddr[i].name; i++) {
            if (strcmp(command, SecRemoteKeyNames8bitaddr[i].name) == 0)
                return SecRemoteKeyNames8bitaddr[i].funct;
        }
        return -1;
    } else if (rf8bitaddr == 0) {
        for (i = 0; SecEventNameslongaddr[i].name; i++) {
            if (strcmp(command, SecEventNameslongaddr[i].name) == 0)
                return SecEventNameslongaddr[i].funct;
        }
        return -1;
    } else
        return -1;
}

/* Optional numeric argument. Absent: *value = fallback, return 0.
 * Present but not a number in 0..255: return -1 so the caller rejects the line.
 */
static int getparam_optional(command_tokens_t *tokens, int *value, int fallback) {
    char *param = next_token(tokens);

    if (param == NULL) {
        *value = fallback;
        return 0;
    }
    return parse_decimal_int(param, 0, 255, value);
}

/* Error replies. Rejected lines transmit nothing; failed lines were valid but
 * the controller write queue refused them (queue full, no controller). */
static int reject_command(int fd, const char *reason) {
    sockprintf(fd, "Invalid command: %s\n\r", reason);
    return -1;
}

static int tx_result(int fd, int result) {
    if (result < 0) {
        sockprintf(fd, "Command failed: controller write failed\n\r");
        return -1;
    }
    return 0;
}

static int ishouse(char h) { return ((h >= 'A') && (h <= 'P')); }

/* House code: 'A'..'P', house value: 0..15
 * Unit  code: "1".."16", unit value: 0..15
 * Valid strings:
 * A            house=0, *unit=-1
 * A1           house=0  *unit=0
 * P15          house=15 *unit=14
 */
static int getdeviceaddr(command_tokens_t *tokens, int *unit) {
    char *parm;
    int parsed_unit;

    int house = -1;

    *unit = -1;

    parm = next_token(tokens);
    if (!parm || (strlen(parm) > 3))
        return house;

    dbprintf("deviceaddr %s\n", parm);

    if (!ishouse(parm[0]))
        return house;
    house = parm[0] - 'A';
    dbprintf("house %d\n", house);

    if (parm[1] == '\0')
        return house;

    if (parse_decimal_int(parm + 1, 1, 16, &parsed_unit) < 0) {
        house = -1;
        return house;
    }
    *unit = parsed_unit - 1;
    dbprintf("*unit %d\n", *unit);
    return house;
}

static int getrfaddr(command_tokens_t *tokens, unsigned long *rfaddr) {
    char *parm;

    parm = next_token(tokens);
    if (!parm)
        return -1;

    dbprintf("rfaddr %s\n", parm);

    if ((strncmp(parm, "0x", 2) == 0) || (strncmp(parm, "0X", 2) == 0)) {
        /* 8 bit RF address starts with 0x or 0X */
        if (parse_hex_ulong(parm, -1, rfaddr) < 0 || *rfaddr > 0xff)
            return -1;
        return 1;
    }

    /* Long RF address must be 6 hex digits */
    if (parse_hex_ulong(parm, 6, rfaddr) < 0)
        return -1;
    return 0;
}

static unsigned short gethousecodes(command_tokens_t *tokens) {
    char *parm;
    unsigned char house;
    unsigned short rc = 0;

    parm = next_token(tokens);
    /* No parameter means turn off all house codes */
    if (!parm || *parm == '\0')
        return 0;

    /* parameter == "*" means turn on all house codes */
    if (strcmp(parm, "*") == 0)
        return 0xFFFF;

    while ((house = *parm++)) {
        dbprintf("house %c\n", house);
        if (ishouse(house)) {
            house -= 'A';
            dbprintf("house %d\n", house);
            rc |= (1 << house);
            dbprintf("rc %04X\n", rc);
        }
    }
    return rc;
}

/*
 * byte 0
 *   bits 7..3  Dim amount
 *   bit 2      always 1
 *   bit 1      following byte is 1=function,0=address
 *   bit 0      1=extended,0=standard
 * byte 1
 *   if function, byte 0:bit 1=1
 *     bits 7..4    house code
 *     bits 3..0    function code
 *   if address, byte 0:bit 1=0
 *     bits 7..4    house code
 *     bits 3..0    unit code
 */
static int pl_tx_houseunit(int fd, int house, int unit) {
    char unsigned buf[4];

    (void)fd;

    /* Make buffer as if received so decoder prints */
    buf[0] = 0x00;
    buf[1] = 0x02;
    buf[2] = 0x00;
    buf[3] = x10housecode[house] << 4 | x10housecode[unit];
    cm15a_decode_plc(-1, buf, sizeof(buf));

    /* Transmit only requires last 2 bytes and first byte must be 0x04 */
    buf[2] = 0x04;
    return x10_write(buf + 2, 2);
}

/* Extended code 1 */
static int pl_tx_extended_code_1(int fd, int house, int unit, int command, int subcmd, int param) {
    unsigned char buf[7];
    size_t nbuf;
    unsigned char *xmitptr;

    dbprintf("%s(%d,%d,%d,%d,%d,%d)\n", __func__, fd, house, unit, command, subcmd, param);
    /* Make buffer as if received so decoder prints */
    buf[0] = 0x00;
    buf[1] = 0x05;
    buf[2] = 0x07;
    nbuf = 7; /* Decode 7 bytes */
    buf[3] = (x10housecode[house] << 4) | 0x7;
    buf[4] = x10housecode[unit]; /* unit code */
    buf[5] = param & 0xFF;
    buf[6] = ((command & 0x0F) << 4) | (subcmd & 0x0F);
    xmitptr = &buf[2];
    cm15a_decode_plc(-1, buf, nbuf);
    dbprintf("decoded PLC buffer len %d\n", nbuf);
    hexdump(buf, nbuf);

    /* Transmit only requires last 5 bytes */
    hexdump(xmitptr, 5);
    return x10_write(xmitptr, 5);
}

static int pl_tx_housefunc(int fd, int house, int func, int param) {
    unsigned char buf[7];
    int dims;
    size_t nbuf;
    unsigned char *xmitptr;

    dbprintf("%s(%d,%d,%d,%d)\n", __func__, fd, house, func, param);
    /* Make buffer as if received so decoder prints */
    buf[0] = 0x00;
    switch (func) {
    case FUNC_DIM:
    case FUNC_BRIGHT:
        buf[1] = 0x03;
        nbuf = 5; /* Decode 5 bytes */
        buf[2] = 0x02;
        dims = ((param & 0x1F) << 3);
        buf[3] = dims | 0x01;
        buf[4] = x10housecode[house] << 4 | func;
        xmitptr = &buf[2];
        cm15a_decode_plc(-1, buf, nbuf);
        dbprintf("decoded PLC buffer len %d\n", nbuf);
        hexdump(buf, nbuf);

        /* Transmit using the 0x06 prefix just like AHP */
        /* The remaining two bytes are reversed */
        *xmitptr++ = 0x06;
        *xmitptr = *(xmitptr + 1);
        xmitptr++;
        *xmitptr = 0x06 | dims;
        hexdump(xmitptr - 2, 3);
        return x10_write(xmitptr - 2, 3);
    case FUNC_EXTENDED_DIM:
        buf[1] = 0x05;
        buf[2] = 0x07;
        nbuf = 7; /* Decode 7 bytes */
        buf[3] = x10housecode[house] << 4 | 0x7;
        buf[4] = 0x02; /* 2 data bytes follow */
        dims = param & 0xFF;
        buf[5] = dims;
        buf[6] = 0x31; /* Dim/Bright */
        xmitptr = &buf[2];
        cm15a_decode_plc(-1, buf, nbuf);
        dbprintf("decoded PLC buffer len %d\n", nbuf);
        hexdump(buf, nbuf);

        /* Transmit only requires last 5 bytes */
        hexdump(xmitptr, 5);
        return x10_write(xmitptr, 5);
    default:
        buf[1] = 0x02;
        nbuf = 4; /* Decode 4 bytes */
        buf[2] = 0x01;
        buf[3] = x10housecode[house] << 4 | func;
        xmitptr = &buf[2];
        cm15a_decode_plc(-1, buf, nbuf);
        dbprintf("decoded PLC buffer len %d\n", nbuf);
        hexdump(buf, nbuf);

        /* Transmit only requires last 2 bytes */
        *xmitptr = 0x06;
        hexdump(xmitptr, 2);
        return x10_write(xmitptr, 2);
    }
}

/*
 * EB 20 E2 ED 0A F5 from SH624 8 bit RF address
 *        |  |  |  |
 *        |  |  |  XOR with prev byte==0xff
 *        |  |  key code
 *        |  XOR with prev byte==0x0f
 *        8 bit security code change by pressing CODE button
 *
 * EB 29 7F 70 8C 73 CA 00 from MS10,DS10,KR10 17(?) bit RF address
 *        |  |  |  |  |  |
 *        |  |  |  |  |  addr3 (even parity bit for previous byte)
 *        |  |  |  |  addr2
 *        |  |  |  XOR with prev byte=0xff
 *        |  |  function/key
 *        |  XOR with prev byte==0x0f
 *        addr1
 */

static int rfsec_tx(int fd, int rf8bitaddr, unsigned long rfaddr, int func) {
    unsigned char buf[8];
    unsigned char *p = buf;
    unsigned char addr1;

    (void)fd;

    *p++ = 0xEB;
    if (rf8bitaddr) {
        *p++ = 0x20;
        *p++ = rfaddr;
        *p++ = rfaddr ^ 0x0f;
        *p++ = func;
        *p = ~func;
        cm15a_decode_rf(-1, buf, 6);
        if (Cm19a)
            return x10_write(buf + 1, 5);
        else
            return x10_write(buf, 6);
    } else {
        *p++ = 0x29;
        addr1 = rfaddr >> 16;
        *p++ = addr1;
        *p++ = addr1 ^ 0x0f;
        *p++ = func;
        *p++ = ~func;
        *p++ = rfaddr >> 8;
        *p = rfaddr;
        cm15a_decode_rf(-1, buf, 8);
        if (Cm19a)
            return x10_write(buf + 1, 7);
        else
            return x10_write(buf, 8);
    }
}

/* EB 20 60 9F 00 FF
 *        |  |  |
 *        |  |  unit/function
 *        |  XOR with prev byte=0xff
 *        house code/unit
 */
static int rf_tx_houseunitfunc(int fd, int house, int unit, int func) {
    unsigned char buf[6];
    unsigned char unit8, unit4, unit2, unit1;

    (void)fd;

    if (house < 0)
        return -1;
    unit8 = unit & 0x08;
    unit4 = unit & 0x04;
    unit2 = unit & 0x02;
    unit1 = unit & 0x01;

    buf[0] = 0xeb;
    buf[1] = 0x20;
    buf[2] = (x10housecoderf[house] << 4) | (unit8 >> 1);

    buf[4] = 0;
    switch (func) {
    /* X10 standard RF */
    case FUNC_OFF:
        buf[4] = 1 << 5; // 1=OFF, 0=ON
        /* fall through */
    case FUNC_ON:
        if (unit < 0)
            return -1;
        buf[4] |= (unit4 << 4) | (unit2 << 2) | (unit1 << 4);
        break;
    case FUNC_DIM:
        buf[4] = 0x98;
        break;
    case FUNC_BRIGHT:
        buf[4] = 0x88;
        break;
        /* X10 SECURITY RF */
    default:
        dbprintf("Invalid function\n");
        return -1;
    }
    buf[3] = ~buf[2]; // add check bytes
    buf[5] = ~buf[4];

    cm15a_decode_rf(-1, buf, sizeof(buf));
    if (Cm19a)
        return x10_write(buf + 1, sizeof(buf) - 1);
    else
        return x10_write(buf, sizeof(buf));
}

static const char DOMAINPOLICY[] = "<?xml version=\"1.0\"?>"
                                   "<!DOCTYPE cross-domain-policy SYSTEM "
                                   "\"http://www.adobe.com/xml/dtds/cross-domain-policy.dtd\">"
                                   "<cross-domain-policy>"
                                   "<allow-access-from domain=\"*.chumby.com\" to-ports=\"1100\" />"
                                   "</cross-domain-policy>";

/* aLine looks something like the following
 * pl a1 on
 * rf a1 on
 * getstatus a1
 */
static int processcommandline_impl(int fd, char *aLine) {
    char *command, *arg1;
    command_tokens_t tokens;
    int house, unit, func, param, txresult;
    unsigned char x10bytes8[8];
    size_t len;
    unsigned long rfaddr;
    int rf8bitaddr, rfcamkey;

    strupper(aLine);
    dbprintf("%lu:%s\n", (unsigned long)strlen(aLine), aLine);
    if (strcmp(aLine, "<POLICY-FILE-REQUEST/>") == 0) {
        /* Yes, this sends the '\0' terminator which is required. */
        send_all(fd, DOMAINPOLICY, sizeof(DOMAINPOLICY));
        return 0;
    }
    if (tokenize_command(aLine, &tokens) < 0) {
        sockprintf(fd, "Invalid command: too many arguments\n\r");
        return -1;
    }

    command = next_token(&tokens);
    if (command) {
        if (strcmp(command, "HELLO") == 0) {
            return mochad_diag_hello(fd);
        } else if (strcmp(command, "CAPABILITIES") == 0) {
            return mochad_diag_capabilities(fd);
        } else if (strcmp(command, "HEALTH") == 0) {
            return mochad_diag_health(fd);
        } else if (strcmp(command, "CLIENTS") == 0) {
            return mochad_diag_clients(fd);
        } else if (strcmp(command, "CONFIG") == 0) {
            return mochad_diag_config(fd);
        } else if (strcmp(command, "VERSION") == 0) {
            return mochad_diag_version(fd);
        } else if (strcmp(command, "EVIDENCE") == 0) {
            return mochad_diag_evidence(fd);
        } else if (strcmp(command, "PL") == 0) {
            /* Validate the whole line first; transmit nothing on any error. */
            int extcommand = 0, subcmd = 0, data = 0;

            house = getdeviceaddr(&tokens, &unit);
            dbprintf("house %d unit %d\n", house, unit);
            if (house < 0)
                return reject_command(fd, "invalid address");
            func = getfunc(&tokens);
            if (func < 0)
                return reject_command(fd, "invalid function");
            param = 0;
            if (unit < 0) {
                /* House-only command: no unit code */
                if (func == FUNC_EXTENDED_DIM)
                    return reject_command(fd, "invalid function");
                if ((func == FUNC_DIM || func == FUNC_BRIGHT) &&
                    getparam_optional(&tokens, &param, 1) < 0)
                    return reject_command(fd, "invalid parameter");
            } else if (func == FUNC_EXTENDED_DIM || func == FUNC_DIM || func == FUNC_BRIGHT) {
                if (getparam_optional(&tokens, &param, 1) < 0)
                    return reject_command(fd, "invalid parameter");
            } else if (func == FUNC_EXTENDED_CODE_1) {
                if (getparam_optional(&tokens, &extcommand, 0) < 0 ||
                    getparam_optional(&tokens, &subcmd, 0) < 0 ||
                    getparam_optional(&tokens, &data, 0) < 0)
                    return reject_command(fd, "invalid parameter");
            }
            if (!no_more_tokens(&tokens))
                return reject_command(fd, "unexpected argument");

            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            if (unit < 0) {
                txresult = pl_tx_housefunc(fd, house, func, param);
            } else if (func == FUNC_EXTENDED_DIM) {
                txresult = pl_tx_extended_code_1(fd, house, unit, 3, 1, param);
            } else if (func == FUNC_EXTENDED_CODE_1) {
                txresult = pl_tx_extended_code_1(fd, house, unit, extcommand, subcmd, data);
            } else {
                txresult = pl_tx_houseunit(fd, house, unit);
                if (txresult >= 0)
                    txresult = pl_tx_housefunc(fd, house, func, param);
            }
            return tx_result(fd, txresult);
        } else if (strcmp(command, "RF") == 0) {
            house = getdeviceaddr(&tokens, &unit);
            dbprintf("house %d unit %d\n", house, unit);
            if (house < 0)
                return reject_command(fd, "invalid address");
            func = getfunc(&tokens);
            if (func != FUNC_ON && func != FUNC_OFF && func != FUNC_DIM && func != FUNC_BRIGHT)
                return reject_command(fd, "invalid function");
            if ((func == FUNC_ON || func == FUNC_OFF) && unit < 0)
                return reject_command(fd, "invalid address");
            if (!no_more_tokens(&tokens))
                return reject_command(fd, "unexpected argument");
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            return tx_result(fd, rf_tx_houseunitfunc(fd, house, unit, func));
        } else if (strcmp(command, "RFSEC") == 0) {
            rfaddr = 0;
            rf8bitaddr = getrfaddr(&tokens, &rfaddr);
            dbprintf("rfaddr 8bit: %d %X\n", rf8bitaddr, rfaddr);
            if (rf8bitaddr < 0)
                return reject_command(fd, "invalid address");
            func = getrffunc(&tokens, rf8bitaddr);
            dbprintf("rf func %X\n", func);
            if (func < 0)
                return reject_command(fd, "invalid function");
            if (!no_more_tokens(&tokens))
                return reject_command(fd, "unexpected argument");
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            return tx_result(fd, rfsec_tx(fd, rf8bitaddr, rfaddr, func));
        } else if (strcmp(command, "RFCAM") == 0) {
            /* Unit number is ignored */
            house = getdeviceaddr(&tokens, &unit);
            if (house < 0)
                return reject_command(fd, "invalid address");
            arg1 = next_token(&tokens);
            if (arg1 == NULL || *arg1 == '\0')
                return reject_command(fd, "invalid function");
            dbprintf("rfcam house keyname %d %s\n", house, arg1);

            rfcamkey = findCamRemoteCommand(arg1);
            if (rfcamkey <= 0)
                return reject_command(fd, "invalid function");
            if (!no_more_tokens(&tokens))
                return reject_command(fd, "unexpected argument");
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            house = x10housecoderf[house] << 4;
            x10bytes8[0] = 0xeb;
            x10bytes8[1] = 0x14;
            x10bytes8[2] = (house + (rfcamkey - 0x2B)) & 0xFF;
            x10bytes8[3] = rfcamkey;
            x10bytes8[4] = house;
            hexdump(x10bytes8, 5);
            cm15a_decode_rf(-1, x10bytes8, 5);
            if (Cm19a)
                txresult = x10_write(x10bytes8 + 1, 4);
            else
                txresult = x10_write(x10bytes8, 5);
            return tx_result(fd, txresult);
        } else if (strcmp(command, "PT") == 0) {
            len = gethexdata(&tokens, x10bytes8);
            if (len == 0 || len == (size_t)-1)
                return reject_command(fd, "invalid data");
            if (!no_more_tokens(&tokens))
                return reject_command(fd, "unexpected argument");
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            hexdump(x10bytes8, len);
            return tx_result(fd, x10_write(x10bytes8, len));
        }
#if 0
        /* Enable/disable the internal RFTOPL repeater */
        /* This seems to make the device lockup after a while */
        /* bb 40 51 05  00 14 20 28 */
        else if (strcmp(command, "RFTOPL") == 0) {
            unsigned short bitmap16;
            bitmap16 = gethousecodes(&tokens);
            x10_write("\xdb\x1f\xf0", 3);
            x10_write("\xfb\x20\x00\x02", 4);
            memcpy(x10bytes8, "\xbb\x00\x00\x05\x00\x14\x20\x28", 8);
            memcpy(x10bytes8+1, &bitmap16, sizeof(bitmap16));
            x10_write(x10bytes8, 8);
        }
        else if (strcmp(command, "CMINIT") == 0) {
            dbprintf("Disabling internal RF to PL repeater\n");
            x10_write((unsigned char *)"\x9b\x00\x09\x07\x43\x04\xe0\x03", 8);
            x10_write((unsigned char *)"\x8b", 1);
            x10_write((unsigned char *)"\xdb\x1f\xf0", 3);
            x10_write((unsigned char *)"\xfb\x20\x00\x02", 4);
            x10_write((unsigned char *)"\xbb\x00\x00\x05\x00\x14\x20\x28", 8);
        }
#endif
        else if (strcmp(command, "RFTOPL") == 0) {
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            RfToPl16 = gethousecodes(&tokens);
            sockprintf(fd, "RfToPl %04X\n\r", RfToPl16);
        } else if (strcmp(command, "RFTORF") == 0) {
            if (or20client(fd))
                statusprintf(fd, "ok\n\r");
            arg1 = next_token(&tokens);
            if (arg1) {
                int value;
                if (parse_decimal_int(arg1, 0, 65535, &value) < 0)
                    return -1;
                RfToRf16 = (unsigned short)value;
            }
            sockprintf(fd, "RfToRf %04X\n\r", RfToRf16);
        } else if (strcmp(command, "ST") == 0) {
            arg1 = next_token(&tokens);
            dbprintf("st arg1 %s\n", arg1 ? arg1 : "(none)");
            if (arg1 && (strcmp(arg1, "0") == 0))
                hua_sec_init();
            else
                hua_show(fd);
        } else if (strcmp(command, "INFO") == 0) { // New goodies, stuff in progress
            // Info about those connected
            sockprintf(fd, "Info\r\n\0");
            return 0;
        } else if (strcmp(command, "QUIT") == 0) {
            // Disconnect from mochad
            sockprintf(fd, "Quit\r\n\0");
            return 0;
        } else if (strcmp(command, "HELP") == 0) {
            // Display the help message
            sockprintf(fd, "Help\r\n\0");
            return 0;
        } else if (strcmp(command, "?") == 0) {
            // Display the help message
            sockprintf(fd, "Help ?\r\n\0");
            return 0;
        } else if (strcmp(command, "HEX") == 0) {
            // translate the ASCII to Hex and send it to the CM15A
            command = next_token(&tokens);
            if (command == NULL)
                return -1;
            sockprintf(fd, "Hex %s\r\n\0", command);
            return 0;
        } else if (strcmp(command, "GETSTATUS") == 0) {
            house = getdeviceaddr(&tokens, &unit);
            if ((house >= 0) && (unit >= 0)) {
                arg1 = next_token(&tokens);
                if (arg1) {
                    if (strcmp(arg1, "XDIM") == 0) { /* getstatus a1 xdim */
                        statusprintf(fd, "%d\n\r", hua_getstatus_xdim(house, unit));
                    } else { /* getstatus a1 ? */
                        statusprintf(fd, "-1\n\r");
                    }
                } else { /* getstatus a1 */
                    statusprintf(fd, "%s\n\r", (hua_getstatus(house, unit) == '1') ? "on" : "off");
                }
            } else
                return -1;
        } else if (strcmp(command, "GETSTATUSSEC") == 0) {
            rfaddr = 0;
            rf8bitaddr = getrfaddr(&tokens, &rfaddr);
            if (rf8bitaddr < 0)
                return -1;
            statusprintf(fd, "%s\n\r", (hua_getstatus_sec(rf8bitaddr, rfaddr) == 1) ? "on" : "off");
        } else {
            dbprintf("Unknown command: %s\n", command);
            return -1;
        }
        if (!no_more_tokens(&tokens)) {
            sockprintf(fd, "Invalid command: unexpected argument\n\r");
            return -1;
        }
    }
    return 0;
}

int processcommandline(int fd, char *aLine) {
    uint64_t command_id = 0;
    int result;

    if (mochad_transport_evidence_tracks_command(aLine))
        command_id = mochad_transport_evidence_command_begin();
    result = processcommandline_impl(fd, aLine);
    mochad_transport_evidence_command_finish(command_id);
    return result;
}

/*
 * Parse human readable commands and convert to binary X10 protocol.
 * Send to CM15A.
 */
void cm15a_encode_state_init(cm15a_encode_state_t *state) {
    state->remainder[0] = '\0';
    state->remlen = 0;
    state->discarding = 0;
}

void cm15a_encode_with_state(int fd, cm15a_encode_state_t *state, unsigned char *buf,
                             size_t buflen) {
    char *remptr;

    dbprintf("buflen %lu\n", (unsigned long)buflen);
    hexdump(buf, buflen);
    dbprintf("remlen %lu\n", (unsigned long)state->remlen);
    hexdump(state->remainder, state->remlen);

    /* Break the input stream into \n or \r terminated lines. The stream is not
     * guaranteed to end on a line boundary so there may be left over input
     * which must be processed the next time around.
     */
    remptr = state->remainder + state->remlen;
    while (buflen--) {
        if (state->discarding) {
            if ((*buf == '\n') || (*buf == '\r') || (*buf == '\0')) {
                state->discarding = 0;
            }
            buf++;
            continue;
        }
        if (remptr >= state->remainder + sizeof(state->remainder) - 1) {
            dbprintf("command line too long; dropping partial input\n");
            state->remainder[0] = '\0';
            state->remlen = 0;
            state->discarding = 1;
            remptr = state->remainder;
            buf++;
            continue;
        }
        *remptr = *buf;
        if ((*remptr == '\n') || (*remptr == '\r') || (*remptr == '\0')) {
            *remptr = '\0';
            if (strlen(state->remainder)) {
                processcommandline(fd, state->remainder);
                if (or20client(fd)) {
                    /* OpenRemote closes after one command. The fd is no longer a
                     * client, so drop any buffered lines instead of running them. */
                    del_client(fd);
                    cm15a_encode_state_init(state);
                    return;
                }
            }
            remptr = state->remainder;
        } else
            remptr++;
        buf++;
    }
    state->remlen = remptr - state->remainder;
}

void cm15a_encode(int fd, unsigned char *buf, size_t buflen) {
    static cm15a_encode_state_t default_state;
    static int initialized = 0;

    if (!initialized) {
        cm15a_encode_state_init(&default_state);
        initialized = 1;
    }
    cm15a_encode_with_state(fd, &default_state, buf, buflen);
}
