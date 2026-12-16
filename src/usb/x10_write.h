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

#include <stddef.h>
#include <stdint.h>

int send_next_x10out(void);
void cancel_pending_x10out(void);
void cancel_pending_x10out_with_reason(const char *reason);

int x10_write(unsigned char *buf, size_t buflen);

/* Monotonic clock used for the ACK deadline, in milliseconds. */
uint64_t mochad_x10_monotonic_ms(void);
/* Milliseconds until the ACK deadline (0 when expired); -1 when none is armed. */
int x10_write_ack_remaining_ms(uint64_t now_ms);
/* Start a new ACK window after an expired deadline did not advance the queue. */
void x10_write_rearm_ack_timeout(void);
