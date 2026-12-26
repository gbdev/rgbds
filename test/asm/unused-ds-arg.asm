SECTION "test", ROM0
	ds 2, $01, $02 ; all values used
	ds 3, $01, $02 ; values repeat
	ds 2, $01, $02, $03
	ds 1, $01, $02, $03,
	ds 0, $01
	ds align[1], $01, $02 ; the byte count depends on alignment
