SECTION "SECTION2", ROM0
	assert @ == STARTOF("SECTION2")

Label:
	assert @ == Label

LOAD FRAGMENT "test", SRAM
	assert @ == STARTOF("test") + 1

	jr sLabel

sLabel:
	assert @ == sLabel
	dw sLabel

ENDL
