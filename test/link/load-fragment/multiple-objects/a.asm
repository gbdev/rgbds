SECTION "main", ROM0
	assert @ == STARTOF("main")

LOAD FRAGMENT "test", SRAM
	assert @ == STARTOF("test")

	db 0

ENDL
