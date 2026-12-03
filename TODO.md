# TODO

Open issues left behind while bringing code over from the old richc. Remove an
entry once it is done.

## Needs a libc replacement

Library code cannot call libc (see `CODING_STANDARDS.md`), so these old richc
features were left out until richc has its own implementation.

- **Public ASCII helpers** in `richc/str.h` to replace `<ctype.h>`.
  `CODING_STANDARDS.md` already says they are there, but so far `str.c` has
  only a private lower-case function, which is all the case-insensitive
  compares need.
