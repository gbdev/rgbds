static_assert STRFIND("Ãxx", "x") == 1

static_assert STRFIND("Ãyxx", "x") == 1
static_assert STRRFIND("Ãyxx", "x") == 2

static_assert STRIN("Ãxx", "x") == 2

static_assert STRIN("Ãyxx", "x") == 2
static_assert STRRIN("Ãyxx", "x") == 3
