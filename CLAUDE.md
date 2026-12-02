# Rules for the coding agent

- C++17. No raw `new`/`delete`. Every thread is joined by its owner.
- Builds clean with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion`.
- Every change has a test; tests pass under ASan+UBSan and TSan.
- Comments say why, not what. Register addresses come from a cited source.
- Stop after each step for review. New dependencies need approval first.
