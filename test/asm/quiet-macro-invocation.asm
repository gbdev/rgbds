macro inner
	warn "(inner \#)"
endm

macro nested
	warn "(nested \#)"
	inner\1 inner \#
endm

section "test", rom0

nested +
nested :
nested ?
nested

nested? +
nested? :
nested? ?
nested?
