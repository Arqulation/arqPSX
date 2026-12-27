/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/line.h"

#include "arcade/sys573.h"
#include "psx.h"

enum { TX_READY = 1, RX_HAS = 2, TX_DONE = 4, CTS = 0x100 };
enum { TX_IRQ = 0x400, RX_IRQ = 0x800, RTS = 0x20 };

void lineReset(struct Line* l, int32_t byteTime) {
	l->in = l->out = l->read = 0;
	l->byteAt = l->sentAt = 0;
	l->byteTime = byteTime;
	l->irq = false;
}

void linePut(struct Psx* p, struct Line* l, uint8_t v) {
	if (l->in - l->out >= LINE) return;
	if (l->in == l->out && l->byteAt < p->cycles + l->byteTime) l->byteAt = p->cycles + l->byteTime;
	l->bytes[l->in++ & (LINE - 1)] = v;
}

void lineRun(struct Psx* p, struct Line* l) {
	int64_t const now = p->cycles;
	uint16_t const control = p->sio.sio1[1];
	if (l->sentAt && now >= l->sentAt) l->sentAt = 0;
	while (l->out != l->in && l->out - l->read < 8 && control & RTS && now >= l->byteAt) {
		l->out++;
		l->byteAt = (now - l->byteAt > l->byteTime ? now : l->byteAt) + l->byteTime;
	}
	uint32_t const has = l->out - l->read;
	bool const wanted = (control & TX_IRQ && !l->sentAt) || (control & RX_IRQ && has >= 1u << (control >> 8 & 3));
	if (wanted && !l->irq) {
		l->irq = true;
		psxIrq(p, IRQ_SIO1);
	}
	if (l->sentAt) psxSchedule(p, l->sentAt);
	if (l->out != l->in && has < 8 && control & RTS) psxSchedule(p, l->byteAt);
}

uint16_t lineRead(struct Psx* p, struct Line* l, unsigned reg) {
	lineRun(p, l);
	uint32_t const has = l->out - l->read;
	switch (reg) {
	case 0: {
		uint8_t const v = l->bytes[(has ? l->read : l->read - 1) & (LINE - 1)];
		if (has) l->read++;
		lineRun(p, l);
		return v;
	}
	case 4: return (uint16_t) (CTS | (sys573Cartridge(p) ? 0x80 : 0) | (l->sentAt ? 0 : TX_READY | TX_DONE) | (has ? RX_HAS : 0) | l->irq << 9);
	case 8: case 10: return p->sio.sio1[(reg - 8) / 2];
	case 14: return p->sio.sio1[2];
	}
	return 0;
}

void lineWrite(struct Psx* p, struct Line* l, unsigned reg, uint16_t v) {
	lineRun(p, l);
	if (!reg) l->sentAt = p->cycles + l->byteTime;
	else if (reg == 8) p->sio.sio1[0] = v;
	else if (reg == 10) {
		p->sio.sio1[1] = v & 0xFFAF;
		if (v & 0x50) l->irq = false;
		if (v & 0x40) {
			l->read = l->out;
			l->sentAt = 0;
			p->sio.sio1[0] = p->sio.sio1[1] = p->sio.sio1[2] = 0;
		}
	} else if (reg == 14) p->sio.sio1[2] = v;
	lineRun(p, l);
}

void lineLoaded(struct Psx* p, struct Line* l, int32_t byteTime) {
	STATE_BOOLS(&l->irq);
	l->byteTime = byteTime;
	if (l->in - l->out > LINE || l->out - l->read > 8) l->in = l->out = l->read = 0;
	l->byteAt = stateClamp(l->byteAt, 0, p->cycles + byteTime);
	l->sentAt = stateClamp(l->sentAt, 0, p->cycles + byteTime);
}
