#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""The descrambling of each Namco System 10 game, from MAME's source (BSD-3-Clause, by Andreas Naive, smf and windyfairy):
	tools/mkns10.py <MAME's source> > src/arcade/ns10keys.inc"""
import re
import sys

text = open(sys.argv[1] + "/src/mame/namco/namcos10.cpp", encoding="utf-8").read()
text = re.sub(r"//[^\n]*", "", text)
functions = {m[1]: m[2] for m in re.finditer(r"^void namcos10_mem\w+_state::ns10_(\w+)\(machine_config &config\)\n\{(.*?)^\}", text, re.M | re.S)}

HEAD = """/* Copyright (c) Andreas Naive, smf, windyfairy
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
 * From MAME (src/mame/namco/namcos10.cpp, ns10crypt.cpp), BSD-3-Clause: see arqulators/LICENSES/BSD-3-Clause-MAME.txt.
 * Written by tools/mkns10.py: don't edit it. */
"""


def c_code(body):
	body = body.replace("previous_cipherwords", "c").replace("previous_plainwords", "p").replace("previous_masks", "m")
	body = re.sub(r"\b(uint64_t|u64)\b", "uint64_t", body).replace("gf2_reduce", "odd").replace("constexpr", "static const")
	body = re.sub(r"values\[16\]\s*\{", "values[16] = {", body)
	return re.sub(r"\s+", " ", body).strip()


print(HEAD)
rows = []
for name, body in functions.items():
	order = re.search(r"m_unscrambler = .*?bitswap<16>\(data,([^)]*)\)", body)
	if not order:
		continue
	order = [int(x, 0) for x in order[1].split(",")]
	assert sorted(order) == list(range(16)), name
	chips = re.search(r"namcos10_nand_(\w+)\(config, (\d+)\)", body)
	io = re.search(r"namcos10_(exio|mgexio|exfinalio)\(config\)", body)
	masks = [int(x, 16) for x in re.findall(r"\b0x([0-9a-f]{16})ULL", body.split("[] (uint", 2)[1] if "DECRYPTER" in body else "")]
	kind, constant, formula, start = "PLAIN", 0, "NULL", "NULL"
	if "NONLINEAR" in body:
		kind = "TABLE"
	elif "TYPE2" in body:
		kind = "FORMULA"
	if kind != "PLAIN":
		assert len(masks) >= 32, (name, len(masks))
		masks = masks[:32]
		constant = int(re.search(r"\},\s*(0x[0-9a-f]{4}),\s*\[\]", body)[1], 16)
	if kind == "FORMULA":
		what = re.search(r"-> uint16_t \{(.*?)\n\t\t\}", body, re.S)[1]
		formula = name + "Bits"
		what = c_code(what)
		unused = "".join("(void) %s; " % v for v in "cp" if not re.search(r"\b%s\b" % v, what))
		print("static uint16_t %s(uint64_t c, uint64_t p) { %s%s }" % (formula, unused, what))
	if kind == "TABLE":
		constant |= int(re.search(r"return nonlinear_bit << (\d+)", body)[1]) << 16
	given = re.search(r"\(int iv\) -> uint64_t \{(.*?)\n\t\t\}", body, re.S)
	if given:
		start = name + "Start"
		print("static uint64_t %s(int iv) { %s }" % (start, c_code(given[1])))
	rows.append((name, order, chips, io, kind, constant, masks, formula, start))
print("\nstatic const struct Key keys[] = {")
for name, order, chips, io, kind, constant, masks, formula, start in rows:
	print('\t{ "ns10_%s", KEY_%s, %s, %s, %s, 0x%X, %s, %s,' % (name, kind, chips[2] if chips else 0, "true" if chips and chips[1] != "k9f2808u0b" else "false",
		{None: "NS10_NO_IO", "exio": "NS10_EXIO", "mgexio": "NS10_MGEXIO", "exfinalio": "NS10_EXFINAL"}[io and io[1]], constant, formula, start))
	print("\t\t{ %s }," % ", ".join(map(str, order)))
	for half in (masks[:16], masks[16:]) if masks else ((0,), (0,)):
		print("\t\t{ %s }," % ", ".join("0x%X" % m for m in half))
	print("\t},")
print("};")
