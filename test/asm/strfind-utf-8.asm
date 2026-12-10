static_assert STRFIND("éxx", "x") == 1
static_assert STRRFIND("éxx", "x") == 2

static_assert STRFIND("éxé", "é") == 0
static_assert STRRFIND("éxé", "é") == 2

static_assert STRFIND("éxx", "") == 0
static_assert STRRFIND("éxx", "") == STRLEN("éxx")


static_assert STRIN("éxx", "x") == 2
static_assert STRRIN("éxx", "x") == 3

static_assert STRIN("éxé", "é") == 1
static_assert STRRIN("éxé", "é") == 3

static_assert STRIN("éxx", "") == 1
static_assert STRRIN("éxx", "") == STRLEN("éxx") + 1
