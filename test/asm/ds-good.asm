SECTION "test", ROM0[0]

	ds 0
	ds 0,
	ds 1
	ds 1, 23
	ds 1, 42,
	ds 2  ; padding
	ds 2, ; padding
	ds 5, 1, 2, 3
	ds 5, 4, 5, 6,

SECTION "test2", WRAM0

	ds 0
	ds 1
	ds 2
	ds 0,
	ds 1,
	ds 2,
